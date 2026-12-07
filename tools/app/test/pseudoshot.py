# SPDX-License-Identifier: MIT
"""Every page of the window in the pseudo-locale (o2gapp/i18n.py), checked for cut text, untranslated text and
QML warnings, with a screenshot of each. test/test_i18n.py runs it once per scale factor.

    QT_QPA_PLATFORM=offscreen OPEN2GPU_PSEUDO_LOCALE=1 [QT_SCALE_FACTOR=2] XDG_*=<temp> \\
        python3 test/pseudoshot.py <out-dir> [WxH]

Offscreen and software drawing only, fake GPUs (GPU1 without NVML, the default) and a made-up sysfs: no GPU or
driver call. The XDG folders and HOME must be temporary: profiles, settings and a finished run are written there.
The last line of stdout is JSON: pages, texts (visible texts looked at), cut, untranslated, warnings, size.

A text counts as cut when it is elided although it is translated text (data such as a path may elide), when it
is wider or taller than its own box while not wrapping or eliding, or when it reaches out of a box that has a
background (a card, button, chip, field, toast) or of a clipping parent or of the window. A text counts as
untranslated when it has letters but no "[[" and is not data: the seeded names, paths, monospaced text.
"""
import json
import os
import re
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
sys.path.insert(0, str(HERE))
sys.dont_write_bytecode = True
for v in ("XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_DATA_HOME", "XDG_RUNTIME_DIR"):
    if not os.environ.get(v, "").startswith(tempfile.gettempdir()):
        sys.exit(f"refusing: {v} must be a temporary folder")
if os.environ.get("QT_QPA_PLATFORM") != "offscreen" or os.environ.get("OPEN2GPU_PSEUDO_LOCALE") != "1":
    sys.exit("refusing: needs QT_QPA_PLATFORM=offscreen and OPEN2GPU_PSEUDO_LOCALE=1")
os.environ["QT_QUICK_BACKEND"] = "software"
os.environ.setdefault("QT_QUICK_CONTROLS_STYLE", "Basic")

from fakegpu import FakeNvml, make_sysfs                     # noqa: E402

work = Path(os.environ["XDG_DATA_HOME"]).parent / "pseudo-data"
work.mkdir(parents=True, exist_ok=True)
os.environ["O2G_SYS_PCI"], os.environ["O2G_SYS_MODULE"] = make_sysfs(work / "sysfs")
os.environ.pop("O2G_GPU_STOP_FILE", None)
os.environ.pop("O2G_GPU_GUARD", None)
VM_FILE = work / "GPU1_IN_VM"                                # made for the GPU1-in-a-VM steps only
VM_FILE.unlink(missing_ok=True)
os.environ["O2G_GPU1_IN_VM_FILE"] = str(VM_FILE)

from PySide6.QtCore import QObject, QPointF, QTimer, QtMsgType, qInstallMessageHandler   # noqa: E402
from PySide6.QtGui import QGuiApplication                    # noqa: E402
from PySide6.QtQuick import QQuickItem, QQuickWindow         # noqa: E402,F401  (before the window: typed wrappers)

from o2gapp import launcher, live, main, paths, profiles     # noqa: E402

FakeNvml.mode = "sysfs1"
live.Nvml = FakeNvml

out = Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)
W, H = (int(x) for x in (sys.argv[2] if len(sys.argv) > 2 else "1040x620").split("x"))

# --- data the pages show: settings pointing at fake files, three profiles, one finished run with frames ---
paths.ensure()
dl = work / "dxvk"
dl.mkdir(exist_ok=True)
for f in ("d3d11.dll", "dxgi.dll"):
    (dl / f).write_bytes(b"")
wine = work / "wine/bin/wine"
wine.parent.mkdir(parents=True, exist_ok=True)
wine.write_text("#!/bin/sh\n")
wine.chmod(0o755)
smoke = work / "d3d11smoke.exe"
smoke.write_bytes(b"")
profiles.save_settings(profiles.Settings(dxvk_dlls=str(dl), wine=str(wine), smoke_exe=str(smoke),
                                         gamescope="/bin/true", gpu_guard="none"))
