# SPDX-License-Identifier: MIT
"""Offscreen screenshots of every page (no window on any screen: Qt's offscreen platform).
SNAP_STEPS: comma list of pages (games, games:<profile>, live, runs, settings, health, guide), wait:<ms>,
launch:<profile> and stop (the backend calls behind the Launch and Stop buttons),
js:<object>:<expr> (evaluate QML JS on the item with that objectName, e.g. js:editor:dryOpen=true)
tab:<n> (press Tab n times, for focus screenshots) and shot:<name> (a screenshot without moving). SNAP_SEP changes the step separator (default ",").

    QT_QPA_PLATFORM=offscreen XDG_CONFIG_HOME=... python3 test/snap.py <out-dir> [WxH]

Use a throwaway XDG_CONFIG_HOME / XDG_STATE_HOME / XDG_DATA_HOME so real profiles stay untouched.
GPU data is fake unless SNAP_REAL_GPUS=1 (reading NVML is GPU work): SNAP_FAKE_GPUS=ok|sysfs1|one|down|stall
(default ok; sysfs1: GPU1 without NVML, the app's default since docs/nvml-policy.md), and the PCI devices come from a made-up sysfs tree (fakegpu.make_sysfs) unless SNAP_REAL_GPUS=1;
SNAP_GPU_STOP=1 makes a throwaway GPU_STOP file so the "work stopped" state shows.
"""
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
sys.dont_write_bytecode = True
if os.environ.get("QT_QPA_PLATFORM") != "offscreen":
    sys.exit("refusing: set QT_QPA_PLATFORM=offscreen")
os.environ["QT_QUICK_BACKEND"] = "software"
os.environ.setdefault("QT_QUICK_CONTROLS_STYLE", "Basic")
# never the real app folders: any XDG folder not given points into a throwaway folder (HOME too)
_missing = [v for v in ("XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_DATA_HOME") if not os.environ.get(v)]
if _missing:
    import tempfile
    _tmp = tempfile.mkdtemp(prefix="o2g-snap-")
    for v in _missing:
        os.environ[v] = os.path.join(_tmp, v.split("_")[1].lower())
    os.environ["HOME"] = os.path.join(_tmp, "home")
    print(f"snap: {', '.join(_missing)} not set; using {_tmp}", file=sys.stderr)

from PySide6.QtCore import QTimer, QUrl                      # noqa: E402
from PySide6.QtGui import QGuiApplication, QFontDatabase     # noqa: E402
from PySide6.QtQml import QQmlApplicationEngine              # noqa: E402

from o2gapp import live, paths                               # noqa: E402

if os.environ.get("SNAP_REAL_GPUS") != "1":
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    from fakegpu import FakeNvml                              # noqa: E402
    FakeNvml.mode = os.environ.get("SNAP_FAKE_GPUS", "ok")
    live.Nvml = FakeNvml
    if FakeNvml.mode == "stall":
        live.STALL_S = 1.0
    # made-up sysfs too: the health check and the setup guide read no real device file
    import tempfile
    from fakegpu import make_sysfs                            # noqa: E402
    _pci, _mod = make_sysfs(tempfile.mkdtemp(), gpus=1 if FakeNvml.mode == "one" else 2)
    os.environ["O2G_SYS_PCI"], os.environ["O2G_SYS_MODULE"] = _pci, _mod
if os.environ.get("SNAP_GPU_STOP") == "1":
    import tempfile
    _stop = Path(tempfile.mkdtemp()) / "GPU_STOP"
    _stop.write_text("test\n")
    os.environ["O2G_GPU_STOP_FILE"] = str(_stop)
from o2gapp.backend import Backend                           # noqa: E402

out = Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)
w, h = (int(x) for x in (sys.argv[2] if len(sys.argv) > 2 else "1280x800").split("x"))
steps = os.environ.get("SNAP_STEPS", "games,live,runs,settings").split(os.environ.get("SNAP_SEP", ","))

