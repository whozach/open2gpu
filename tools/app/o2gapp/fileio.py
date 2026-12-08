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

The path probes (stat_of, exists, is_file, is_dir, is_link, can_run, listdir, glob, resolve, expand, which,
free_bytes) never raise: a name that is too long, a link loop, a folder that may not be read, a file where a
folder should be, a NUL in the name or a home folder that cannot be found all answer "not there" (None, False,
[]). Path.is_file() and friends do not do that on every Python version (3.12 raises for a name over 255 bytes
or a folder that may not be read), so the app's own code uses these instead.
"""
import os
import shutil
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


PROBE_ERRORS = (OSError, ValueError)          # ValueError: a NUL in the name


def stat_of(path, follow=True):
    """os.stat (os.lstat with follow=False) of `path`, or None when it cannot be looked at for any reason."""
    try:
        return os.stat(path) if follow else os.lstat(path)
    except PROBE_ERRORS:
        return None


def exists(path):
    return stat_of(path) is not None


def is_file(path):
    st = stat_of(path)
    return st is not None and stat.S_ISREG(st.st_mode)


def is_dir(path):
    st = stat_of(path)
    return st is not None and stat.S_ISDIR(st.st_mode)


def is_link(path):
    st = stat_of(path, follow=False)
    return st is not None and stat.S_ISLNK(st.st_mode)


def can_run(path):
    """A regular file this user may run."""
    try:
        return is_file(path) and os.access(path, os.X_OK)
    except PROBE_ERRORS:
        return False


def listdir(path):
    """The names in a folder; [] when it cannot be listed."""
    try:
        return os.listdir(path)
    except PROBE_ERRORS:
        return []


def glob(folder, pattern):
    """Sorted matches of `pattern` in `folder`; [] when the folder cannot be listed."""
    try:
        return sorted(Path(folder).glob(pattern))
    except PROBE_ERRORS:
        return []


def resolve(path):
    """The absolute path with links followed as far as they go (a loop or an unreadable part stops there)."""
    try:
        return Path(os.path.realpath(path))
    except PROBE_ERRORS:
        return Path(os.path.abspath(path))


def expand(path):
    """`path` with a leading ~ or ~user replaced; unchanged when that home folder cannot be found."""
    try:
        return Path(os.path.expanduser(path))
    except (RuntimeError, KeyError, *PROBE_ERRORS):
        return Path(path)


def which(name):
    """shutil.which(name), or None for a name it cannot look up."""
    try:
        return shutil.which(name)
    except PROBE_ERRORS:
        return None


def free_bytes(path):
    """Free bytes on the disk that holds `path` (or its nearest existing parent), or None."""
    p = resolve(path)
    while not exists(p) and p.parent != p:
        p = p.parent
    try:
        return shutil.disk_usage(p).free
    except PROBE_ERRORS:
        return None


def read_text_safe(path, limit=1 << 20):
    p = Path(path)
    try:
        if is_dir(p):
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