exe = work / "Games/Demo Game/Demo.exe"
exe.parent.mkdir(parents=True, exist_ok=True)
exe.write_bytes(b"")
ac_exe = work / "Games/Arena/bin/Arena.exe"                  # next to anti-cheat: refused, with the warning
ac_exe.parent.mkdir(parents=True, exist_ok=True)
(work / "Games/Arena/EasyAntiCheat").mkdir(exist_ok=True)
ac_exe.write_bytes(b"")
NAMES = ["Demo Game", "Native Demo", "Quick smoke test", "Arena Demo"]
for p in (profiles.Profile(id="demo", name=NAMES[0], kind="wine", exe=str(exe)),
          profiles.Profile(id="native-demo", name=NAMES[1], kind="native", command="/bin/true", enabled=False),
          profiles.Profile(id="smoke", name=NAMES[2], kind="test", hidden=True),
          profiles.Profile(id="arena", name=NAMES[3], kind="wine", exe=str(ac_exe), enabled=False)):
    errs = profiles.save_profile(p)
    if errs:
        sys.exit(f"profile {p.name}: {errs}")
# title profiles (example data, not measured): one per status
from o2gapp import titles                                    # noqa: E402
EVIDENCE = {"run": "runs/demo/r1-detect", "detector": "step-f-v1", "log_sha256": "0123456789abcdef" * 4,
            "frames": 1200, "frames_with_cross": 1180, "resources": 1, "max_reads": 1, "mib_per_frame": 3.5,
            "max_copy_mib": 3.75, "classes_seen": ["texture"], "uncleared_first_reads": None,
            "mirrored_write_mib_per_frame": None, "simulated": False}
TITLES = [{"id": "demo", "name": "Demo Game", "match": {"exe": "Demo.exe"}, "api": "d3d11", "afr": "allowed",
           "reason": "", "copy_budget_mib": 16, "rules": {"texture": "copy"}, "evidence": EVIDENCE,
           "tested": "2026-12-01", "notes": "Example entry."},
          {"id": "native-demo", "name": "Native Demo", "match": {"exe": "true"}, "api": "vulkan", "afr": "refused",
           "reason": "Example reason: a frame resource larger than the copy budget.", "copy_budget_mib": None,
           "rules": {}, "evidence": None, "tested": "", "notes": ""},
          {"id": "other", "name": "Other Example", "match": {"exe": "Other.exe"}, "api": "d3d12", "afr": "untested",
           "reason": "", "copy_budget_mib": None, "rules": {}, "evidence": None, "tested": "", "notes": ""}]
tfile = work / "example.title-profiles.json"
tfile.write_text(json.dumps({"format": "open2gpu-title-profiles", "version": 1, "titles": TITLES}))
if titles.import_file(tfile)[1]:
    sys.exit("example titles do not import")
RUN = "20260101-120000-demo"
rd = paths.runs_dir() / RUN
rd.mkdir(parents=True, exist_ok=True)
csv = rd / "frames.csv"
t, rows = 1_000_000_000, ["frame,present_ns,gpu"]
for i in range(600):
    t += 16_666_667 if i % 50 else 25_000_000
    rows.append(f"{i},{t},{[0, 0, 1, 1, 1][i % 5]}")
csv.write_text("\n".join(rows) + "\n")
(rd / "env.txt").write_text(f"O2G_AFR=afr\nO2G_SPLIT=2:3\nO2G_PACER=tick\nO2G_PACER_HZ=60\nO2G_FRAMES_CSV={csv}\n")
(rd / "log.txt").write_text("open2gpu: exit=0\n")
REC = {"id": RUN, "dir": str(rd), "profile_id": "demo", "profile_name": NAMES[0], "kind": "wine", "enabled": True,
       "split": "2:3", "hidden": False, "frames_csv": str(csv), "started": 1_700_000_000.0,
       "ended": 1_700_000_065.0, "exit_code": 0, "state": "ended", "stopped_by_user": False}
launcher.write_record(REC)

# --- warnings: QML engine warnings and every Qt warning while the pages are shown ---
warnings = []
IGNORE = ("propagateSizeHints",)       # the offscreen platform's own notes, not the app's


def on_msg(kind, ctx, msg):
    if kind in (QtMsgType.QtWarningMsg, QtMsgType.QtCriticalMsg, QtMsgType.QtFatalMsg) \
            and not any(s in msg for s in IGNORE):
        warnings.append(msg)
    sys.stderr.write(msg + "\n")


qInstallMessageHandler(on_msg)
app = QGuiApplication(sys.argv)
os.environ["OPEN2GPU_REDUCED_MOTION"] = "1"
w = main.build_window("games")
if w["kind"] != "main":
    print(w.get("details", ""), file=sys.stderr)
    sys.exit("the main window did not load")
import shiboken6                                             # noqa: E402
from PySide6.QtQml import QQmlExpression                     # noqa: E402

