# SPDX-License-Identifier: MIT
# The home guard (test/homeguard.py): when any test module of this package runs, the real app folders
# are recorded first and checked when the interpreter exits; a change fails the run (exit code 1).
import atexit
import os
import sys

from . import homeguard as _hg

if not os.environ.get("O2G_HOMEGUARD_OFF"):
    _before = _hg.snapshot()

    def _check():
        msg = _hg.report(_before, _hg.snapshot())
        if msg:
            sys.stderr.write("\n" + msg + "\n")
            sys.stderr.flush()
            os._exit(1)
    atexit.register(_check)
