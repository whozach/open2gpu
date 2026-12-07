# SPDX-License-Identifier: MIT
"""Start the real app (main.main, as the `open2gpu` launcher does), let it run, then quit it, and exit through
Python's normal shutdown: the path where a bad Qt teardown order shows up as a crash after the window closed.

    python3 test/quitrun.py [close|quit] [ms]

close = the window is closed (what the user does), quit = QGuiApplication.quit() (the Quit command).
Run it only with QT_QPA_PLATFORM=offscreen and temporary HOME / XDG_* / XDG_RUNTIME_DIR folders and a made-up
sysfs (test_backend.TestQuitPath does this): no real window, and the live GPU data comes from the fake NVML,
so no GPU or driver is touched. Exit code: the app's own, or negative when a signal ended the process.
"""
import os
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
sys.path.insert(0, str(HERE))
sys.dont_write_bytecode = True

assert os.environ.get("QT_QPA_PLATFORM") == "offscreen", "offscreen only"
assert os.environ.get("XDG_RUNTIME_DIR", "").startswith(("/tmp", os.environ.get("TMPDIR", "/tmp"))), \
    "temporary XDG_RUNTIME_DIR only (a running app's socket must never be reached)"

from fakegpu import FakeNvml, make_sysfs    # noqa: E402

if not os.environ.get("O2G_SYS_PCI"):   # a made-up sysfs next to the temporary runtime folder
    os.environ["O2G_SYS_PCI"], os.environ["O2G_SYS_MODULE"] = make_sysfs(
        Path(os.environ["XDG_RUNTIME_DIR"]).parent / "sysfs")
from o2gapp import live, main           # noqa: E402

live.Nvml = FakeNvml                    # no NVML, no GPU: the fake sampler only
mode = sys.argv[1] if len(sys.argv) > 1 else "close"
ms = int(sys.argv[2]) if len(sys.argv) > 2 else 400
_build = main.build_window


def build_and_schedule(*a, **k):
    from PySide6.QtCore import QTimer
    from PySide6.QtGui import QGuiApplication
    w = _build(*a, **k)
    if w["kind"] != "main":
        print("quitrun: the main window did not load", file=sys.stderr)
        QTimer.singleShot(ms, QGuiApplication.quit)
    elif mode == "quit":
        QTimer.singleShot(ms, QGuiApplication.quit)
    else:
        QTimer.singleShot(ms, w["win"].close)
    return w


main.build_window = build_and_schedule
sys.exit(main.main([]))