win, eng, backend = w["win"], w["engine"], w["backend"]
qwin = win if isinstance(win, QQuickWindow) else shiboken6.wrapInstance(shiboken6.getCppPointer(win)[0], QQuickWindow)
win.resize(W, H)
GPU_NAMES = {FakeNvml().name(i) for i in range(2)}
# the analyser's own lines on the Results page are data (its report as written), not app text
VERDICT = "Verdict: SIMULATED (rules computed: PASS; NOT a verdict)"
REPORT_DATA = {VERDICT, "12ms C0': PASS", "12ms: PASS", "24ms: NO VERDICT", "PASS"}
DATA = sorted(set(NAMES) | GPU_NAMES | REPORT_DATA | {RUN, "Open2GPU", "easyanticheat"} | {e["name"] for e in TITLES}
              | {e.get("notes", "") for e in TITLES} - {""} | {e.get("reason", "") for e in TITLES} - {""},
              key=len, reverse=True)
BOXES = ("Card", "Btn", "Chip", "Field", "Toast", "Seg", "Toggle")


def js(expr, on=None):
    on = on or win
    e = QQmlExpression(eng.contextForObject(on), on, expr)
    v = e.evaluate()
    if e.hasError():
        raise RuntimeError(f"js {expr[:80]}: {e.error().toString()}")
    return v[0] if isinstance(v, tuple) else v


def untranslated(text):
    rest = text
    for d in DATA:
        rest = rest.replace(d, "")
    rest = re.sub(r"(?:~|/)[^\s,;)]*", "", rest)               # paths
    rest = re.sub(r"\[\[.*?\]\]", "", rest, flags=re.S)
    rest = re.sub(r"\b[\w.-]+\.(sh|txt|json|csv|md|exe|dll)\b", "", rest)   # file names
    return bool(re.search(r"[A-Za-z]", rest)) and "[[" not in text


# Walks the item tree in QML's own JS (enum properties such as wrapMode do not convert to Python) and returns
# each visible text with its box, and the boxes of its ancestors, in window coordinates.
WALK = r"""(function () {
    const out = [];
    function type(it) { return String(it).replace(/\(.*$/, "").replace(/_QMLTYPE_\d+|_QML_\d+/, "") }
    function rect(it, w, h) { const p = it.mapToItem(null, 0, 0); return [p.x, p.y, p.x + w, p.y + h] }
    function walk(it) {
        if (!it.visible || it.opacity === 0) return;
        if (it.wrapMode !== undefined && it.elide !== undefined && typeof it.text === "string" && it.contentWidth !== undefined) {
            const anc = [];
            for (let p = it.parent; p && p.parent; p = p.parent) {
                const pt = type(p);
                const flick = p.contentY !== undefined || (p.parent && p.parent.contentY !== undefined);
                anc.push({ type: pt, clip: p.clip, flick: flick, rect: rect(p, p.width, p.height) });
            }
            // the layer: the dialog it is in (a dialog draws over the page), else the top item under the window
            let layer = it;
            while (layer.parent && layer.parent !== win.contentItem && layer.Accessible.role !== Accessible.Dialog)
                layer = layer.parent;
            const cw = Math.min(it.contentWidth, (it.elide || it.wrapMode) ? it.width : it.contentWidth);
            const chh = Math.min(it.contentHeight, it.height > 0 && it.elide ? it.height : it.contentHeight);
            const ha = it.effectiveHorizontalAlignment, va = it.verticalAlignment;
            const dx = ha === Text.AlignRight ? it.width - cw : ha === Text.AlignHCenter ? (it.width - cw) / 2 : 0;
            const dy = va === Text.AlignBottom ? it.height - chh : va === Text.AlignVCenter ? (it.height - chh) / 2 : 0;
            const ink = it.mapToItem(null, Math.max(0, dx), Math.max(0, dy));
            out.push({ layer: String(layer), ink: [ink.x, ink.y, ink.x + cw, ink.y + chh], type: type(it), text: it.text, w: it.width, h: it.height, cw: it.contentWidth, ch: it.contentHeight,
                       wrap: it.wrapMode, elide: it.elide, truncated: it.truncated === true, mono: it.font.fixedPitch === true
                       || /mono/i.test(it.font.family) || it.font.family === Theme.mono,
                       rect: rect(it, it.elide ? it.width : Math.max(it.width, it.contentWidth), it.elide ? Math.min(it.height, it.contentHeight) : it.contentHeight),
                       anc: anc });
        }
        for (let i = 0; i < it.children.length; i++) walk(it.children[i]);
    }
    walk(win.contentItem);
    return JSON.stringify(out);
})()"""