import faulthandler
faulthandler.dump_traceback_later(60, exit=True)
app = QGuiApplication(sys.argv)
backend = Backend(reduced_motion=os.environ.get("OPEN2GPU_REDUCED_MOTION") == "1")
eng = QQmlApplicationEngine()
ctx = eng.rootContext()
ctx.setContextProperty("app", backend)
ctx.setContextProperty("startPage", "games")
ctx.setContextProperty("startSelect", os.environ.get("SNAP_SELECT", ""))
ctx.setContextProperty("monoFamily", QFontDatabase.systemFont(QFontDatabase.SystemFont.FixedFont).family())
ctx.setContextProperty("windowState", {"w": w, "h": h, "maximized": False})
ctx.setContextProperty("textScaleFactor", float(os.environ.get("OPEN2GPU_TEXT_SCALE", "") or 1))
eng.warnings.connect(lambda ws: [print("QML:", x.toString(), file=sys.stderr) for x in ws])
eng.load(QUrl.fromLocalFile(str(paths.app_root() / "qml" / "Main.qml")))
if not eng.rootObjects():
    sys.exit("QML failed to load")
import shiboken6
from PySide6.QtQuick import QQuickWindow
win = eng.rootObjects()[0]
qwin = shiboken6.wrapInstance(shiboken6.getCppPointer(win)[0], QQuickWindow)
win.resize(w, h)
qwin.requestActivate()                      # keyboard focus works in the offscreen window too

queue = []
for i, s in enumerate(steps):
    if s.startswith("wait:"):                  # wait:<ms>
        queue.append(("wait", int(s[5:])))
        continue
    if s.startswith("js:"):                    # js:<objectName>:<expression>
        queue.append(("js", s[3:]))
        continue
    if s.startswith("tab:"):
        queue.append(("tab", int(s[4:])))
        continue
    if s.startswith("shot:"):
        queue.append(("shot", f"{i:02d}-{s[5:]}"))
        continue
    if s.startswith("launch:") or s == "stop":  # the same calls the Launch and Stop buttons make
        queue.append((s.split(":")[0], s.split(":", 1)[-1]))
        continue
    queue.append(("go", s))
    queue.append(("shot", f"{i:02d}-{s.replace(':', '-')}"))


def tick():
    try:
        _tick()
    except Exception:
        import traceback
        traceback.print_exc()
        app.exit(1)


def _tick():
    if not queue:
        app.quit()
        return
    act, arg = queue.pop(0)
    if act == "wait":
        QTimer.singleShot(arg, tick)
    elif act == "launch":
        print("launch", arg, dict(backend.launch(arg)))
        QTimer.singleShot(100, tick)
    elif act == "js":
        from PySide6.QtCore import QObject
        from PySide6.QtQml import QQmlExpression
        name, expr = arg.split(":", 1)
        obj = win.findChild(QObject, name)
        if obj is None:
            sys.exit(f"no item named {name}")
        e = QQmlExpression(eng.contextForObject(obj), obj, expr)
        v = e.evaluate()
        if e.hasError():
            sys.exit(f"js error: {e.error().toString()}")
        print("js", name, expr, "->", v[0] if isinstance(v, tuple) else v)
        QTimer.singleShot(600, tick)
    elif act == "tab":
        from PySide6.QtCore import QEvent, Qt
        from PySide6.QtGui import QKeyEvent
        for _ in range(arg):
            for t in (QEvent.Type.KeyPress, QEvent.Type.KeyRelease):
                app.sendEvent(qwin, QKeyEvent(t, Qt.Key.Key_Tab, Qt.KeyboardModifier.NoModifier))
            app.processEvents()
        QTimer.singleShot(400, tick)
    elif act == "stop":
        print("stop", backend.stopRun())
        QTimer.singleShot(100, tick)
    elif act == "go":
        if ":" in arg:                         # games:<profile-id> selects a profile
            page, sel = arg.split(":", 1)
            win.goKey(page)
            backend.selectRequested.emit(sel)
        else:
            win.goKey(arg)
        QTimer.singleShot(900, tick)
    else:
        qwin.grabWindow().save(str(out / f"{arg}.png"))
        print("saved", out / f"{arg}.png")
        QTimer.singleShot(50, tick)


QTimer.singleShot(1200, tick)
app.exec()
backend.shutdown()
if os.environ.get("SNAP_GPU_STOP") == "1":
    _stop.unlink()
    _stop.parent.rmdir()
os._exit(0)          # a fake stalled sampler thread may still be waiting
