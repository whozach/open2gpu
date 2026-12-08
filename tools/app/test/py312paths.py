# SPDX-License-Identifier: MIT
"""Python 3.12's pathlib checks, on any Python, for the app tests.

Python 3.12's Path.exists(), is_file(), is_dir() and is_symlink() swallow only "not there" errors (ENOENT,
ENOTDIR, EBADF, ELOOP) and a NUL in the name; any other OSError comes out (a name over 255 bytes:
ENAMETOOLONG, a folder that may not be read: EACCES). Path.resolve() turns a link loop into RuntimeError.
Python 3.13 and later swallow all of these, so code that crashes on 3.12 passes there. install() puts the 3.12
behaviour in place for the whole test run, and makes stat() raise ENAMETOOLONG for a name part over 255 bytes
on every system, so the app tests catch such a crash on the Python they run on. test/__init__.py installs it;
test_fuzz.py also does, for a run of that file alone.
"""
import errno
import os
import stat as st
from pathlib import Path

NAME_MAX = 255
IGNORED = (errno.ENOENT, errno.ENOTDIR, errno.EBADF, errno.ELOOP)
_orig = {}


def _too_long(p):
    return any(len(part.encode("utf-8", "surrogateescape")) > NAME_MAX for part in os.fspath(p).split(os.sep))


def _stat(self, *, follow_symlinks=True):
    if _too_long(self):
        raise OSError(errno.ENAMETOOLONG, os.strerror(errno.ENAMETOOLONG), str(self)[:80] + "...")
    return _orig["stat"](self, follow_symlinks=follow_symlinks)


def _probe(test, follow=True):
    def probe(self, *, follow_symlinks=follow):
        try:
            mode = self.stat(follow_symlinks=follow_symlinks).st_mode
        except OSError as e:
            if e.errno not in IGNORED:
                raise
            return False
        except ValueError:
            return False
        return test(mode)
    return probe


def _resolve(self, strict=False):
    p = _orig["resolve"](self, strict=strict)
    if not strict:
        try:
            os.stat(p)
        except OSError as e:
            if e.errno == errno.ELOOP:
                raise RuntimeError(f"Symlink loop from {str(self)[:80]!r}")
        except ValueError:
            pass
    return p


def install():
    if installed():                              # once, also when imported under two names (test.x and x)
        return
    for name in ("stat", "exists", "is_file", "is_dir", "is_symlink", "resolve"):
        _orig[name] = getattr(Path, name)
    Path.stat = _stat
    Path.exists = _probe(lambda m: True)
    Path.is_file = _probe(st.S_ISREG)
    Path.is_dir = _probe(st.S_ISDIR)
    Path.is_symlink = _probe(st.S_ISLNK, follow=False)
    Path.resolve = _resolve
    Path._o2g_py312 = True


def installed():
    return getattr(Path, "_o2g_py312", False)
