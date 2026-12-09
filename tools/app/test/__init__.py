# SPDX-License-Identifier: MIT
# The home guard (test/homeguard.py): when any test module of this package runs, the real app folders
# are recorded first and checked when the interpreter exits; a change fails the run (exit code 1).
#
# Python 3.12's pathlib checks (test/py312paths.py) are put in place for every test of this package, on any
# Python: Path.is_file() and friends raise for a name over 255 bytes or an unreadable folder, as CI's 3.12 does.
#
# O2G_TEST_FONT="<family>" (test/fontpin.py) runs every test with that font family and no other, before Qt
# loads: the layout and Tab order tests then see the geometry another machine's fonts give.
import atexit
import os
import sys

from . import fontpin as _fontpin
from . import homeguard as _hg
from . import py312paths as _py312

_py312.install()
if _fontpin.install():
    sys.stderr.write(f"fonts: only {os.environ[_fontpin.ENV]!r} (O2G_TEST_FONT)\n")

if not os.environ.get("O2G_HOMEGUARD_OFF"):
    _before = _hg.snapshot()

    def _check():
        msg = _hg.report(_before, _hg.snapshot())
        if msg:
            sys.stderr.write("\n" + msg + "\n")
            sys.stderr.flush()
            os._exit(1)
    atexit.register(_check)
