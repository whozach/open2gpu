# SPDX-License-Identifier: MIT
"""Safe file writes and reads for the app's own files (profiles, settings, run records, reports).

atomic_write() writes a hidden temporary file in the same folder, flushes it to disk, then renames it over
the target (rename is atomic on one file system) and flushes the folder. A crash or kill at any moment
leaves either the old file or the new one, never half of it. Leftover temporary files start with "." and
end in ".tmp", so nothing that reads *.toml or *.json picks them up; clean_temp() removes old ones.

read_text_safe() reads a small text file and says why it could not (missing, not UTF-8, too big, a folder).
"""
import os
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


def read_text_safe(path, limit=1 << 20):
    p = Path(path)
    try:
        if p.is_dir():
            raise Unreadable(t("file.folder"))
        with open(p, "rb") as f:
            data = f.read(limit + 1)
    except Unreadable:
        raise
    except FileNotFoundError:
        raise
    except OSError as e:
        raise Unreadable(t("file.cannot_read", reason=e.strerror or e))
    if len(data) > limit:
        raise Unreadable(t("file.too_big", kib=limit // 1024))
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError:
        raise Unreadable(t("file.not_utf8"))