# Scroll every visible scrolling area (Flickable) to a fraction of its length; returns how many there are.
SCROLL = r"""(function (frac) {
    let n = 0;
    function walk(it) {
        if (!it.visible) return;
        if (it.contentY !== undefined && it.contentHeight > it.height) {
            it.contentY = frac * (it.contentHeight - it.height); n++;
        }
        for (let i = 0; i < it.children.length; i++) walk(it.children[i]);
    }
    walk(win.contentItem);
    return n;
})(%s)"""


def check(page):
    found_cut, found_raw, n = [], [], 0
    W2 = qwin.width()
    texts = []
    for t in json.loads(js(WALK)):
        text = t["text"]
        if not re.search(r"[A-Za-z]", text):
            continue
        n += 1
        where = f"{page}: {text[:70]!r}"
        if t["truncated"] and "[[" in text and not re.search(r"\w/\w", text):   # a path may elide
            found_cut.append(f"{where} is elided")
        if not t["wrap"] and not t["elide"] and t["cw"] > t["w"] + 1:
            found_cut.append(f"{where} is {t['cw']:.0f} wide in a {t['w']:.0f} box")
        if t["ch"] > t["h"] + 1 and not t["elide"]:
            found_cut.append(f"{where} is {t['ch']:.0f} tall in a {t['h']:.0f} box")
        x0, y0, x1, y1 = t["rect"]
        if x0 < -1 or x1 > W2 + 1:
            found_cut.append(f"{where} reaches out of the window ({x0:.0f}..{x1:.0f} of {W2})")
        hidden = False
        for a in t["anc"]:                     # wholly outside a clipping parent: hidden (a closed section), not cut
            px0, py0, px1, py1 = a["rect"]
            if a["clip"] and (x0 >= px1 or x1 <= px0 or y0 >= py1 or y1 <= py0):
                hidden = True
                break
        if hidden:
            n -= 1
            continue
        ink = list(t["ink"])                   # the part that is drawn: cut by every clipping parent (a text
        for a in t["anc"]:                     # half scrolled under a footer is not drawn over the footer)
            if a["clip"]:
                px0, py0, px1, py1 = a["rect"]
                ink = [max(ink[0], px0), max(ink[1], py0), min(ink[2], px1), min(ink[3], py1)]
        t["ink"] = ink
        texts.append(t)
        scrolled = False                       # inside a scrolling area: being cut at its top or bottom is scrolling
        for a in t["anc"]:
            px0, py0, px1, py1 = a["rect"]
            side = x1 > px1 + 1 or x0 < px0 - 1
            vert = y1 > py1 + 1 or y0 < py0 - 1
            scrolled = scrolled or a["flick"]
            if a["clip"] and (side or (vert and not scrolled)):
                found_cut.append(f"{where} reaches out of a clipping {a['type']}")
                break
            # every box with a background around it (a chip in a card: both), so a control that runs out of its
            # card is caught too, not only a text out of its own button
            if a["type"].startswith(BOXES) and (side or (vert and not scrolled)):
                found_cut.append(f"{where} reaches out of its {a['type']} ({x0:.0f},{y0:.0f}..{x1:.0f},{y1:.0f} "
                                 f"in {px0:.0f},{py0:.0f}..{px1:.0f},{py1:.0f})")
                break
        if not t["mono"] and untranslated(text):
            found_raw.append(where)
    # two texts drawn over each other (a label running into its neighbour), within one layer (a dialog over a
    # page is a different layer)
    shown = [t for t in texts if t["text"].strip()]
    for i, a in enumerate(shown):
        ax0, ay0, ax1, ay1 = a["ink"]
        for b in shown[i + 1:]:
            if a["layer"] != b["layer"]:
                continue
            bx0, by0, bx1, by1 = b["ink"]
            if min(ax1, bx1) - max(ax0, bx0) > 2 and min(ay1, by1) - max(ay0, by0) > 2:
                found_cut.append(f"{page}: {a['text'][:40]!r} and {b['text'][:40]!r} overlap")
    return found_cut, found_raw, n


def show_help():
    js("help.open = true")


def show_error():
    js("help.open = false")
    backend.errorRaised.emit("[[Test error]]", "Traceback (most recent call last):\n  test only")


