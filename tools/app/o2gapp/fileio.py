# SPDX-License-Identifier: MIT
"""Safe file writes and reads for the app's own files (profiles, settings, run records, reports).

atomic_write() writes a hidden temporary file in the same folder, flushes it to disk, then renames it over
the target (rename is atomic on one file system) and flushes the folder. A crash or kill at any moment
leaves either the old file or the new one, never half of it. Leftover temporary files start with "." and
end in ".tmp", so nothing that reads *.toml or *.json picks them up; clean_temp() removes old ones.

read_text_safe() reads a small text file and says why it could not (missing, not UTF-8, too big, a folder).
open_regular(), read_head() and read_tail() read only regular files and never wait: a pipe, a device or a socket
put where a file should be (by mistake, or as a link) is refused at once instead of hanging the app.
marker_set() says whether a marker (GPU_STOP, GPU1_IN_VM, GPU1_VM_ONLY) is set, failing closed.
"""
import os
import stat
import tempfile
import time
from pathlib import Path

from .strings import t

CHUNK = 64 * 1024
TEMP_MAX_AGE_S = 3600


def atomic_write(path, data, mode=0o644):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    if isinstance(data, str):
        data = data.encode("utf-8")
    fd, tmp = tempfile.mkstemp(prefix=f".{path.name}.", suffix=".tmp", dir=path.parent)
    try:
        view = memoryview(data)
        while view:
            n = os.write(fd, view[:CHUNK])
            view = view[n:]
        if hasattr(os, "fchmod") and os.name != "nt":
            os.fchmod(fd, mode)              # Windows: the folder's permissions apply
        os.fsync(fd)
    except BaseException:
        os.close(fd)
        _unlink(tmp)
        raise
    os.close(fd)
    try:
        os.replace(tmp, path)
    except BaseException:
        _unlink(tmp)
        raise
    _fsync_dir(path.parent)
    return path


def _unlink(p):
    try:
        os.unlink(p)
    except OSError:
        pass


def _fsync_dir(d):
    try:
        fd = os.open(d, os.O_RDONLY | getattr(os, "O_DIRECTORY", 0))
    except OSError:
        return                                   # not supported here (e.g. Windows): the rename still holds
    try:
        os.fsync(fd)
    except OSError:
        pass
    finally:
        os.close(fd)


def clean_temp(folder, max_age_s=TEMP_MAX_AGE_S):
    """Remove leftover temporary files of atomic_write() older than max_age_s. Returns how many."""
    n, now = 0, time.time()
    try:
        names = os.listdir(folder)
    except OSError:
        return 0
    for name in names:
        if name.startswith(".") and name.endswith(".tmp"):
            p = Path(folder, name)
            try:
                if now - p.stat().st_mtime > max_age_s:
                    p.unlink()
                    n += 1
            except OSError:
                pass
    return n


class Unreadable(ValueError):
    """A file the app could not read; .why says why in plain words."""

    def __init__(self, why):
        super().__init__(why)
        self.why = why


class NotRegular(OSError):
    """Not a regular file (a pipe, a device, a socket, a folder): refused before any read."""

    def __init__(self):
        super().__init__(0, t("file.not_regular"))


def open_regular(path):
    """A regular file, opened for binary reading. Anything else raises NotRegular (an OSError) at once: the open
    does not wait for a pipe's writer, and a device is never read. Links are followed (the target is checked)."""
    fd = os.open(path, os.O_RDONLY | getattr(os, "O_NONBLOCK", 0) | getattr(os, "O_NOCTTY", 0)
                 | getattr(os, "O_BINARY", 0))
    try:
        if not stat.S_ISREG(os.fstat(fd).st_mode):
            raise NotRegular()
        return os.fdopen(fd, "rb")
    except BaseException:
        os.close(fd)
        raise


def read_head(path, limit):
    """Up to `limit` bytes from the start of a regular file (OSError otherwise; see open_regular)."""
    with open_regular(path) as f:
        return f.read(limit)


def read_tail(path, limit):
    """Up to the last `limit` bytes of a regular file (OSError otherwise; see open_regular)."""
    with open_regular(path) as f:
        f.seek(0, 2)
        f.seek(max(0, f.tell() - limit))
        return f.read(limit)


def marker_set(path):
    """Whether a marker file is set: anything at that name counts (a file, a folder, an unreadable file, a link to
    nothing), and a place that cannot be looked at counts as set too (fail closed). '' (no place known): not set."""
    if not path:
        return False
    try:
        os.lstat(path)
        return True
    except (FileNotFoundError, NotADirectoryError):
        return False
    except (OSError, ValueError):
        return True


def read_text_safe(path, limit=1 << 20):
    p = Path(path)
    try:
        if p.is_dir():
            raise Unreadable(t("file.folder"))
        data = read_head(p, limit + 1)
    except Unreadable:
        raise
    except FileNotFoundError:
        raise
    except NotRegular as e:
        raise Unreadable(e.strerror)
    except OSError as e:
        raise Unreadable(t("file.cannot_read", reason=e.strerror or e))
    if len(data) > limit:
        raise Unreadable(t("file.too_big", kib=limit // 1024))
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError:
        raise Unreadable(t("file.not_utf8"))
