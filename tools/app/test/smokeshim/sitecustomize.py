# SPDX-License-Identifier: MIT
"""Test only, never packaged: Python loads this at start when PYTHONPATH holds this folder. It lets the tests
smoke-test a packaged copy of the app (an AppDir) through its own starter, without a GPU and without a window
that stays open (test_backend.TestAppImage).

Active only with O2G_SMOKE_QUIT_MS and O2G_SMOKE_APP_ROOT (the packaged app folder) set. Then:
- the bench's NVML wrapper is replaced by one that refuses to open, so no driver call can happen even if the
  stop file were missing;
- the window quits that many ms after it was built, and one line tells what loaded and from where.
"""
import os
import sys

_ms = os.environ.get("O2G_SMOKE_QUIT_MS")
_root = os.environ.get("O2G_SMOKE_APP_ROOT")
if _ms and _root:
    sys.path.insert(0, os.path.join(os.path.dirname(_root), "bench"))
    sys.path.insert(0, _root)
    import o2gbench.nvml as _nv

    class _Blocked:
        opened = 0

        def __init__(self, *a, **k):
            type(self).opened += 1
            raise RuntimeError("smoke test: NVML is blocked")

    _nv.Nvml = _Blocked
    from o2gapp import main as _main
    _build = _main.build_window

    def _build_and_quit(*a, **k):
        from PySide6.QtCore import QTimer
        from PySide6.QtGui import QGuiApplication
        from o2gapp import live, paths
        w = _build(*a, **k)
        print(f"smoke: kind={w['kind']} app={paths.app_root()} live={live.__file__} "
              f"nvml_blocked={live.Nvml is _Blocked}", flush=True)

        def done():
            print(f"smoke: quit nvml_opens={_Blocked.opened}", flush=True)
            QGuiApplication.quit()
        QTimer.singleShot(int(_ms), done)
        return w

    _main.build_window = _build_and_quit