def gpu1_vm(on, then):
    def f():
        if on:
            VM_FILE.write_text("example\n")
        else:
            VM_FILE.unlink(missing_ok=True)
            end = time.monotonic() + 10                      # both GPUs listed again before the shot, so the
            while time.monotonic() < end and len(backend.gpus) < 2:   # rail is not caught mid-change
                app.processEvents()
                time.sleep(0.02)
        backend._update_gpu_state()
        then()
    return f


def open_results():
    """An example series (SYNTHETIC, marked SIMULATED) with both analyser reports: every part of the Results page."""
    from test_results import series, write_reports
    ser = work / "example-series"
    if not ser.exists():
        series(ser, costs=("12ms", "24ms"), g3=3, g5=2)
        (ser / "SIMULATED").write_text("example data for the screenshots; never evidence\n")
        bad = ser / "24ms" / "g3" / "r02"
        (bad / "guard.invalid").write_text("GAME_APPEARED a game started during the run\n")
        write_reports(work / "example-analysis", verdict=VERDICT)
    page = win.findChild(QObject, "resultsPage")
    js(f"openSeries({json.dumps(ser.as_uri())})", page)
    js(f"openReport({json.dumps((work / 'example-analysis').as_uri())})", page)


def gpu_mode(mode, then):
    def f():
        backend.saveSettings(dict(backend.settings, gpu_mode=mode))
        backend._update_gpu_state()
        then()
    return f


def go(key, select=None):
    def f():
        js("help.open = false")
        js(f"win.goKey('{key}')")
        if key == "live":
            backend._attach(dict(REC))
        if select:
            backend.selectRequested.emit(select)
    return f


def dry_run():
    js("dryOpen = true", win.findChild(QObject, "editor"))


def titles_import():
    js(f"show({json.dumps(tfile.as_uri())})", win.findChild(QObject, "titlesImportDialog"))


def titles_import_closed():
    js("open = false", win.findChild(QObject, "titlesImportDialog"))


STEPS = [("games", go("games")), ("editor", go("games", "demo")), ("editor-dry-run", dry_run),
         ("editor-refused", go("games", "arena")), ("editor-one-gpu", go("games", "native-demo")),
         ("live", go("live")), ("runs", go("runs")), ("titles", go("titles")), ("titles-import", titles_import),
         ("settings", lambda: (titles_import_closed(), go("settings")())), ("health", go("health")),
         ("guide", go("guide")), ("gpu1-vm-games", gpu1_vm(True, go("games"))), ("gpu1-vm-live", go("live")),
         ("gpu1-vm-guide", go("guide")), ("gpu1-vm-health", go("health")),
         ("results", gpu1_vm(False, go("results"))), ("results-series", open_results),
         ("results-runs", lambda: js("scrollView.contentY = scrollView.contentHeight - scrollView.height",
                                     win.findChild(QObject, "resultsPage"))),
         ("one-gpu-settings", gpu_mode("one", go("settings"))), ("one-gpu-games", go("games")),
         ("one-gpu-guide", go("guide")), ("one-gpu-health", go("health")),
         ("help", gpu_mode("two", show_help)), ("error", show_error)]
result = {"pages": 0, "texts": 0, "cut": [], "untranslated": [], "warnings": warnings, "size": None}
queue = list(STEPS)


def step():
    try:
        _step()
    except Exception:
        import traceback
        traceback.print_exc()
        app.exit(1)


def _step():
    if not queue:
        app.quit()
        return
    name, act = queue.pop(0)
    act()

    def shoot():
        try:
            _shoot()
        except Exception:
            import traceback
            traceback.print_exc()
            app.exit(1)

    def _shoot():
        img = qwin.grabWindow()
        img.save(str(out / f"{len(STEPS) - len(queue):02d}-{name}.png"))
        result["size"] = [img.width(), img.height()]
        result["pages"] += 1
        # every scrolling area at the top, then a quarter further each time down to its end: text below the fold
        # is checked too; each finding once
        seen = set()
        for frac in (0, 0.25, 0.5, 0.75, 1):
            js(SCROLL % frac)
            app.processEvents()
            cut, raw, n = check(name)
            result["texts"] += n
            for f in cut:
                if f not in seen:
                    seen.add(f)
                    result["cut"].append(f)
            for f in raw:
                if f not in seen:
                    seen.add(f)
                    result["untranslated"].append(f)
        js(SCROLL % 0)
        QTimer.singleShot(50, step)
    QTimer.singleShot(900, shoot)


QTimer.singleShot(1200, step)
code = app.exec()
backend.shutdown()
print(json.dumps(result), flush=True)
os._exit(code)
