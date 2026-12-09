# SPDX-License-Identifier: MIT
"""Tests for the QML-facing backend, the window entry point, paths, brand and packaging.

Offscreen Qt with the software renderer and a fake NVML: no window on any screen, no GPU call.
Run from tools/app:  python3 -m unittest test.test_backend
"""
import contextlib
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time
import unittest
from contextlib import contextmanager
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
sys.path.insert(0, str(HERE))
sys.dont_write_bytecode = True
os.environ["QT_QPA_PLATFORM"] = "offscreen"        # never a window on a real screen
os.environ["QT_QUICK_BACKEND"] = "software"        # CPU drawing only

from test_app import Base          # noqa: E402  (temp XDG folders, fake build)

try:
    from PySide6.QtGui import QGuiApplication
    from PySide6.QtQml import QQmlApplicationEngine  # noqa: F401
    HAVE_QT, QT_ERROR = True, ""
except ImportError as e:           # PySide6 missing, or a library it needs (libEGL, libxkbcommon...): Qt tests skip
    HAVE_QT, QT_ERROR = False, str(e)

if not HAVE_QT and os.environ.get("O2G_REQUIRE_QT") == "1":
    # CI sets this: a runner without a Qt library must fail, not pass with every Qt test skipped
    raise ImportError(f"O2G_REQUIRE_QT=1 but PySide6 cannot load: {QT_ERROR}")

needs_qt = unittest.skipUnless(HAVE_QT, f"PySide6 cannot load: {QT_ERROR}")


# the rail's pages, in order (Main.qml pages)
PAGE_KEYS = ("games", "live", "runs", "titles", "settings", "health", "guide", "results")


def qt_app():
    return QGuiApplication.instance() or QGuiApplication([])


@contextmanager
def quiet_qt():
    """Collect Qt's own log lines (a QML load error) and Python's stderr instead of printing them: for tests
    that break QML on purpose, so the test log shows no error that is not one. Yields the Qt lines."""
    from PySide6.QtCore import qInstallMessageHandler
    got = []
    old = qInstallMessageHandler(lambda mode, ctx, msg: got.append(msg))
    try:
        with contextlib.redirect_stderr(io.StringIO()):
            yield got
    finally:
        qInstallMessageHandler(old)


@needs_qt
class TestBackend(Base):
    def setUp(self):
        super().setUp()
        self.qapp = qt_app()
        from o2gapp import live
        from fakegpu import FakeNvml
        self._nvml = live.Nvml
        FakeNvml.mode = "ok"
        live.Nvml = FakeNvml                # never the real driver
        from o2gapp.backend import Backend
        self.b = Backend(reduced_motion=True)

    def tearDown(self):
        self.drop_backend()
        from o2gapp import live
        live.Nvml = self._nvml
        super().tearDown()

    def drop_backend(self):
        """Shut the backend down and delete it here, in the main thread. Left to Python's garbage collector,
        it can be deleted later from another thread (a GPU sampler's), and a Qt timer of a later test then
        fires on a dead object: the app tests' rare segfault."""
        from o2gapp import main
        main.close_window(self.qapp, {"backend": self.b})

    def test_profile_slots_roundtrip(self):
        d = self.b.newProfile("native")
        self.assertEqual(d["name"], "New game")
        d.update(command="true", enabled=False)
        r = self.b.saveProfile(d)
        self.assertTrue(r["ok"], r["errors"])
        self.assertEqual([p["id"] for p in self.b.profiles], [r["id"]])
        self.b.setEnabled(r["id"], True)
        self.assertTrue(self.b.profiles[0]["enabled"])
        self.assertTrue(self.b.deleteProfile(r["id"]))
        self.assertEqual(self.b.profiles, [])
        self.assertEqual(self.b.newProfile("test")["hidden"], True)
        self.assertEqual(self.b.newProfile("bogus")["kind"], "wine")

    def test_save_refuses_invalid(self):
        r = self.b.saveProfile({"name": "", "kind": "native", "command": ""})
        self.assertFalse(r["ok"])
        self.assertEqual(len(r["errors"]), 2)

    def test_field_problems_map(self):
        fp = self.b.fieldProblems({"name": "", "kind": "wine", "exe": str(self.root / "no.exe"), "args": "'x"})
        self.assertEqual(set(fp) - {"settings"}, {"name", "exe", "args"})
        self.assertIn("settings", fp)       # no Wine or DXVK build configured in this temp home

    def test_dry_run_slot_writes_nothing(self):
        from o2gapp import paths
        before = sorted(paths.runs_dir().rglob("*"))
        r = self.b.dryRun({"name": "N", "kind": "native", "command": "true", "enabled": False})
        self.assertTrue(r["ok"], r["errors"])
        self.assertIn("## run.sh", r["text"])
        self.assertEqual(sorted(paths.runs_dir().rglob("*")), before)

    def test_preview_env_and_pacer_slots(self):
        rows = self.b.previewEnv({"name": "W", "kind": "wine", "exe": "x.exe", "enabled": True})
        keys = [r["k"] for r in rows]
        self.assertIn("O2G_AFR", keys)
        self.assertIn("O2G_PACER", keys)
        self.assertEqual(self.b.pacerNote("tick"), "")
        self.assertIn("patent", self.b.pacerNote("ema"))
        self.assertEqual([o["value"] for o in self.b.pacerOptions()], ["tick", "ema", "off"])
        self.assertTrue(self.b.pacerStatus({"name": "W", "kind": "wine", "enabled": False}))

    def test_settings_slots(self):
        s = self.fake_build().to_dict()
        chk = self.b.checkSettings(s)
        self.assertEqual(chk["dxvk_dlls"]["state"], "ok")
        self.assertEqual(self.b.saveSettings(s), [])
        self.assertEqual(self.b.settings["wine"], s["wine"])
        self.assertTrue(self.b.saveSettings(dict(s, wine=str(self.root / "none"))))

    def test_launch_refused_while_gpu_stop_set(self):
        stop = self.root / "GPU_STOP"
        stop.write_text("x")
        os.environ["O2G_GPU_STOP_FILE"] = str(stop)
        r = self.b.saveProfile({"name": "N", "kind": "native", "command": "true", "enabled": False})
        res = self.b.launch(r["id"])
        self.assertFalse(res["ok"])
        self.assertIn("stop file", " ".join(res["errors"]))
        self.assertEqual(self.b.gpuState["state"], "stop")
        self.assertEqual(self.b.runs, [])
        self.assertFalse(self.b.launch("no-such-id")["ok"])

    def test_gpu_rows_from_fake_nvml(self):
        for _ in range(100):
            self.qapp.processEvents()
            if len(self.b.gpus) == 2:
                break
            time.sleep(0.05)
        self.assertEqual(len(self.b.gpus), 2)
        self.assertEqual(self.b.gpuState["state"], "ok")

    def test_gpu1_without_nvml_reaches_the_window_unread(self):
        from fakegpu import FakeNvml
        self.drop_backend()
        FakeNvml.mode = "sysfs1"
        try:
            from o2gapp.backend import Backend
            self.b = Backend(reduced_motion=True)
            end = time.monotonic() + 15
            while time.monotonic() < end:
                self.qapp.processEvents()
                if len(self.b.gpus) == 2 and "pcie_gen" in self.b.gpus[1]:
                    break
                time.sleep(0.05)
            self.assertEqual(len(self.b.gpus), 2, self.b.gpus)
            g0, g1 = self.b.gpus
            self.assertTrue(g0["nvml"])
            self.assertFalse(g1["nvml"])
            self.assertEqual((g1["util_pct"], g1["mem_used_mib"], g1["vram_total_mib"]), (-1, -1, 0))
            self.assertEqual((g1["pcie_gen"], g1["pcie_width"]), (-1, -1))   # listed, not read (no polling)
            self.assertIs(g1["polled"], False)
            self.assertEqual(self.b.gpuState["state"], "ok")
        finally:
            FakeNvml.mode = "ok"

    def test_shutdown_stops_every_timer(self):
        from PySide6.QtCore import QTimer
        timers = self.b.findChildren(QTimer)
        self.assertTrue(timers and any(tm.isActive() for tm in timers))
        self.b.shutdown()
        self.assertEqual([tm.interval() for tm in timers if tm.isActive()], [])

    def test_sampling_row_is_read_only_policy_text(self):
        info = self.b.samplingInfo({}, {})
        self.assertEqual(info["state"], "ok")
        self.assertEqual(info["gpu1_nvml_ms"], 0)
        self.assertIn("GPU1 is not read at all: no NVML call and no device file", info["text"])
        self.assertIn("cannot be turned on in the app: it needs at least 5 s", info["text"])
        self.assertIn("a separate check has cleared that rate", info["text"])
        stop = self.root / "GPU_STOP"
        stop.write_text("x")
        os.environ["O2G_GPU_STOP_FILE"] = str(stop)
        info = self.b.samplingInfo({}, {})
        self.assertEqual(info["state"], "warn")
        self.assertTrue(info["text"].startswith("GPU_STOP is set: no NVML call is made at all"))
        self.assertNotIn("GPU0 is read through NVML (", info["text"])     # nothing that says a reading is taken now
        self.assertIn("cannot be turned on in the app", info["text"])
        self.assertFalse([n for n in dir(self.b) if "gpu1" in n.lower() and n.lower().startswith("set")])

    def test_saved_diagnostics_count_nvml_calls(self):
        import zipfile
        from fakegpu import FakeNvml
        self.drop_backend()
        FakeNvml.mode = "sysfs1"
        try:
            from o2gapp.backend import Backend
            self.b = Backend(reduced_motion=True)
            end = time.monotonic() + 15
            while time.monotonic() < end and (self.b.sampler.nvml_calls() or {}).get("0", 0) < 3:
                self.qapp.processEvents()
                time.sleep(0.05)
            d = self.b.saveDiagnostics()
            self.assertTrue(d["ok"], d)
            with zipfile.ZipFile(d["path"]) as zf:
                text = next(zf.read(n).decode() for n in zf.namelist() if n.endswith("/gpu-sampling.txt"))
            self.assertRegex(text, r"NVML calls since the app started: GPU0 [1-9][0-9]*, GPU1 0; ")
        finally:
            FakeNvml.mode = "ok"

    def test_export_report_slot(self):
        from o2gapp import launcher, paths
        d = paths.runs_dir() / "20260101-000000-x"
        d.mkdir(parents=True)
        launcher.write_record({"id": d.name, "dir": str(d), "profile_name": "X", "kind": "native",
                               "enabled": False, "state": "ended", "exit_code": 0})
        r = self.b.exportReport(d.name)
        self.assertTrue(r["ok"], r)
        self.assertTrue((d / "report.md").is_file())
        self.assertFalse(self.b.exportReport("nope")["ok"])
        self.assertFalse(self.b.exportReport("")["ok"])

    def fake_running_run(self):
        from o2gapp import launcher, paths
        d = paths.runs_dir() / "20260101-000000-live"
        d.mkdir(parents=True)
        (d / "env.txt").write_text("O2G_AFR=afr\nO2G_SPLIT=2:3\nO2G_PACER=tick\nO2G_PACER_HZ=60\n")
        csv = d / "frames.csv"
        rec = {"id": d.name, "dir": str(d), "profile_name": "Live", "kind": "native", "enabled": True,
               "split": "2:3", "frames_csv": str(csv), "state": "running", "started": time.time()}
        launcher.write_record(rec)
        return rec, csv

    def test_overlay_follows_the_frame_feed(self):
        from o2gapp import overlay
        rec, csv = self.fake_running_run()
        self.b._attach(rec)
        self.assertTrue(self.b.overlay["stale"])               # nothing written yet
        fr = overlay.fake_frames(300, split=(2, 3))
        csv.write_text("frame,present_ns,gpu\n" + "".join(f"{f.frame},{f.present_ns},{f.gpu}\n" for f in fr)
                       + "300,99")                             # half-written last line
        self.b._poll_frames(force=True)
        ov = self.b.overlay
        self.assertEqual(ov["mode"], "afr")
        self.assertEqual(ov["split"], "2:3")
        self.assertEqual(ov["pacer"], "tick 60 Hz")
        self.assertEqual(ov["frames_total"], 300)
        self.assertFalse(ov["stale"])
        self.assertTrue(ov["running"])

    def test_overlay_under_gpu_stop(self):
        rec, csv = self.fake_running_run()
        stop = self.root / "GPU_STOP"
        stop.write_text("x")
        os.environ["O2G_GPU_STOP_FILE"] = str(stop)
        self.b._attach(rec)
        self.b._update_gpu_state()
        self.b._update_live()
        ov = self.b.overlay
        self.assertEqual(ov["gpus"], [])
        self.assertIn("GPU_STOP", ov["gpu_note"])

    def test_overlay_of_an_ended_run_is_not_live(self):
        rec, csv = self.fake_running_run()
        csv.write_text("frame,present_ns,gpu\n0,1000,0\n1,2000000,1\n")
        rec["state"] = "ended"
        self.b._attach(rec)
        self.assertFalse(self.b.overlay["running"])
        self.assertTrue(self.b.overlay["stale"])

    def test_health_check_slot(self):
        r = self.b.healthCheck()
        self.assertIn(r["state"], ("ok", "warn", "error"))
        self.assertTrue(r["summary"])
        self.assertIn("disk", [c["id"] for c in r["checks"]])

    def test_show_page_and_clipboard(self):
        got = []
        self.b.pageRequested.connect(got.append)
        self.b.showPage("settings")
        self.b.showPage("health")
        self.b.showPage("nowhere")
        self.assertEqual(got, ["settings", "health"])
        toasts = []
        self.b.toast.connect(lambda t, k: toasts.append(t))
        self.b.copyText("hello")
        self.assertEqual(QGuiApplication.clipboard().text(), "hello")
        self.assertTrue(toasts)


@needs_qt
class TestQmlLoads(Base):
    """Every QML file compiles and the main window builds, offscreen, with the fake GPU data."""

    def test_main_window_loads_without_warnings(self):
        qapp = qt_app()
        from PySide6.QtCore import QUrl
        from PySide6.QtQml import QQmlApplicationEngine
        from o2gapp import live, paths
        from fakegpu import FakeNvml
        old, live.Nvml = live.Nvml, FakeNvml
        from o2gapp.backend import Backend
        from o2gapp import main
        b = Backend(reduced_motion=True)
        w = {"backend": b}
        try:
            eng = w["engine"] = QQmlApplicationEngine()
            warns = []
            eng.warnings.connect(lambda ws: warns.extend(w.toString() for w in ws))
            ctx = eng.rootContext()
            ctx.setContextProperty("app", b)
            ctx.setContextProperty("startPage", "games")
            ctx.setContextProperty("startSelect", "")
            ctx.setContextProperty("monoFamily", "monospace")
            ctx.setContextProperty("windowState", {"w": 1100, "h": 700, "maximized": False})
            eng.load(QUrl.fromLocalFile(str(paths.app_root() / "qml" / "Main.qml")))
            self.assertTrue(eng.rootObjects())
            for _ in range(10):
                qapp.processEvents()
            self.assertEqual(warns, [])
        finally:
            main.close_window(qapp, w)         # window, then engine, then backend, deleted now
            live.Nvml = old


class AppWindow(Base):
    """The app's main window, offscreen, with fake GPU data, games, title profiles and a run (no tests of its own)."""
    WIN = (1280, 800)

    def setUp(self):
        super().setUp()
        self.qapp = qt_app()
        self.eng = None
        from o2gapp import launcher, live, paths, profiles
        from fakegpu import FakeNvml
        self._nvml, live.Nvml = live.Nvml, FakeNvml
        FakeNvml.mode = "ok"
        s = self.fake_build()
        profiles.save_settings(s)
        # a game next to anti-cheat (refused with the README's warning) and title profiles (one refused)
        ac = self.root / "Shooter"
        (ac / "EasyAntiCheat").mkdir(parents=True)
        (ac / "bin").mkdir()
        (ac / "bin/Shooter.exe").write_bytes(b"")
        for p in (profiles.Profile(name="Wine game", kind="wine", exe=str(self.root / "g.exe")),
                  profiles.Profile(name="Linux game", kind="native", command="true", enabled=False),
                  profiles.Profile(name="Smoke", kind="test", hidden=True),
                  profiles.Profile(name="Shooter", kind="wine", exe=str(ac / "bin/Shooter.exe"), enabled=False)):
            self.assertEqual(profiles.save_profile(p), [])
        from o2gapp import titles
        from test_titles import doc, entry, refused
        tf = self.root / "t.title-profiles.json"
        tf.write_text(json.dumps(doc(entry(id="wine-game", name="Wine game", match={"exe": "g.exe"}),
                                     refused(id="linux-game", name="Linux game", match={"exe": "true"}, api="vulkan",
                                             reason="needs video decode on both GPUs"))))
        self.assertEqual(titles.import_file(tf), (2, []))
        d = paths.runs_dir() / "20260101-000000-x"
        d.mkdir(parents=True)
        launcher.write_record({"id": d.name, "dir": str(d), "profile_name": "X", "kind": "native",
                               "enabled": False, "state": "ended", "exit_code": 0, "started": 1.0, "ended": 2.0})
        self.open_window(*self.WIN)

    def open_window(self, w, h, text_scale=1.0):
        from PySide6.QtCore import QUrl
        from PySide6.QtQml import QQmlApplicationEngine
        from o2gapp import paths
        from o2gapp.backend import Backend
        self.b = Backend(reduced_motion=True)
        self.eng = QQmlApplicationEngine()
        ctx = self.eng.rootContext()
        ctx.setContextProperty("app", self.b)
        ctx.setContextProperty("startPage", "games")
        ctx.setContextProperty("startSelect", "")
        ctx.setContextProperty("monoFamily", "monospace")
        ctx.setContextProperty("windowState", {"w": w, "h": h, "maximized": False})
        ctx.setContextProperty("textScaleFactor", float(text_scale))
        self.warns = []
        self.eng.warnings.connect(lambda ws: self.warns.extend(w.toString() for w in ws))
        self.eng.load(QUrl.fromLocalFile(str(paths.app_root() / "qml" / "Main.qml")))
        import shiboken6
        from PySide6.QtQuick import QQuickWindow
        root = self.eng.rootObjects()[0]
        self.win = shiboken6.wrapInstance(shiboken6.getCppPointer(root)[0], QQuickWindow)
        self.win.requestActivate()
        self.pump(300)

    def close_window(self):
        from o2gapp import main
        # deleteLater() outside an event loop never runs: delete now, window, engine, backend
        main.close_window(self.qapp, {"engine": self.eng, "backend": self.b})
        self.eng = self.b = self.win = None

    def tearDown(self):
        if self.eng is not None:
            self.close_window()
        from o2gapp import live
        live.Nvml = self._nvml
        super().tearDown()

    def pump(self, ms):
        end = time.monotonic() + ms / 1000
        while time.monotonic() < end:
            self.qapp.processEvents()
            time.sleep(0.01)

    def js(self, obj, expr):
        from PySide6.QtQml import QQmlExpression
        e = QQmlExpression(self.eng.contextForObject(obj), obj, expr)
        v = e.evaluate()
        self.assertFalse(e.hasError(), e.error().toString())
        return v[0] if isinstance(v, tuple) else v

    def controls(self):
        out = []

        def walk(it):
            for c in it.childItems():
                if not c.isVisible():
                    continue
                if c.property("o2gControl") is True and c.isEnabled():
                    out.append(c)
                walk(c)
        walk(self.win.contentItem())
        return out

    def chain(self, start):
        seen, it = [], start
        for _ in range(3000):
            seen.append(it)
            it = it.nextItemInFocusChain(True)
            if it is None or it == start:
                break
        return seen



@needs_qt
class TestKeyboard(AppWindow):
    """Every visible control on every page is reachable with Tab, offscreen, with fake GPU data."""

    def check_page(self, i, name):
        self.js(self.win, f"go({i})")
        self.pump(500)
        ctrls = self.controls()
        self.assertGreaterEqual(len(ctrls), 6, name)        # the rail at least (Live has no buttons before a run)
        chain = self.chain(ctrls[0])
        missing = [c for c in ctrls if c not in chain]
        self.assertEqual(missing, [], f"{name}: not reachable with Tab: " +
                         ", ".join(f"{class_name(c)} {c.property('text') or ''}" for c in missing))
        return ctrls, chain

    def test_every_page_every_control(self):
        for i, name in enumerate(PAGE_KEYS):
            ctrls, chain = self.check_page(i, name)
            rail = [c for c in ctrls if c.property("modelData") and "label" in (c.property("modelData") or {})]
            self.assertEqual(len(rail), len(PAGE_KEYS), name)
            # Tab order: the rail first, then the page
            first = [c for c in chain if c in ctrls][:len(PAGE_KEYS)]
            self.assertEqual(first, rail, name)
        self.assertEqual(self.warns, [])

    def test_gpu1_in_vm_banners_and_refusal(self):
        vm = self.root / "GPU1_IN_VM"
        os.environ["O2G_GPU1_IN_VM_FILE"] = str(vm)
        banner = self.win.findChild(QObject_(), "gamesGpuBanner")
        self.js(self.win, "go(0)")
        self.pump(400)
        self.assertFalse(banner.isVisible())
        vm.write_text("x")
        self.b._update_gpu_state()
        self.pump(600)
        self.assertEqual(self.b.gpuState["state"], "vm")
        self.assertTrue(banner.isVisible())
        self.assertGreater(banner.height(), 20)
        self.assertIn("virtual machine", self.js(banner, "blockText.text"))
        self.assertEqual(self.js(banner, "blockTitle.text"), "Games are paused: second card in a virtual machine")
        pid = self.b.profiles[0]["id"]
        r = self.js(self.win, f"app.launch({json.dumps(pid)})")
        self.assertFalse(r["ok"])
        self.assertIn("GPU1_IN_VM", " ".join(r["errors"]))
        self.assertEqual(self.b.runs[0]["profile_name"], "X")              # only the old record: nothing started
        self.js(self.win, "go(1)")
        self.pump(500)
        live = self.win.findChild(QObject_(), "liveGpuBanner")
        self.assertTrue(live.isVisible())
        self.assertEqual(self.js(live, "bannerChip.text"), "GPU1 in a VM")
        self.js(self.win, f"go({PAGE_KEYS.index('guide')})")
        self.pump(800)
        self.assertTrue(self.win.findChild(QObject_(), "guideGpu1Vm").isVisible())
        vm.unlink()
        self.b._update_gpu_state()
        self.js(self.win, "go(0)")
        self.pump(600)
        self.assertNotEqual(self.b.gpuState["state"], "vm")
        self.assertFalse(banner.isVisible())
        self.assertEqual(self.warns, [])

    def test_anticheat_card_on_guide_and_health(self):
        """The anti-cheat warning heads both pages a newcomer reads first, with the README's words."""
        for key, name in (("guide", "guideAnticheat"), ("health", "healthAnticheat")):
            self.js(self.win, f"go({PAGE_KEYS.index(key)})")
            self.pump(800)
            card = self.win.findChild(QObject_(), name)
            self.assertIsNotNone(card, key)
            self.assertTrue(card.isVisible(), key)
            self.assertGreater(card.height(), 40, key)
            for part in ("Do not use Open2GPU with games that have anti-cheat", "your account may be banned",
                         "can miss one"):
                self.assertEqual(len(self.shown_texts(card, part)), 1, f"{key}: {part}")
        self.assertEqual(self.warns, [])

    def test_results_page_shows_a_series(self):
        from test_results import series, write_reports
        s = series(self.root / "series", costs=("12ms",))
        (s / "SIMULATED").write_text("example rehearsal\n")
        out = self.root / "analysis"
        write_reports(out)
        page = self.win.findChild(QObject_(), "resultsPage")
        self.js(self.win, f"go({PAGE_KEYS.index('results')})")
        self.pump(400)
        self.assertFalse(self.win.findChild(QObject_(), "resultsSimulated").isVisible())
        self.js(page, f"openSeries({json.dumps(s.as_uri())})")
        self.js(page, f"openReport({json.dumps(out.as_uri())})")
        self.pump(800)
        # Repeater delegates are checked from QML (a Python walk over them keeps stale wrappers; see class_name)
        for name in ("resultsSimulated", "resultsWhere", "resultsAgree"):
            self.assertTrue(self.win.findChild(QObject_(), name).isVisible(), name)
        self.assertEqual(self.js(page, "[0, 1].map(i => reportsView.itemAt(i).visible && reportsView.itemAt(i).height > 40)"
                                       ".join()"), "true,true")
        self.assertEqual(self.js(page, "reportsView.itemAt(0).children[0].objectName"), "resultsReport_check")
        self.assertEqual(self.js(page, "costsView.itemAt(0).children.filter(c => c.objectName.startsWith('resultsStage_')"
                                       " && c.visible && c.height > 40).map(c => c.objectName).join()"),
                         "resultsStage_12ms_g3,resultsStage_12ms_g5,resultsStage_12ms_c0")
        self.assertFalse(self.win.findChild(QObject_(), "resultsNoReport").isVisible())
        self.assertIn("agree", self.js(self.win.findChild(QObject_(), "resultsAgree"), "text"))
        # its buttons are in the Tab chain (walked in QML: Python wrappers of these delegates crash PySide's GC)
        chain = self.js(page, "(function () { const seen = []; const first = reportsView.parent; let it = first; "
                              "for (let i = 0; i < 2000 && it; i++) { seen.push(it.objectName); "
                              "it = it.nextItemInFocusChain(true); if (it === first) break } return seen.join(',') })()")
        for name in ("resultsOpen", "resultsOpenReport", "resultsRefresh"):
            self.assertIn(name, chain.split(","))
        self.assertEqual(self.warns, [])

    def test_dialogs_take_focus_and_keep_tab_inside_the_editor(self):
        ed = self.win.findChild(QObject_(), "editor")
        self.js(self.win, "go(0)")
        self.pump(400)
        self.js(ed, "dryOpen = true")
        self.pump(300)
        inside = [c for c in self.controls() if ed.isAncestorOf(c)]
        texts = sorted(str(c.property("text")) for c in inside)
        self.assertIn("Close", texts)
        self.assertIn("Copy all", texts)
        self.assertNotIn("Save", texts)              # the form behind the dialog is out of the Tab chain
        self.assertEqual(len(inside), 3, texts)      # Close, Copy all and the tab switch
        close = [c for c in inside if c.property("text") == "Close"][0]
        if self.win.isActive():                      # focus only exists in an active window
            self.assertTrue(close.hasActiveFocus())
        self.js(ed, "dryOpen = false")
        self.pump(300)
        self.assertIn("Dry run", [c.property("text") for c in self.controls() if ed.isAncestorOf(c)])

    def test_keys_change_values(self):
        from PySide6.QtCore import QEvent, Qt
        from PySide6.QtGui import QKeyEvent
        self.js(self.win, "go(0)")
        self.pump(400)
        segs = [c for c in self.controls() if class_name(c).startswith("Seg")]
        self.assertTrue(segs)
        seg = segs[0]                                # the launch kind: Windows | Linux | Smoke test
        before = seg.property("value")
        for t in (QEvent.Type.KeyPress, QEvent.Type.KeyRelease):
            self.qapp.sendEvent(seg, QKeyEvent(t, Qt.Key.Key_Right, Qt.KeyboardModifier.NoModifier))
        self.pump(50)
        self.assertNotEqual(seg.property("value"), before)
        ed = self.win.findChild(QObject_(), "editor")
        self.assertTrue(self.js(ed, "dirty"))

    def key(self, k, mod=None):
        from PySide6.QtCore import Qt
        from PySide6.QtTest import QTest
        QTest.keyClick(self.win, k, mod if mod is not None else Qt.KeyboardModifier.NoModifier)
        self.pump(250)

    def test_help_opens_with_f1_and_keeps_tab_inside(self):
        from PySide6.QtCore import Qt
        help_ = self.win.findChild(QObject_(), "help")
        self.js(self.win, "go(0)")
        self.pump(400)
        self.assertFalse(help_.property("open"))
        self.key(Qt.Key.Key_F1)
        self.assertTrue(help_.property("open"))
        ctrls = self.controls()
        self.assertEqual([c.property("text") for c in ctrls], ["Close", "Save diagnostics"])  # rail and page are out
        if self.win.isActive():
            self.assertTrue(ctrls[0].hasActiveFocus())
            self.key(Qt.Key.Key_Tab)
            self.assertTrue(ctrls[1].hasActiveFocus())
            self.key(Qt.Key.Key_Tab)
            self.assertTrue(ctrls[0].hasActiveFocus())                    # Tab stays inside the dialog
        # every row of the list is shown
        from o2gapp import shortcuts
        shown = self.js(help_, "groups.reduce((n, g) => n + g.rows.length, 0)")
        self.assertEqual(int(shown), len(shortcuts.SHORTCUTS))
        # the known limitations, with the anti-cheat warning (README "Known limits", in short)
        limits = self.win.findChild(QObject_(), "helpLimits")
        text = self.js(limits, "(function () { const r = []; for (let i = 0; i < children.length; i++)"
                               " if (children[i].text !== undefined) r.push(children[i].text); return r.join('\\n') })()")
        self.assertEqual(text.count("•  "), 5, text)
        for want in ("run only on a test scene and on its own test program", "two NVIDIA graphics cards", "does not add video memory",
                     "Anti-cheat: do not use Open2GPU", "does not hide from, spoof or bypass anti-cheat"):
            self.assertIn(want, text)
        if self.win.isActive():
            self.key(Qt.Key.Key_Escape)
        else:
            self.js(help_, "open = false")
        self.assertFalse(help_.property("open"))
        self.key(Qt.Key.Key_Slash, Qt.KeyboardModifier.ControlModifier)
        self.assertTrue(help_.property("open"))
        self.key(Qt.Key.Key_3, Qt.KeyboardModifier.ControlModifier)          # a page shortcut closes it
        self.assertFalse(help_.property("open"))
        self.assertEqual(self.win.property("page"), 2)
        self.assertEqual(self.warns, [])

    def test_save_diagnostics_from_help(self):
        import zipfile
        help_ = self.win.findChild(QObject_(), "help")
        self.js(help_, "open = true")
        self.pump(300)
        btn = self.win.findChild(QObject_(), "saveDiag")
        self.js(btn, "clicked()")
        self.pump(300)
        d = self.js(help_, "diag")
        self.assertTrue(d["ok"], d)
        self.assertTrue(d["name"].endswith(".zip"))
        with zipfile.ZipFile(d["path"]) as zf:
            text = "\n".join(zf.read(n).decode() for n in zf.namelist())
        self.assertNotIn(str(Path.home()) + "/", text)
        self.assertIn("Open folder", [c.property("text") for c in self.controls()])
        self.assertIn("Saved", self.js(self.win.findChild(QObject_(), "diagText"), "text"))
        self.assertEqual(self.warns, [])

    def test_save_shortcut_is_off_behind_help(self):
        from PySide6.QtCore import Qt
        ed = self.win.findChild(QObject_(), "editor")
        self.js(self.win, "go(0)")
        self.pump(400)
        self.js(ed, 'set("name", "Renamed")')
        self.pump(100)
        self.assertTrue(self.js(ed, "dirty"))
        self.key(Qt.Key.Key_F1)
        self.key(Qt.Key.Key_S, Qt.KeyboardModifier.ControlModifier)
        self.assertTrue(self.js(ed, "dirty"))                                 # not saved behind the dialog
        self.key(Qt.Key.Key_F1)
        self.key(Qt.Key.Key_S, Qt.KeyboardModifier.ControlModifier)
        self.assertFalse(self.js(ed, "dirty"))

    def test_escape_closes_help_over_an_editor_dialog(self):
        from PySide6.QtCore import Qt
        if not self.win.isActive():
            self.skipTest("keyboard focus needs an active window")
        ed = self.win.findChild(QObject_(), "editor")
        help_ = self.win.findChild(QObject_(), "help")
        self.js(self.win, "go(0)")
        self.pump(400)
        self.js(ed, "dryOpen = true")
        self.pump(200)
        self.key(Qt.Key.Key_F1)
        self.key(Qt.Key.Key_Escape)
        self.assertFalse(help_.property("open"))
        self.assertTrue(self.js(ed, "dryOpen"))                               # one Escape, one layer
        self.key(Qt.Key.Key_Escape)
        self.assertFalse(self.js(ed, "dryOpen"))

    def test_import_dialog(self):
        import json
        from PySide6.QtCore import Qt
        page = self.win.findChild(QObject_(), "games")
        dlg = self.win.findChild(QObject_(), "importDialog")
        self.js(self.win, "go(0)")
        self.pump(400)
        bad = self.root / "bad.json"
        bad.write_text(json.dumps({"format": "open2gpu-profile", "version": 1,
                                   "profile": {"name": "X", "kind": "native", "command": "true", "pacer": "fast", "env": {}}}))
        self.js(dlg, f'show("{bad}")')
        self.pump(300)
        self.assertTrue(dlg.property("open"))
        texts = [c.property("text") for c in self.controls() if page.isAncestorOf(c)]
        self.assertEqual(texts, ["Close"])                     # list and editor are out of the Tab chain
        self.assertIn("pacer", " ".join(self.js(dlg, "pv.errors")).lower())
        if self.win.isActive():
            self.key(Qt.Key.Key_Escape)
        else:
            self.js(dlg, "open = false")
        self.assertFalse(dlg.property("open"))
        good = self.root / "good.json"
        good.write_text(json.dumps({"format": "open2gpu-profile", "version": 1,
                                    "profile": {"name": "Imported Game", "kind": "native", "command": "./game"}}))
        self.js(dlg, f'show("file://{good}")')
        self.pump(300)
        self.assertEqual(sorted(c.property("text") for c in self.controls() if page.isAncestorOf(c)), ["Cancel", "Import"])
        self.assertEqual(self.js(dlg, "pv.runs"), "./game")
        self.js(dlg, 'finish("new")')
        self.pump(400)
        self.assertFalse(dlg.property("open"))
        self.assertEqual(page.property("selected"), "imported-game")
        # the same file again: Keep both or Replace, never a silent overwrite
        self.js(dlg, f'show("{good}")')
        self.pump(300)
        self.assertEqual(sorted(c.property("text") for c in self.controls() if page.isAncestorOf(c)),
                         ["Cancel", "Keep both", "Replace"])
        self.js(dlg, "open = false")
        self.pump(200)
        self.assertEqual(self.warns, [])

    def test_export_slot(self):
        import json
        out = self.root / "exp" / "wine-game"
        out.parent.mkdir()
        got = self.b.exportProfile("wine-game", out.as_uri())
        self.assertTrue(got.endswith("wine-game.open2gpu.json"), got)
        self.assertEqual(json.loads(Path(got).read_text(encoding="utf-8"))["profile"]["name"], "Wine game")
        self.assertEqual(self.b.exportProfile("nope", str(out)), "")
        self.assertTrue(self.b.exportSuggestion("wine-game").startswith("file:///"))


    # ---------- screen readers ----------
    ROLES_OK = None

    def accessible(self, item):
        from PySide6.QtGui import QAccessible
        i = QAccessible.queryAccessibleInterface(item)
        self.assertIsNotNone(i, class_name(item))
        return i

    def check_names(self, where):
        from PySide6.QtGui import QAccessible
        R = QAccessible.Role
        ok = {R.Button, R.CheckBox, R.ComboBox, R.SpinBox, R.EditableText, R.PageTab, R.ListItem}
        out = []
        for c in self.controls():
            i = self.accessible(c)
            name = i.text(QAccessible.Text.Name).strip()
            if not name or name.endswith(":") or i.role() not in ok:
                out.append(f"{class_name(c)} role={i.role()} name={name!r}")
        self.assertEqual(out, [], where)
        return len(self.controls())

    # ---------- keyboard only ----------
    def press(self, k, mod=None):
        """One key, then just enough event processing for focus to move (reduced motion: nothing animates)."""
        from PySide6.QtCore import Qt
        from PySide6.QtTest import QTest
        QTest.keyClick(self.win, k, mod if mod is not None else Qt.KeyboardModifier.NoModifier)
        for _ in range(3):
            self.qapp.processEvents()

    # How the focused item shows focus: its own ring, or (a text field) the field's border.
    SHOWS_FOCUS = """(function () {
        if (this.o2gOwnFocusBorder === true) return "border";
        for (let i = 0; i < children.length; i++) {
            const c = children[i];
            if (c.showRing !== undefined && c.target === this)
                return c.showRing ? (c.visible ? "ring" : "") : "border";
        }
        return "";
    }).call(this)"""

    def tab_walk(self, back=False):
        """Press Tab (Shift+Tab with back) until focus comes round to the first item again. Returns the items
        that had focus, in order, and checks each one on the way: it shows focus, it is in the window (the page
        scrolled to it), and a screen reader gets a name for it."""
        from PySide6.QtCore import Qt
        from PySide6.QtGui import QAccessible
        mod = Qt.KeyboardModifier.ShiftModifier if back else Qt.KeyboardModifier.NoModifier
        seen, bad = [], []
        for _ in range(400):
            self.press(Qt.Key.Key_Tab, mod)
            it = self.win.activeFocusItem()
            if it is None or (seen and it == seen[0]):
                break
            seen.append(it)
            what = f"{class_name(it)} {it.property('text') or ''}".strip()
            if not self.js(it, self.SHOWS_FOCUS):
                bad.append(f"{what}: no focus ring")
            pos = it.mapToScene(it.boundingRect().center())
            if not (0 <= pos.x() <= self.win.width() and 0 <= pos.y() <= self.win.height()):
                bad.append(f"{what}: focused outside the window ({pos.x():.0f},{pos.y():.0f})")
            name = self.accessible(it).text(QAccessible.Text.Name).strip()
            if not name or name.endswith(":"):
                bad.append(f"{what}: no accessible name")
        self.assertEqual(bad, [])
        return seen

    def walk_view(self, where):
        """Tab round the view that is shown, then Shift+Tab: every control on it is reached both ways."""
        fwd = self.tab_walk()
        ctrls = self.controls()
        self.assertEqual([class_name(c) + " " + str(c.property("text") or "") for c in ctrls if c not in fwd], [],
                         f"{where}: not reached with Tab")
        self.assertEqual([class_name(c) for c in fwd if c not in ctrls], [], f"{where}: Tab stops on a non-control")
        back = self.tab_walk(back=True)
        self.assertEqual(back, list(reversed(fwd)), f"{where}: Shift+Tab is not Tab backwards")
        return len(fwd)

    def shown_texts(self, root, part):
        """Texts under `root` that are visible and contain `part`."""
        out = []

        def walk(it):
            for c in it.childItems():
                if not c.isVisible():
                    continue
                t = c.property("text")
                if isinstance(t, str) and part in t:
                    out.append(t)
                walk(c)
        walk(root)
        return out

    # where an item is on its page, scrolling left out: scene position plus the scroll of every Flickable above it,
    # and which scroll area holds it (its nearest Flickable, or "fixed" for the rail, a header or a footer)
    POS = """(function () { const p = this.mapToItem(null, 0, 0); let x = p.x, y = p.y, area = "fixed";
        for (let a = this.parent; a; a = a.parent)
            if (a.flickableDirection !== undefined) { x += a.contentX; y += a.contentY; if (area === "fixed") area = String(a) }
        return [x, y, this.width, this.height, area].join(",") }).call(this)"""

    def boxes(self, items):
        out = []
        for it in items:
            x, y, w, h, area = self.js(it, self.POS).split(",", 4)
            out.append((f"{class_name(it)} {it.property('text') or it.property('objectName') or ''}".strip(),
                        [float(x), float(y), float(w), float(h)], area))
        return out

    def reading_order_problems(self, items, view=""):
        """Steps of the Tab order that go against reading order: up within a column, or left within a row, both
        measured inside one scroll area. A fixed part (the rail, a header, the editor's footer) and the scrolling
        content beside it are not compared by position: the content's place depends on how far it reaches,
        which depends on the fonts (a footer pinned under a long form "shares a row" with the form's last row
        once the form is scrolled into place). Instead each scroll area is walked through in one go: Tab never
        leaves one and comes back to it later."""
        boxes = self.boxes(items)
        bad = []
        for (na, a, ra), (nb, b, rb) in zip(boxes, boxes[1:]):
            if ra != rb:
                continue
            same_col = min(a[0] + a[2], b[0] + b[2]) - max(a[0], b[0]) > 2
            same_row = min(a[1] + a[3], b[1] + b[3]) - max(a[1], b[1]) > 2
            if same_col and not same_row and b[1] < a[1]:
                bad.append(f"{view}: {na} -> {nb}: goes up ({a[1]:.0f} -> {b[1]:.0f})")
            if same_row and not same_col and b[0] < a[0]:
                bad.append(f"{view}: {na} -> {nb}: goes left ({a[0]:.0f} -> {b[0]:.0f})")
        runs = [r for k, (_, _, r) in enumerate(boxes) if r != "fixed" and (k == 0 or boxes[k - 1][2] != r)]
        if len(runs) > 1 and runs[0] == runs[-1] == boxes[-1][2] == boxes[0][2]:
            runs = runs[1:]                     # a cycle read from inside an area: its two ends are one visit
        for r in sorted({r for r in runs if runs.count(r) > 1}):
            bad.append(f"{view}: Tab leaves a scroll area and comes back to it ({runs.count(r)} visits)")
        return bad

    def test_tab_order_follows_reading_order(self):
        """On every page and in Help, Tab goes the way the page reads: the rail top to bottom, then the page, top to
        bottom and, within a row, left to right (a second column after the first)."""
        from PySide6.QtCore import Qt
        ctrl = Qt.KeyboardModifier.ControlModifier
        views = [(name, lambda i=i: self.press(Qt.Key(int(Qt.Key.Key_1) + i), ctrl)) for i, name in enumerate(PAGE_KEYS)]
        views.append(("help", lambda: self.press(Qt.Key.Key_F1)))
        for name, show in views:
            show()
            self.pump(300)
            seq = self.tab_walk()
            # a cycle: read it from the rail's first item, or in a dialog from its top left item
            first = next((k for k, it in enumerate(seq) if (it.property("modelData") or {}).get("key") == PAGE_KEYS[0]), None)
            if first is None:
                pos = [b for _, b, _ in self.boxes(seq)]
                first = min(range(len(seq)), key=lambda k: (pos[k][1], pos[k][0]))
            seq = seq[first:] + seq[:first]
            self.assertGreater(len(seq), 1, name)
            self.assertEqual(self.reading_order_problems(seq, name), [])
            if len(seq) > 10:
                self.assertTrue(self.reading_order_problems(seq[::-1], name), name)   # the check does see a wrong order
        self.press(Qt.Key.Key_Escape)
        self.assertEqual(self.warns, [])

    def test_keyboard_only_walkthrough(self):
        """The whole app with the keyboard only: each of the 7 rail pages opened with its Ctrl+number shortcut,
        Tab round every control and back with Shift+Tab (each focused control shows focus, is scrolled into view
        and has a name for screen readers), a page opened from the rail with Tab and Enter, and Help (F1), the 8th
        view: Tab stays inside it and Escape closes it. The editor and the title import dialog keep Tab inside."""
        from PySide6.QtCore import Qt
        ctrl = Qt.KeyboardModifier.ControlModifier
        counts = {}
        for i, name in enumerate(PAGE_KEYS):
            self.press(Qt.Key(int(Qt.Key.Key_1) + i), ctrl)
            self.pump(300)
            self.assertEqual(self.js(self.win, "page"), i, name)
            counts[name] = self.walk_view(name)
        # the rail with Tab and Enter: from Games, Tab on to the Titles rail item
        self.press(Qt.Key.Key_1, ctrl)
        self.pump(300)
        for _ in range(counts["games"]):
            it = self.win.activeFocusItem()
            if it is not None and (it.property("modelData") or {}).get("key") == "titles":
                break
            self.press(Qt.Key.Key_Tab)
        self.assertEqual((self.win.activeFocusItem().property("modelData") or {}).get("key"), "titles")
        self.press(Qt.Key.Key_Return)
        self.pump(300)
        self.assertEqual(self.js(self.win, "page"), PAGE_KEYS.index("titles"))
        # Help: the 8th view
        help_ = self.win.findChild(QObject_(), "help")
        self.press(Qt.Key.Key_F1)
        self.pump(300)
        self.assertTrue(help_.property("open"))
        counts["help"] = self.walk_view("help")
        self.press(Qt.Key.Key_Escape)
        self.pump(300)
        self.assertFalse(help_.property("open"))
        self.assertIsNotNone(self.win.activeFocusItem())             # focus is back on the page, not lost
        # the title import dialog
        good = self.root / "more.title-profiles.json"
        good.write_text(json.dumps({"format": "open2gpu-title-profiles", "version": 1, "titles": []}))
        dlg = self.win.findChild(QObject_(), "titlesImportDialog")
        self.js(dlg, f"show({json.dumps(good.as_uri())})")
        self.pump(300)
        counts["titles import"] = self.walk_view("titles import")
        self.assertEqual(counts["titles import"], 2)                 # Cancel and Replace; the page behind is out
        self.press(Qt.Key.Key_Escape)
        self.pump(300)
        self.assertFalse(dlg.property("open"))
        # the profile import dialog (a broken file: only Close) and the editor's dry run
        self.press(Qt.Key.Key_1, ctrl)
        self.pump(300)
        broken = self.root / "broken.open2gpu.json"
        broken.write_text("{")
        imp = self.win.findChild(QObject_(), "importDialog")
        self.js(imp, f"show({json.dumps(broken.as_uri())})")
        self.pump(300)
        self.assertEqual(self.walk_view("profile import"), 1)
        self.press(Qt.Key.Key_Escape)
        self.pump(300)
        self.assertFalse(imp.property("open"))
        ed = self.win.findChild(QObject_(), "editor")
        self.js(ed, "dryOpen = true")
        self.pump(300)
        counts["dry run"] = self.walk_view("dry run")
        rail = [c for c in self.controls() if (c.property("modelData") or {}).get("key") in PAGE_KEYS]
        self.assertEqual(rail, [])                                    # the rail is out while it is open
        self.press(Qt.Key.Key_Escape)
        self.pump(300)
        self.assertFalse(self.js(ed, "dryOpen"))
        # every page has its rail (7) and something of its own, Live included
        for name in PAGE_KEYS:
            self.assertGreater(counts[name], len(PAGE_KEYS), name)
        self.assertEqual(self.warns, [])

    # ---------- title profiles and refusals in the window ----------
    def test_titles_page_and_refusals(self):
        from PySide6.QtGui import QAccessible
        from test_titles import doc, untested
        self.js(self.win, f"go({PAGE_KEYS.index('titles')})")
        self.pump(400)
        rows = [c for c in self.controls() if self.accessible(c).role() == QAccessible.Role.ListItem]
        names = [self.accessible(r).text(QAccessible.Text.Name) for r in rows]
        self.assertEqual(names, ["Wine game: Two GPUs allowed", "Linux game: Two GPUs refused"])
        desc = self.accessible(rows[1]).text(QAccessible.Text.Description)
        self.assertIn("needs video decode on both GPUs", desc)
        self.assertNotIn("copy budget", desc)
        allowed = self.accessible(rows[0]).text(QAccessible.Text.Description)
        self.assertIn("copy budget 16 MiB per frame", allowed)
        self.assertIn("rules: texture copy", allowed)
        self.assertIn("checked over 1200 frames, 3.6875 MiB copied per frame", allowed)
        self.assertEqual(len(self.shown_texts(self.win.contentItem(), "Starts on one GPU: needs video decode on both GPUs")), 1)
        summary = self.win.findChild(QObject_(), "titlesSummary").property("text")
        self.assertEqual(summary, "2 titles · 1 allowed · 1 refused · 0 untested")
        # a bad file: the dialog lists why, and the list stays
        bad = self.root / "bad.title-profiles.json"
        bad.write_text('{"format": "open2gpu-title-profiles", "version": 1, "titles": [{"id": "X"}]}')
        dlg = self.win.findChild(QObject_(), "titlesImportDialog")
        self.js(dlg, f"show({json.dumps(bad.as_uri())})")
        self.pump(300)
        self.assertFalse(self.js(dlg, "pv.ok"))
        self.assertEqual(self.js(dlg, "pv.errors"), ["$.titles[0].name: missing."])
        self.assertFalse(self.win.findChild(QObject_(), "titlesImportOk").property("visible"))
        self.js(dlg, "open = false")
        # a good one replaces it only on Replace
        good = self.root / "good.title-profiles.json"
        good.write_text(json.dumps(doc(untested(id="x"))))
        self.js(dlg, f"show({json.dumps(good.as_uri())})")
        self.pump(300)
        self.assertEqual(self.js(dlg, "pv.current"), 2)
        self.assertEqual(self.win.findChild(QObject_(), "titlesImportOk").property("text"), "Replace")
        self.assertEqual(len(self.b.titles["titles"]), 2)            # nothing changed before Replace
        self.js(dlg, "finish()")
        self.pump(300)
        self.assertFalse(dlg.property("open"))
        self.assertEqual([e["id"] for e in self.b.titles["titles"]], ["x"])
        self.assertEqual(self.win.findChild(QObject_(), "titlesSummary").property("text"),
                         "1 title · 0 allowed · 0 refused · 1 untested")
        out = self.b.exportTitles((self.root / "out").as_uri())
        self.assertTrue(out.endswith("out.title-profiles.json"))

    def test_games_show_why_a_game_is_refused(self):
        from PySide6.QtGui import QAccessible
        self.js(self.win, "go(0)")
        self.pump(400)
        rows = {self.accessible(c).text(QAccessible.Text.Name): self.accessible(c).text(QAccessible.Text.Description)
                for c in self.controls() if self.accessible(c).role() == QAccessible.Role.ListItem}
        self.assertIn("Refused: anti-cheat", rows["Shooter"])
        self.assertIn("One GPU only: needs video decode on both GPUs", rows["Linux game"])
        self.assertNotIn("Refused", rows["Linux game"])                 # a title decision, not a launch refusal
        self.assertNotIn("Refused", rows["Wine game"])
        self.assertNotIn("One GPU only", rows["Wine game"])
        ed = self.win.findChild(QObject_(), "editor")
        card = self.win.findChild(QObject_(), "refusalCard")
        sh = next(p for p in self.b.profiles if p["name"] == "Shooter")
        self.js(ed, f"loadId({json.dumps(sh['id'])})")
        self.pump(300)
        self.assertTrue(card.property("visible"))
        warn = self.shown_texts(card, "your account may be banned")
        self.assertEqual(len(warn), 1)
        self.assertIn("does not hide from, spoof or bypass anti-cheat", warn[0])
        self.assertEqual(len(self.shown_texts(card, "Anti-cheat found next to the game (easyanticheat)")), 1)
        r = self.js(ed, "app.launch(d.id)")                          # refused: nothing starts
        self.assertFalse(r["ok"])
        self.assertTrue(any("Anti-cheat found" in e for e in r["errors"]))
        wg = next(p for p in self.b.profiles if p["name"] == "Wine game")
        self.js(ed, f"loadId({json.dumps(wg['id'])})")
        self.pump(300)
        self.assertFalse(card.property("visible"))
        self.assertEqual(self.shown_texts(ed, "Title profile "), ["Title profile Wine game: Two GPUs allowed"])
        lg = next(p for p in self.b.profiles if p["name"] == "Linux game")
        self.js(ed, f"loadId({json.dumps(lg['id'])})")
        self.pump(300)
        self.assertFalse(card.property("visible"))                    # still starts: no refusal card
        self.assertEqual(self.shown_texts(ed, "Title profile "),
                         ["Title profile Linux game: Two GPUs refused. needs video decode on both GPUs"])
        self.assertEqual(len(self.shown_texts(ed, "It starts on one GPU, even with Open2GPU on. There is no override.")), 1)
        self.assertEqual(self.warns, [])

    def test_every_control_has_a_screen_reader_name_and_role(self):
        from PySide6.QtGui import QAccessible
        R = QAccessible.Role
        n = 0
        for i, name in enumerate(PAGE_KEYS):
            self.js(self.win, f"go({i})")
            self.pump(400)
            n += self.check_names(name)
        self.js(self.win, "go(0)")
        self.pump(400)
        roles = {}
        for c in self.controls():
            a = self.accessible(c)
            roles.setdefault(a.role(), []).append(a)
        for r in (R.PageTab, R.ListItem, R.CheckBox, R.ComboBox, R.SpinBox, R.EditableText, R.Button):
            self.assertIn(r, roles, r)
        tabs = roles[R.PageTab]
        self.assertEqual([t.text(QAccessible.Text.Name) for t in tabs],
                         ["Games", "Live", "Runs", "Titles", "Settings", "Health check", "Setup guide", "Results"])
        self.assertTrue(tabs[0].state().selected)
        self.assertFalse(tabs[1].state().selected)
        seg = next(a for a in roles[R.ComboBox] if a.text(QAccessible.Text.Name).startswith("Launch kind: "))
        self.assertIn("Windows", seg.text(QAccessible.Text.Description))
        sw = [a for a in roles[R.CheckBox] if a.text(QAccessible.Text.Name).startswith("Open2GPU for ")]
        self.assertTrue(sw)
        self.assertTrue(any(a.state().checkable for a in sw))
        # actions a screen reader can call
        tabs[2].actionInterface().doAction("Press")
        self.pump(400)
        self.assertEqual(self.js(self.win, "page"), 2)
        # Help, and the error panel
        help_ = self.win.findChild(QObject_(), "help")
        self.js(help_, "open = true")
        self.pump(300)
        n += self.check_names("help")
        self.assertEqual(self.accessible(help_).role(), R.Dialog)
        self.js(help_, "open = false")
        ep = self.win.findChild(QObject_(), "errorPanel")
        self.js(ep, "raise('ValueError: x', 'Traceback')")
        self.pump(300)
        n += self.check_names("error panel")
        self.assertEqual(self.accessible(ep).role(), R.AlertMessage)
        self.js(ep, "close()")
        self.assertGreater(n, 60)
        self.assertEqual(self.warns, [])

    def test_error_panel(self):
        from PySide6.QtCore import Qt
        ep = self.win.findChild(QObject_(), "errorPanel")
        self.js(self.win, "go(0)")
        self.pump(300)
        self.assertFalse(ep.property("open"))
        self.b.errorRaised.emit("KeyError: 'name'", "Traceback (most recent call last):\n  x\nKeyError: 'name'")
        self.b.errorRaised.emit("second", "d")
        self.pump(300)
        self.assertTrue(ep.property("open"))
        self.assertEqual(self.js(ep, "title"), "KeyError: 'name'")       # the first error stays on screen
        self.assertEqual(self.js(ep, "count"), 2)
        texts = [c.property("text") for c in self.controls()]
        self.assertEqual(sorted(texts), sorted(["Show details", "Save diagnostics", "Copy details", "Quit", "Keep using"]))
        self.js(self.win, "go(3)")                                     # pages wait behind the panel
        self.pump(200)
        self.assertEqual(self.js(self.win, "page"), 0)
        d = self.js(ep, "diag = app.saveDiagnostics()")
        self.assertTrue(d["ok"], d)
        import zipfile
        with zipfile.ZipFile(d["path"]) as zf:
            self.assertIn("errors.txt", [n.split("/", 1)[1] for n in zf.namelist()])
        if self.win.isActive():
            self.key(Qt.Key.Key_Escape)
        else:
            self.js(ep, "close()")
        self.pump(300)
        self.assertFalse(ep.property("open"))
        self.assertEqual(self.js(ep, "count"), 0)
        self.js(self.win, "go(3)")
        self.pump(200)
        self.assertEqual(self.js(self.win, "page"), 3)
        self.assertEqual(self.warns, [])

# Every shown text on the window: where it is painted (scene pixels), the box it must stay in (its card, else its
# clipping parent, else the window), and whether wrapping broke one of its words. JSON text.
TEXT_LAYOUT = r"""(function () {
    const root = ROOT, out = [], W = win.width, H = win.height;
    const tm = Qt.createQmlObject('import QtQuick; TextMetrics {}', root);
    function rect(it) { const p = it.mapToItem(null, 0, 0); return [p.x, p.y, it.width, it.height] }
    function op(it) { let o = 1; for (let a = it; a; a = a.parent) o *= a.opacity; return o }
    function box(it) {
        for (let a = it.parent; a; a = a.parent)
            if (String(a).startsWith("Card_QMLTYPE") || a.o2gBox === true || a.clip) return rect(a);
        return [0, 0, W, H];
    }
    function clipOf(it) {           // what of the window the text can show in: its clipping parents, the window
        let r = [0, 0, W, H];
        for (let a = it.parent; a; a = a.parent)
            if (a.clip) {
                const q = rect(a), x0 = Math.max(r[0], q[0]), y0 = Math.max(r[1], q[1]);
                r = [x0, y0, Math.max(0, Math.min(r[0] + r[2], q[0] + q[2]) - x0), Math.max(0, Math.min(r[1] + r[3], q[1] + q[3]) - y0)];
            }
        return r;
    }
    function brokenWord(c) {
        if (c.wrapMode !== Text.Wrap && c.wrapMode !== Text.WrapAnywhere || c.lineCount < 2) return "";
        tm.font = c.font;
        for (const w of c.text.replace(/<[^>]*>/g, " ").split(/\s+/)) {
            if (w.length < 2 || /[\/._:=<>]/.test(w)) continue;      // paths, names and numbers may break
            tm.text = w;
            if (tm.advanceWidth > c.width + 1) return w;
        }
        return "";
    }
    function walk(it, id) {
        const kids = it.children;
        for (let i = 0; i < kids.length; i++) {
            const c = kids[i];
            if (!c.visible || op(c) < 0.05) continue;
            if (c.cursorPosition !== undefined) continue;          // a text field scrolls its own text
            if (typeof c.text === "string" && c.text.trim() !== "" && c.lineCount !== undefined && c.contentWidth !== undefined) {
                const r = rect(c), cw = c.contentWidth, ch = c.contentHeight, ha = c.effectiveHorizontalAlignment;
                const dx = ha === Text.AlignRight ? r[2] - cw : ha === Text.AlignHCenter ? (r[2] - cw) / 2 : 0;
                const va = c.verticalAlignment;
                const dy = va === Text.AlignBottom ? r[3] - ch : va === Text.AlignVCenter ? (r[3] - ch) / 2 : 0;
                out.push({ id: id + "." + i, text: c.text.slice(0, 50), paint: [r[0] + dx, r[1] + dy, cw, ch],
                           box: box(c), clip: clipOf(c), broken: brokenWord(c) });
            }
            walk(c, id + "." + i);
        }
    }
    walk(root, "w");
    tm.destroy();
    return JSON.stringify(out);
})()"""


def text_layout_problems(items, tol=1.5):
    """Texts painted outside their box, texts painted over each other, words broken by wrapping."""
    bad = []
    for t in items:
        x, y, w, h = t["paint"]
        bx, by, bw, bh = t["box"]
        if x < bx - tol or x + w > bx + bw + tol:
            bad.append(f"{t['text']!r}: painted outside its box ({x:.0f}..{x + w:.0f} not in {bx:.0f}..{bx + bw:.0f})")
        if t["broken"]:
            bad.append(f"{t['text']!r}: the word {t['broken']!r} is broken across lines")
    def shown(t):                   # the painted part that is not clipped away (scrolled out of view)
        x, y, w, h = t["paint"]
        cx, cy, cw, ch = t.get("clip", [x, y, w, h])
        x0, y0 = max(x, cx), max(y, cy)
        return [x0, y0, min(x + w, cx + cw) - x0, min(y + h, cy + ch) - y0]

    for i, a in enumerate(items):
        for b in items[i + 1:]:
            if b["id"].startswith(a["id"] + ".") or a["id"].startswith(b["id"] + "."):
                continue
            (ax, ay, aw, ah), (bx, by, bw, bh) = shown(a), shown(b)
            if min(aw, ah, bw, bh) <= 0:
                continue
            if min(ax + aw, bx + bw) - max(ax, bx) > tol and min(ay + ah, by + bh) - max(ay, by) > tol:
                bad.append(f"{a['text']!r} and {b['text']!r} are painted over each other")
    return bad


@needs_qt
class TestTextScale(AppWindow):
    """Larger text (OPEN2GPU_TEXT_SCALE 1.5 and 2, and 1 as the base) on every page and in Help, in the smallest
    window and a common one: no text painted outside its card or the window, no two texts over each other, no word
    broken by wrapping, no QML warning. Offscreen, software Qt, fake GPUs; the same views are screenshotted by
    test/snap.py with OPEN2GPU_TEXT_SCALE for a look by eye."""
    WIN = (1040, 620)
    maxDiff = None

    def views(self):
        """(name, the item whose texts are shown): every page, then Help over the page (only Help's own texts:
        the page behind it is dimmed and out of reach)."""
        for i, name in enumerate(PAGE_KEYS):
            self.js(self.win, f"go({i})")
            self.pump(400)
            yield name, "contentItem"
        self.js(self.win, "help.open = true")
        self.pump(300)
        yield "help", "help"
        self.js(self.win, "help.open = false")

    def layout_problems(self):
        import json as _json
        bad = []
        for view, root in self.views():
            items = _json.loads(self.js(self.win, TEXT_LAYOUT.replace("ROOT", root)))
            self.assertGreater(len(items), 5, view)
            bad += [f"{view}: {x}" for x in text_layout_problems(items)]
        return bad

    def test_every_view_at_every_text_scale(self):
        for size in ((1040, 620), (1280, 800)):
            for scale in (1.0, 1.5, 2.0):
                with self.subTest(size=size, scale=scale):
                    self.close_window()
                    self.open_window(*size, text_scale=scale)
                    self.assertEqual(self.js(self.win, "Theme.fs13"), round(13 * scale))
                    self.assertEqual(self.layout_problems(), [], f"{size}, text x{scale}")
                    self.assertEqual(self.warns, [])

    def test_first_start_at_every_text_scale(self):
        """The same with nothing set up yet: no games, no runs, no title profiles (the empty-state texts)."""
        import shutil as _shutil
        from o2gapp import paths, titles
        for d in (paths.profiles_dir(), paths.runs_dir()):
            _shutil.rmtree(d)
            d.mkdir()
        titles.file_path().unlink()
        for scale in (1.0, 1.5, 2.0):
            with self.subTest(scale=scale):
                self.close_window()
                self.open_window(*self.WIN, text_scale=scale)
                self.assertEqual(self.b.profiles, [])
                self.assertEqual(self.layout_problems(), [], f"text x{scale}")
                self.assertEqual(self.warns, [])

    def test_the_check_sees_a_bad_layout(self):
        """Text forced over its card and over another text is reported (the check is not blind)."""
        items = [{"id": "w.0", "text": "a", "paint": [10, 10, 100, 20], "box": [0, 0, 80, 100], "broken": ""},
                 {"id": "w.1", "text": "b", "paint": [50, 15, 20, 20], "box": [0, 0, 200, 100], "broken": "word"}]
        got = text_layout_problems(items)
        self.assertEqual(len(got), 3, got)


def class_name(obj):
    """obj.metaObject().className() without keeping a Python wrapper of the meta-object. A QML item's
    meta-object lives on the heap and dies with the item, but PySide keeps its wrapper in the address map:
    a later item allocated at that address then comes back from childItems() as a stale QMetaObject (the
    rare "'QMetaObject' object has no attribute 'isVisible'" error in TestKeyboard)."""
    import shiboken6
    mo = obj.metaObject()
    try:
        return mo.className()
    finally:
        shiboken6.invalidate(mo)


def QObject_():
    from PySide6.QtCore import QObject
    return QObject


@needs_qt
class TestOverlayRender(Base):
    """The overlay panel drawn offscreen (software Qt) from fake frames: CPU only, no game, no hook."""

    def render(self, snap):
        qapp = qt_app()
        import shiboken6
        from PySide6.QtCore import QUrl
        from PySide6.QtQml import QQmlApplicationEngine
        from PySide6.QtQuick import QQuickWindow
        from o2gapp import paths
        host = self.root / "host.qml"
        host.write_text('import QtQuick\nimport QtQuick.Window\nimport "%s"\n'
                        'Window { width: 400; height: 250; visible: true; color: Theme.bg\n'
                        '  OverlayPanel { objectName: "panel"; x: 10; y: 10; width: 380; snap: overlaySnap } }\n'
                        % (paths.app_root() / "qml").as_uri())
        eng = QQmlApplicationEngine()
        warns = []
        eng.warnings.connect(lambda ws: warns.extend(w.toString() for w in ws))
        eng.rootContext().setContextProperty("overlaySnap", snap)
        eng.rootContext().setContextProperty("monoFamily", "monospace")
        eng.load(QUrl.fromLocalFile(str(host)))
        self.assertTrue(eng.rootObjects(), warns)
        win = shiboken6.wrapInstance(shiboken6.getCppPointer(eng.rootObjects()[0])[0], QQuickWindow)
        end = time.monotonic() + 0.4
        while time.monotonic() < end:
            qapp.processEvents()
            time.sleep(0.01)
        img = win.grabWindow()
        out = os.environ.get("OVERLAY_SNAP_OUT")
        if out:
            img.save(out)
        bars = win.findChild(QObject_(), "overlayBars")
        tl = bars.mapToScene(bars.boundingRect().topLeft())
        box = (int(tl.x()), int(tl.y()), int(bars.width()), int(bars.height()))
        from o2gapp import main
        main.close_window(qapp, {"engine": eng})
        self.assertEqual(warns, [])
        return img, box

    def colour_counts(self, img, box):
        from PySide6.QtGui import QColor
        want = {0: QColor("#5b8def").rgb(), 1: QColor("#4fb3a9").rgb()}   # Theme.gpu0, Theme.gpu1
        n = {0: 0, 1: 0}
        x0, y0, w, h = box
        for y in range(y0, y0 + h):
            for x in range(x0, x0 + w):
                p = img.pixel(x, y)
                for g, c in want.items():
                    if p == c:
                        n[g] += 1
        return n

    def test_afr_bars_follow_the_split(self):
        from o2gapp import overlay
        m = overlay.OverlayModel(split="2:3", pacer="tick")
        for f in overlay.fake_frames(600, fps=60, split=(2, 3), spike_every=60, spike_ms=8):
            m.add(f)
        img, box = self.render(m.snapshot())
        if os.environ.get("OVERLAY_SNAP_OUT"):
            img.save(os.environ["OVERLAY_SNAP_OUT"].replace(".png", "-afr.png"))
        n = self.colour_counts(img, box)
        self.assertGreater(n[0], 100)
        self.assertAlmostEqual(n[1] / (n[0] + n[1]), 0.6, delta=0.08)

    def test_waiting_state_draws_no_bars(self):
        from o2gapp import overlay
        img, box = self.render(overlay.OverlayModel().snapshot())
        self.assertEqual(self.colour_counts(img, box), {0: 0, 1: 0})


@needs_qt
class TestGpuCardRender(Base):
    """The Live page's GPU cards drawn offscreen (software Qt): GPU0 read through NVML, GPU1 link only
    (no NVML call to it, docs/nvml-policy.md). GPUCARD_SNAP_OUT=<file.png> saves the picture."""
    G0 = {"index": 0, "name": "Example GPU", "pci": "0000:01:00.0", "nvml": True, "util_pct": 41,
          "mem_used_mib": 900, "vram_total_mib": 16303, "pcie_gen": 4, "pcie_width": 16, "max_gen": 5,
          "max_width": 16, "pcie_rx_kbs": 800, "pcie_tx_kbs": 1200, "temp_c": 45, "power_w": 60.0}
    G1 = {"index": 1, "name": "NVIDIA GPU (sysfs only)", "pci": "0000:07:00.0", "nvml": False, "util_pct": -1,
          "mem_used_mib": -1, "vram_total_mib": 0, "pcie_gen": 1, "pcie_width": 4, "max_gen": 4, "max_width": 4,
          "pcie_rx_kbs": -1, "pcie_tx_kbs": -1, "temp_c": -1, "power_w": -1}

    def render(self, g1=None):
        qapp = qt_app()
        import shiboken6
        from PySide6.QtCore import QUrl
        from PySide6.QtQml import QQmlApplicationEngine
        from PySide6.QtQuick import QQuickItem, QQuickWindow
        from o2gapp import paths
        host = self.root / "cards.qml"
        host.write_text('import QtQuick\nimport QtQuick.Window\nimport "%s"\n'
                        'Window { width: 820; height: 300; visible: true; color: Theme.bg\n'
                        '  Row { x: 16; y: 16; spacing: 16\n'
                        '    GpuCard { objectName: "card0"; width: 386; gpu: g0 }\n'
                        '    GpuCard { objectName: "card1"; width: 386; gpu: g1 } } }\n'
                        % (paths.app_root() / "qml").as_uri())
        eng = QQmlApplicationEngine()
        warns = []
        eng.warnings.connect(lambda ws: warns.extend(w.toString() for w in ws))
        eng.rootContext().setContextProperty("g0", self.G0)
        eng.rootContext().setContextProperty("g1", g1 or self.G1)
        eng.rootContext().setContextProperty("monoFamily", "monospace")
        eng.load(QUrl.fromLocalFile(str(host)))
        self.assertTrue(eng.rootObjects(), warns)
        win = shiboken6.wrapInstance(shiboken6.getCppPointer(eng.rootObjects()[0])[0], QQuickWindow)
        end = time.monotonic() + 0.6
        while time.monotonic() < end:
            qapp.processEvents()
            time.sleep(0.01)
        out = os.environ.get("GPUCARD_SNAP_OUT")
        if out:
            win.grabWindow().save(out)
        found = {}
        for n in (0, 1):
            card = win.findChild(QObject_(), f"card{n}")
            for name in ("loadValue", "loadLabel", "linkOnlyNote", "linkOnlyChip"):
                o = card.findChild(QObject_(), name)
                found[n, name] = (o.property("text"), o.property("visible"))
            texts, todo = [], [shiboken6.wrapInstance(shiboken6.getCppPointer(card)[0], QQuickItem)]
            while todo:                      # visual children too: the Repeater's rows are not QObject children
                it = todo.pop()
                if it.isVisible() and isinstance(it.property("text"), str):
                    texts.append(it.property("text"))
                todo.extend(it.childItems())
            found[n, "texts"] = texts
        from o2gapp import main
        main.close_window(qapp, {"engine": eng})
        self.assertEqual(warns, [])
        return found

    def test_gpu1_shows_link_only(self):
        f = self.render()
        self.assertEqual(f[0, "loadValue"][0], "41")
        self.assertEqual(f[0, "loadLabel"][0], "% load")
        self.assertFalse(f[0, "linkOnlyNote"][1])
        self.assertFalse(f[0, "linkOnlyChip"][1])
        self.assertIn("900 MB / 15.9 GB", f[0, "texts"])
        self.assertEqual(f[1, "loadValue"][0], "—")
        self.assertEqual(f[1, "loadLabel"][0], "load: not sampled by default")   # nvml false, polled (opt-in)
        self.assertTrue(f[1, "linkOnlyNote"][1])
        self.assertTrue(f[1, "linkOnlyChip"][1])
        self.assertIn("Gen1 x4 (max Gen4)", f[1, "texts"])
        self.assertNotIn("— / 0 MB", f[1, "texts"])     # no made-up VRAM size
        self.assertIn("—, —", f[1, "texts"])             # temperature and power not measured

    def test_gpu1_not_read_by_default(self):
        g1 = dict(self.G1, polled=False, name="", pcie_gen=-1, pcie_width=-1, max_gen=0, max_width=0)
        f = self.render(g1)
        self.assertEqual(f[1, "loadLabel"][0], "load: not read")
        self.assertEqual(f[1, "linkOnlyChip"][0], "Not read")
        self.assertIn("does not read this GPU at all", f[1, "linkOnlyNote"][0])
        self.assertNotIn("Gen1 x4", " ".join(f[1, "texts"]))


@needs_qt
class TestQuitPath(Base):
    """Quitting tears the window down in a fixed order (window, engine, backend), and the real app started and
    quit in its own process ends cleanly: exit code 0, no crash in Python's shutdown, nothing on stderr."""

    def setUp(self):
        super().setUp()
        self.qapp = qt_app()
        from o2gapp import live
        from fakegpu import FakeNvml
        self._nvml, live.Nvml = live.Nvml, FakeNvml
        FakeNvml.mode = "ok"
        os.environ["OPEN2GPU_REDUCED_MOTION"] = "1"
        self.addCleanup(os.environ.pop, "OPEN2GPU_REDUCED_MOTION", None)

    def tearDown(self):
        from o2gapp import live
        live.Nvml = self._nvml
        super().tearDown()

    def pump(self, ms):
        end = time.monotonic() + ms / 1000
        while time.monotonic() < end:
            self.qapp.processEvents()
            time.sleep(0.01)

    def test_close_window_order(self):
        import shiboken6
        from o2gapp import main
        w = main.build_window("games")
        self.assertEqual(w["kind"], "main")
        self.pump(200)
        win, eng, backend = w["win"], w["engine"], w["backend"]
        sampler = backend.sampler
        gone = []
        win.destroyed.connect(lambda *_: gone.append("window"))
        eng.destroyed.connect(lambda *_: gone.append("engine"))
        backend.destroyed.connect(lambda *_: gone.append("backend"))
        self.assertEqual(main.close_window(self.qapp, w), ["window", "engine", "backend"])
        self.assertEqual(gone, ["window", "engine", "backend"])
        self.assertFalse(any(shiboken6.isValid(o) for o in (win, eng, backend)))
        self.assertTrue(sampler._stop.is_set())                      # the GPU sampler thread was told to stop
        self.assertEqual(w, {})
        self.assertEqual(main.close_window(self.qapp, w), [])         # twice is harmless

    def test_close_fallback_window(self):
        from o2gapp import main
        bad = self.root / "Broken.qml"
        bad.write_text("import QtQuick\nWindow { this is not QML }\n")
        with quiet_qt() as qt:
            w = main.build_window("games", qml_file=bad)
        self.assertIn("failed to load component", "\n".join(qt))        # expected: the file is broken on purpose
        self.assertEqual(w["kind"], "error")
        self.assertEqual(main.close_window(self.qapp, w), ["window", "engine", "backend"])

    def test_real_app_start_and_quit(self):
        """main.main() in a child process, offscreen, fake GPU data, temporary folders; closed or quit."""
        app = Path(__file__).resolve().parent.parent
        for mode, ms in (("close", 300), ("quit", 0), ("close", 800), ("quit", 300)):
            t = self.root / f"q-{mode}-{ms}"
            (t / "home").mkdir(parents=True)
            (t / "run").mkdir(mode=0o700)
            env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin"), "LANG": "C.UTF-8",
                   "HOME": str(t / "home"), "XDG_CONFIG_HOME": str(t / "c"), "XDG_STATE_HOME": str(t / "s"),
                   "XDG_DATA_HOME": str(t / "d"), "XDG_RUNTIME_DIR": str(t / "run"), "TMPDIR": str(self.root),
                   "QT_QPA_PLATFORM": "offscreen", "QT_QUICK_BACKEND": "software", "PYTHONDONTWRITEBYTECODE": "1"}
            for k in ("PYTHONPATH", "VIRTUAL_ENV"):
                if os.environ.get(k):
                    env[k] = os.environ[k]
            r = subprocess.run([sys.executable, str(app / "test" / "quitrun.py"), mode, str(ms)], env=env,
                               capture_output=True, text=True, timeout=120)
            self.assertEqual((r.returncode, r.stdout + r.stderr), (0, ""), f"{mode} after {ms} ms")


@needs_qt
class TestCrashWindow(Base):
    """An uncaught error shows the error panel; a window that cannot load shows the fallback window."""

    def setUp(self):
        super().setUp()
        self.qapp = qt_app()
        from o2gapp import errors, live
        from fakegpu import FakeNvml
        self._nvml, live.Nvml = live.Nvml, FakeNvml
        FakeNvml.mode = "ok"
        self.errors = errors
        self.keep = []

    def tearDown(self):
        self.errors.uninstall()
        from o2gapp import main
        for w in self.keep:                       # window, then engine, then backend: no binding sees a dead app
            main.close_window(self.qapp, w)
        self.keep.clear()
        self.pump(50)
        from o2gapp import live
        live.Nvml = self._nvml
        super().tearDown()

    def pump(self, ms):
        end = time.monotonic() + ms / 1000
        while time.monotonic() < end:
            self.qapp.processEvents()
            time.sleep(0.01)

    def build(self, **kw):
        from o2gapp import main
        os.environ["OPEN2GPU_REDUCED_MOTION"] = "1"
        self.addCleanup(os.environ.pop, "OPEN2GPU_REDUCED_MOTION", None)
        w = main.build_window("games", **kw)
        self.keep.append(w)
        self.pump(200)
        return w

    def test_python_error_in_a_slot_shows_the_panel(self):
        from PySide6.QtCore import Slot
        from PySide6.QtQml import QQmlExpression
        from o2gapp.backend import Backend

        class Failing(Backend):
            @Slot(result=int)
            def boom(self):
                raise ValueError("test failure in a slot")

        self.errors.install()
        w = self.build(backend_factory=lambda: Failing(reduced_motion=True))
        self.assertEqual(w["kind"], "main")
        ep = w["win"].findChild(QObject_(), "errorPanel")
        self.assertFalse(ep.property("open"))
        with contextlib.redirect_stderr(io.StringIO()):
            QQmlExpression(w["engine"].contextForObject(w["win"]), w["win"], "app.boom()").evaluate()
            self.pump(300)
        self.assertTrue(ep.property("open"))
        title = w["win"].findChild(QObject_(), "errorTitle").property("text")
        self.assertEqual(title, "ValueError: test failure in a slot")
        self.assertIn("test failure in a slot", self.errors.tail())

    def test_main_window_that_does_not_load(self):
        bad = self.root / "Broken.qml"
        bad.write_text("import QtQuick\nWindow { this is not QML }\n")
        with quiet_qt() as qt:
            w = self.build(qml_file=bad)
        self.assertIn("failed to load component", "\n".join(qt))        # expected: the file is broken on purpose
        self.assertEqual(w["kind"], "error")
        self.assertEqual(w["title"], "The main window could not be loaded")
        self.assertIn("Broken.qml", w["details"])
        win = w["engine"].rootObjects()[0]
        self.assertEqual(win.objectName(), "errorWindow")
        self.assertIn("Broken.qml", self.errors.tail())
        self.check_fallback(win)

    def test_backend_that_fails_to_start(self):
        def fail():
            raise OSError(30, "Read-only file system")
        with contextlib.redirect_stderr(io.StringIO()):
            w = self.build(backend_factory=fail)
        self.assertEqual(w["kind"], "error")
        self.assertIn("OSError", w["title"])
        win = w["engine"].rootObjects()[0]
        self.assertIn("Read-only file system", win.findChild(QObject_(), "errorWindowTitle").property("text"))
        self.check_fallback(win)

    def check_fallback(self, win):
        from PySide6.QtGui import QAccessible
        from PySide6.QtQuick import QQuickItem
        save = win.findChild(QQuickItem, "errorWindowSave")
        a = QAccessible.queryAccessibleInterface(save)
        self.assertEqual((a.role(), a.text(QAccessible.Text.Name)), (QAccessible.Role.Button, "Save diagnostics"))
        a.actionInterface().doAction("Press")                     # as a screen reader would
        self.pump(200)
        note = win.findChild(QObject_(), "errorWindowNote")
        self.assertTrue(note.property("visible"))
        self.assertTrue(note.property("text").startswith("Saved."), note.property("text"))
        from o2gapp import paths
        self.assertEqual(len(list((paths.state_dir() / "diagnostics").glob("*.zip"))), 1)

    def test_broken_files_at_start_are_reported(self):
        from o2gapp import paths, profiles
        self.assertEqual(profiles.save_profile(profiles.Profile(id="ok", name="Ok", kind="native", command="true")), [])
        (paths.profiles_dir() / "bad.toml").write_bytes(b"\xff\xfe\x00")
        paths.settings_file().write_text("wine = = 3\n")
        w = self.build()
        b = w["backend"]
        probs = b.startupProblems()
        self.assertEqual(sorted(p["file"] for p in probs), ["Profile file bad.toml", "Settings file settings.toml"])
        rows = [r for r in b.healthCheck()["checks"] if r["id"] == "broken_file"]
        self.assertEqual(len(rows), 2)
        self.assertEqual({r["state"] for r in rows}, {"warn"})
        self.assertEqual([p["name"] for p in b.profiles], ["Ok"])
        self.pump(200)
        toast = w["win"].findChild(QObject_(), "toast")
        self.assertIn("2 files could not be read and were set aside", toast.property("message"))


class TestContrast(unittest.TestCase):
    """WCAG 2.2 contrast of the theme: text 4.5:1 (1.4.3), state colours and control outlines 3:1 (1.4.11),
    on every surface the app draws them on. The status words next to the dots are text, so 4.5:1."""
    SURFACES = ("bg", "rail", "surface", "raised", "hover")
    TEXT = ("text", "sub", "muted", "accent", "green", "amber", "red", "gpu0", "gpu1")

    @staticmethod
    def colours(path):
        import re
        return dict(re.findall(r'property color (\w+): "(#[0-9a-fA-F]{6})"', path.read_text(encoding="utf-8")))

    @staticmethod
    def ratio(a, b):
        def lum(h):
            r, g, b_ = (int(h[i:i + 2], 16) / 255 for i in (1, 3, 5))
            f = lambda c: c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4   # noqa: E731
            return 0.2126 * f(r) + 0.7152 * f(g) + 0.0722 * f(b_)
        hi, lo = sorted((lum(a), lum(b)), reverse=True)
        return (hi + 0.05) / (lo + 0.05)

    def test_theme(self):
        from o2gapp import paths
        c = self.colours(paths.app_root() / "qml" / "Theme.qml")
        bad = []
        for fg in self.TEXT:
            for bg in self.SURFACES:
                r = self.ratio(c[fg], c[bg])
                if r < 4.5:
                    bad.append(f"{fg} on {bg}: {r:.2f}")
        for bg in ("bg", "surface", "raised"):
            if self.ratio(c["lineInput"], c[bg]) < 3:
                bad.append(f"lineInput on {bg}")
        for fg, bg, need in (("accentText", "accent", 4.5), ("text", "accent", 0)):
            if self.ratio(c[fg], c[bg]) < need:
                bad.append(f"{fg} on {bg}")
        self.assertEqual(bad, [])
        # the three states stay apart from each other in lightness too, not only in hue
        self.assertGreater(len({c["green"], c["amber"], c["red"]}), 2)

    def test_fallback_window(self):
        from o2gapp import paths
        c = self.colours(paths.app_root() / "qml" / "ErrorWindow.qml")
        bg = "#0f1012"
        self.assertIn('color: "#0f1012"', (paths.app_root() / "qml" / "ErrorWindow.qml").read_text(encoding="utf-8"))
        for fg in ("fg", "sub", "red", "accent"):
            for surf in (bg, c["box"]):
                self.assertGreaterEqual(self.ratio(c[fg], surf), 4.5, f"{fg} on {surf}")


class TestMain(Base):
    def test_list_env_and_unknown(self):
        from o2gapp import main, profiles
        p = profiles.Profile(name="Cli", kind="native", command="true", enabled=True)
        self.assertEqual(profiles.save_profile(p), [])
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.assertEqual(main.main(["list"]), 0)
            self.assertEqual(main.main(["env", p.id]), 0)
        text = out.getvalue()
        self.assertIn("Cli", text)
        self.assertIn("O2G_AFR=afr", text)
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(main.main(["env", "nope"]), 2)
            self.assertEqual(main.main(["run", "nope"]), 2)

    def test_run_refused_under_stop_file(self):
        from o2gapp import main, profiles
        stop = self.root / "GPU_STOP"
        stop.write_text("x")
        os.environ["O2G_GPU_STOP_FILE"] = str(stop)
        g = self.root / "g.sh"
        g.write_text("#!/bin/sh\nexit 0\n")
        g.chmod(0o755)
        os.environ["O2G_GPU_GUARD"] = str(g)
        p = profiles.Profile(name="Cli", kind="native", command="true", enabled=False)
        profiles.save_profile(p)
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            self.assertEqual(main.main(["run", p.id]), 3)
        self.assertIn("GPU_STOP", err.getvalue())

    def test_window_geometry_file(self):
        from o2gapp import main
        self.assertEqual(main._load_geometry(), {"w": 1180, "h": 760, "maximized": False})
        f = main._geom_file()
        f.parent.mkdir(parents=True, exist_ok=True)
        f.write_text('{"w": 10, "h": 2000, "maximized": true}')
        self.assertEqual(main._load_geometry(), {"w": 1040, "h": 2000, "maximized": True})
        f.write_text("not json")
        self.assertEqual(main._load_geometry()["w"], 1180)


class TestPaths(Base):
    def test_windows_folders(self):
        """The Windows layout, simulated: %APPDATA% and %LOCALAPPDATA% (an XDG variable still wins)."""
        from unittest import mock
        from o2gapp import paths
        env = {"APPDATA": str(self.root / "Roaming"), "LOCALAPPDATA": str(self.root / "Local")}
        with mock.patch.object(paths, "is_windows", return_value=True), mock.patch.dict(os.environ, env):
            for k in ("XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_DATA_HOME", "XDG_RUNTIME_DIR"):
                os.environ.pop(k, None)
            self.assertEqual(paths.config_dir(), self.root / "Roaming/open2gpu")
            self.assertEqual(paths.settings_file(), self.root / "Roaming/open2gpu/settings.toml")
            self.assertEqual(paths.runs_dir(), self.root / "Local/open2gpu/state/runs")
            self.assertEqual(paths.prefixes_dir(), self.root / "Local/open2gpu/data/prefixes")
            self.assertEqual(paths.local_socket("open2gpu.sock"), "open2gpu.sock")
            os.environ.pop("APPDATA")
            self.assertEqual(paths.config_dir(), Path.home() / "AppData/Roaming/open2gpu")
            os.environ["XDG_CONFIG_HOME"] = str(self.root / "portable")
            self.assertEqual(paths.config_dir(), self.root / "portable/open2gpu")
        self.assertEqual(paths.local_socket("x.sock"), str(paths.runtime_dir() / "x.sock"))

    def test_xdg_folders(self):
        from o2gapp import paths
        self.assertEqual(paths.profiles_dir(), self.root / "c/open2gpu/profiles")
        self.assertEqual(paths.runs_dir(), self.root / "s/open2gpu/runs")
        self.assertEqual(paths.prefixes_dir(), self.root / "d/open2gpu/prefixes")
        self.assertTrue(paths.profiles_dir().is_dir())
        os.environ["XDG_CONFIG_HOME"] = "relative/dir"          # spec: relative values are ignored
        self.assertEqual(paths.config_dir(), Path.home() / ".config/open2gpu")

    def test_app_root_layout(self):
        from o2gapp import paths
        self.assertTrue((paths.app_root() / "qml" / "Main.qml").is_file())
        self.assertTrue((paths.repo_tools() / "bench" / "o2gbench").is_dir())


class TestBrandAndPackaging(unittest.TestCase):
    pk = HERE.parent / "packaging"

    def test_ids_match_desktop_entry(self):
        from o2gapp import brand
        desk = (self.pk / "open2gpu.desktop.in").read_text(encoding="utf-8")
        self.assertIn(f"Icon={brand.APP_ID}\n", desk)
        self.assertIn(f"StartupWMClass={brand.APP_ID}\n", desk)
        self.assertIn(f"Name={brand.NAME}\n", desk)
        self.assertTrue((self.pk / f"{brand.APP_ID}.svg").is_file())

    def test_pkgbuild_version_and_syntax(self):
        from o2gapp import brand
        text = (self.pk / "PKGBUILD").read_text(encoding="utf-8")
        self.assertIn(f"\npkgver={brand.VERSION} ", text)
        self.assertEqual(subprocess.run(["bash", "-n", str(self.pk / "PKGBUILD")]).returncode, 0)
        self.assertNotIn("source=(http", text)                 # draft builds from the checkout only

    def test_shortcut_list_matches_qml_and_docs(self):
        import re
        from o2gapp import shortcuts
        rows = {k for _, k, _ in shortcuts.SHORTCUTS}
        found = set()
        for f in (HERE.parent / "qml").glob("*.qml"):
            t = f.read_text(encoding="utf-8")
            found |= set(re.findall(r'\bsequence:\s*"([^"]+)"', t))
            for seqs in re.findall(r'\bsequences:\s*\[([^\]]*)\]', t):
                found |= set(re.findall(r'"([^"]+)"', seqs))
        self.assertTrue(found)
        self.assertEqual(sorted(found - set(shortcuts.SEQUENCES)), [], "QML shortcut missing from shortcuts.py")
        self.assertEqual(sorted(set(shortcuts.SEQUENCES) - found), [], "shortcuts.py lists a sequence no QML uses")
        self.assertTrue(set(shortcuts.SEQUENCES.values()) <= rows)
        doc = (HERE.parent.parent.parent / "docs" / "app-design.md").read_text(encoding="utf-8")
        self.assertIn(shortcuts.markdown(), doc)
        self.assertTrue(all("|" not in k + w for _, k, w in shortcuts.SHORTCUTS))

    def test_desktop_entry_validates(self):
        v = shutil.which("desktop-file-validate")
        if not v:
            self.skipTest("desktop-file-validate not installed")
        with tempfile.TemporaryDirectory() as t:
            f = Path(t) / "open2gpu.desktop"
            f.write_text((self.pk / "open2gpu.desktop.in").read_text(encoding="utf-8").replace("@EXEC@", "open2gpu"))
            r = subprocess.run([v, str(f)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


@needs_qt
class TestScaling(unittest.TestCase):
    """Every page at 1.5x and 2x in the smallest window (offscreen, software Qt, fake GPUs): the
    image has the scaled size and no QML warning is printed (clipping is checked by eye on the same shots)."""

    def test_pages_at_scale(self):
        from PySide6.QtGui import QImage
        for scale in ("1.5", "2"):
            with self.subTest(scale=scale), tempfile.TemporaryDirectory() as t:
                env = {k: v for k, v in os.environ.items() if not k.startswith(("XDG_", "O2G_", "OPEN2GPU_", "SNAP_"))}
                env.update(QT_QPA_PLATFORM="offscreen", QT_SCALE_FACTOR=scale, OPEN2GPU_REDUCED_MOTION="1",
                           HOME=f"{t}/home", XDG_CONFIG_HOME=f"{t}/c", XDG_STATE_HOME=f"{t}/s", XDG_DATA_HOME=f"{t}/d",
                           SNAP_STEPS="games,live,runs,settings,health,guide", PYTHONDONTWRITEBYTECODE="1")
                r = subprocess.run([sys.executable, str(HERE / "snap.py"), f"{t}/out", "1040x620"], env=env,
                                   capture_output=True, text=True, timeout=120)
                self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                out = r.stdout + r.stderr
                self.assertNotIn(".qml:", out)                 # QML warnings name the file and line
                shots = sorted(Path(t, "out").glob("*.png"))
                self.assertEqual(len(shots), 6, [p.name for p in shots])
                for p in shots:
                    img = QImage(str(p))
                    self.assertEqual((img.width(), img.height()),
                                     (round(1040 * float(scale)), round(620 * float(scale))), p.name)


class TestInstall(unittest.TestCase):
    """install.sh and the package layout in a temp prefix: nothing is written to the real home or system."""
    APP = HERE.parent
    REAL = [Path.home() / ".local/share/applications/open2gpu.desktop",
            Path.home() / ".local/share/icons/hicolor/scalable/apps/open2gpu.svg",
            Path.home() / ".local/bin/open2gpu"]

    @staticmethod
    def _state(paths):
        out = []
        for p in paths:
            try:
                st = os.lstat(p)
                out.append((str(p), st.st_mtime_ns, st.st_ino))
            except OSError:
                out.append((str(p), None, None))
        return out

    def setUp(self):
        self._td = tempfile.TemporaryDirectory()
        self.t = Path(self._td.name)
        self.home = self.t / "home"
        self.home.mkdir()
        self.real_before = self._state(self.REAL)
        self.app = self.copy_app(self.t / "src" / "app")

    def tearDown(self):
        self.assertEqual(self._state(self.REAL), self.real_before, "the real home was touched")
        self._td.cleanup()

    def copy_app(self, dest):
        ign = shutil.ignore_patterns("__pycache__", "test")
        shutil.copytree(self.APP, dest, ignore=ign)
        return dest

    def env(self, **kw):
        e = {k: v for k, v in os.environ.items() if not k.startswith(("XDG_", "O2G_", "OPEN2GPU_"))}
        # the Python running these tests first on PATH: install.sh and the launcher use `python3` from PATH,
        # and in CI that is a venv with PySide6, not the system Python
        e["PATH"] = os.pathsep.join([os.path.dirname(sys.executable), e.get("PATH", "/usr/bin:/bin")])
        e.update(HOME=str(self.home), XDG_DATA_HOME=str(self.home / ".local/share"),
                 XDG_CONFIG_HOME=str(self.home / ".config"), XDG_STATE_HOME=str(self.home / ".local/state"),
                 OPEN2GPU_BIN_DIR=str(self.home / ".local/bin"), PYTHONDONTWRITEBYTECODE="1")
        e.update(kw)
        return e

    def install(self, app=None, *args, **env):
        return subprocess.run(["bash", str((app or self.app) / "install.sh"), *args], env=self.env(**env),
                              capture_output=True, text=True, timeout=60)

    def ran(self, r, code=0):
        """install.sh's result, with its exit code and output in the failure message."""
        self.assertEqual(r.returncode, code, f"install.sh exited {r.returncode}, expected {code}\n"
                                             f"--- stdout\n{r.stdout}--- stderr\n{r.stderr}")
        return r

    def paths(self):
        d = self.home / ".local/share"
        return (d / "applications/open2gpu.desktop", d / "icons/hicolor/scalable/apps/open2gpu.svg",
                self.home / ".local/bin/open2gpu")

    def files_in_home(self):
        return sorted(str(p.relative_to(self.home)) for p in self.home.rglob("*") if p.is_file() or p.is_symlink())

    def test_install_writes_entry_icon_and_command(self):
        from o2gapp import brand
        r = self.install()
        self.ran(r)
        desk, icon, link = self.paths()
        self.assertEqual(self.files_in_home(), [".local/bin/open2gpu",
                                                ".local/share/applications/open2gpu.desktop",
                                                ".local/share/icons/hicolor/scalable/apps/open2gpu.svg"])
        text = desk.read_text(encoding="utf-8")
        self.assertIn(f"\nName={brand.NAME}\n", text)
        self.assertIn(f"\nIcon={brand.APP_ID}\n", text)
        self.assertIn(f'\nExec="{self.app}/open2gpu"\n', text)
        self.assertEqual(icon.read_bytes(), (self.APP / "packaging/open2gpu.svg").read_bytes())
        self.assertEqual(os.readlink(link), str(self.app / "open2gpu"))
        v = shutil.which("desktop-file-validate")
        if v:
            dv = subprocess.run([v, str(desk)], capture_output=True, text=True)
            self.assertEqual(dv.returncode, 0, dv.stdout + dv.stderr)
        # the command works through the link and reads the temp home only
        c = subprocess.run([str(link), "list"], env=self.env(), capture_output=True, text=True, timeout=60)
        self.assertEqual(c.returncode, 0, c.stdout + c.stderr)
        self.assertNotIn("__pycache__", " ".join(self.files_in_home()))
        # a second install over the first is fine
        self.ran(self.install())

    def test_uninstall_removes_exactly_those_files(self):
        self.ran(self.install())
        keep = self.home / ".config/open2gpu/profiles/mine.toml"
        keep.parent.mkdir(parents=True)
        keep.write_text('name = "Mine"\n')
        r = self.install(None, "--uninstall")
        self.ran(r)
        self.assertEqual(self.files_in_home(), [".config/open2gpu/profiles/mine.toml"])

    def test_uninstall_keeps_a_command_of_another_copy(self):
        other = self.copy_app(self.t / "other" / "app")
        self.ran(self.install(other))
        self.ran(self.install(None, "--uninstall"))
        self.assertTrue(self.paths()[2].is_symlink())          # it points at the other copy: kept

    def test_never_replaces_a_file_at_the_command_path(self):
        b = self.home / ".local/bin"
        b.mkdir(parents=True)
        (b / "open2gpu").write_text("#!/bin/sh\necho mine\n")
        r = self.install()
        self.ran(r, 1)
        self.assertIn("not a link", r.stderr)
        self.assertEqual((b / "open2gpu").read_text(encoding="utf-8"), "#!/bin/sh\necho mine\n")
        self.assertFalse(self.paths()[0].exists())

    def test_folder_with_spaces_and_symbols(self):
        app = self.copy_app(self.t / "My Games & 100% tools" / "app")
        r = self.install(app)
        self.ran(r)
        text = self.paths()[0].read_text(encoding="utf-8")
        self.assertIn(f'\nExec="{self.t}/My Games & 100%% tools/app/open2gpu"\n', text)
        v = shutil.which("desktop-file-validate")
        if v:
            dv = subprocess.run([v, str(self.paths()[0])], capture_output=True, text=True)
            self.assertEqual(dv.returncode, 0, dv.stdout + dv.stderr)

    def test_refuses_a_folder_a_menu_entry_cannot_quote(self):
        app = self.copy_app(self.t / "a$b" / "app")
        r = self.install(app)
        self.ran(r, 1)
        self.assertEqual(self.files_in_home(), [])

    def test_without_pyside6_nothing_is_written(self):
        fake = self.t / "fakebin"
        fake.mkdir()
        (fake / "python3").write_text("#!/bin/sh\nexit 1\n")
        (fake / "python3").chmod(0o755)
        r = self.install(None, PATH=f"{fake}:{os.environ.get('PATH', '/usr/bin')}")
        self.ran(r, 1)
        self.assertIn("PySide6", r.stderr)
        self.assertIn(str(fake / "python3"), r.stderr)          # says which python3 lacks it
        self.assertEqual(self.files_in_home(), [])

    def test_gpu_stop_does_not_block_install(self):
        """install.sh touches no GPU and starts nothing, so GPU_STOP does not matter to it."""
        stop = self.t / "GPU_STOP"
        stop.write_text("test\n")
        r = self.install(None, O2G_GPU_STOP_FILE=str(stop))
        self.ran(r)
        self.assertTrue(stop.exists())
        self.assertNotIn("nvidia", (self.app / "install.sh").read_text(encoding="utf-8").lower())

    def test_package_layout(self):
        """PKGBUILD's prepare() and package() into a temp pkgdir (no makepkg, nothing installed)."""
        if not shutil.which("desktop-file-validate"):
            self.skipTest("desktop-file-validate not installed")
        tools = self.t / "src"
        shutil.copytree(self.APP.parent / "bench" / "o2gbench", tools / "bench" / "o2gbench",
                        ignore=shutil.ignore_patterns("__pycache__"))
        for f in ("LICENSE", "NOTICE", "THIRD-PARTY.md"):
            (self.t / f).write_text(f"{f}\n")
        pk, work = self.t / "pkg", self.t / "work"
        work.mkdir()
        script = (f'set -e; startdir="{self.app}/packaging"; source "$startdir/PKGBUILD"; '
                  f'pkgdir="{pk}"; prepare; package')
        r = subprocess.run(["bash", "-c", script], cwd=work, capture_output=True, text=True, timeout=60)
        self.ran(r)
        got = sorted(str(p.relative_to(pk)) for p in pk.rglob("*") if p.is_file() or p.is_symlink())
        for want in ("usr/bin/open2gpu", "usr/lib/open2gpu/app/open2gpu", "usr/lib/open2gpu/app/o2gapp/main.py",
                     "usr/lib/open2gpu/app/qml/Main.qml", "usr/lib/open2gpu/app/packaging/open2gpu.svg",
                     "usr/lib/open2gpu/bench/o2gbench/__init__.py",
                     "usr/share/applications/open2gpu.desktop",
                     "usr/share/icons/hicolor/scalable/apps/open2gpu.svg",
                     "usr/share/licenses/open2gpu-app/LICENSE", "usr/share/licenses/open2gpu-app/NOTICE",
                     "usr/share/licenses/open2gpu-app/THIRD-PARTY.md"):
            self.assertIn(want, got)
        self.assertFalse([g for g in got if "__pycache__" in g])
        self.assertEqual(os.readlink(pk / "usr/bin/open2gpu"), "/usr/lib/open2gpu/app/open2gpu")
        self.assertIn("\nExec=open2gpu\n", (pk / "usr/share/applications/open2gpu.desktop").read_text(encoding="utf-8"))
        # the packaged copy runs from its own folder
        c = subprocess.run([str(pk / "usr/lib/open2gpu/app/open2gpu"), "list"], env=self.env(),
                           capture_output=True, text=True, timeout=60)
        self.assertEqual(c.returncode, 0, c.stdout + c.stderr)


class TestAppImage(unittest.TestCase):
    """packaging/appimage.sh into a temp folder: the AppDir layout, its starter (--version and an offscreen
    window with NVML blocked and the stop file set), no personal path inside, and the appimagetool step with a
    stand-in tool (the real one is not installed here). Nothing is downloaded or published."""
    APP = HERE.parent
    SCRIPT = HERE.parent / "packaging" / "appimage.sh"

    def setUp(self):
        self._td = tempfile.TemporaryDirectory()
        self.t = Path(self._td.name)
        self.home = self.t / "home"
        self.home.mkdir()

    def tearDown(self):
        self._td.cleanup()

    def env(self, **kw):
        e = {k: v for k, v in os.environ.items()
             if not k.startswith(("XDG_", "O2G_", "OPEN2GPU_", "APPIMAGE", "PYTHONPATH"))}
        e["PATH"] = os.pathsep.join([os.path.dirname(sys.executable), e.get("PATH", "/usr/bin:/bin")])
        run = self.t / "run"
        run.mkdir(mode=0o700, exist_ok=True)
        e.update(HOME=str(self.home), XDG_CONFIG_HOME=str(self.home / ".config"),
                 XDG_STATE_HOME=str(self.home / ".local/state"), XDG_DATA_HOME=str(self.home / ".local/share"),
                 XDG_RUNTIME_DIR=str(run), PYTHONDONTWRITEBYTECODE="1", QT_QPA_PLATFORM="offscreen",
                 QT_QUICK_BACKEND="software")
        e.update(kw)
        return e

    def build(self, script=None, out=None, **env):
        out = out or self.t / "out"
        r = subprocess.run(["bash", str(script or self.SCRIPT), str(out)], env=self.env(**env),
                           capture_output=True, text=True, timeout=120)
        return r, out / "AppDir"

    def ok(self, r, code=0):
        self.assertEqual(r.returncode, code, f"exit {r.returncode}\n--- stdout\n{r.stdout}--- stderr\n{r.stderr}")
        return r

    def test_appdir_layout(self):
        from o2gapp import brand
        r, d = self.build()
        self.ok(r)
        self.assertIn("AppDir ready", r.stdout)
        self.assertIn("no AppImage file made: appimagetool is not installed", r.stdout)
        # what appimagetool needs at the top: AppRun, exactly one desktop file, the icon it names, .DirIcon
        top = sorted(p.name for p in d.iterdir())
        self.assertEqual(top, [".DirIcon", "AppRun", "open2gpu.desktop", "open2gpu.svg", "usr"])
        self.assertTrue(os.access(d / "AppRun", os.X_OK))
        self.assertEqual(os.readlink(d / ".DirIcon"), "open2gpu.svg")
        desk = (d / "open2gpu.desktop").read_text(encoding="utf-8")
        for line in (f"Name={brand.NAME}", f"Icon={brand.APP_ID}", "Exec=open2gpu", "Categories=Game;",
                     "Type=Application"):
            self.assertIn(f"\n{line}\n", desk)
        self.assertEqual((d / "open2gpu.svg").read_bytes(), (self.APP / "packaging/open2gpu.svg").read_bytes())
        v = shutil.which("desktop-file-validate")
        if v:
            dv = subprocess.run([v, str(d / "open2gpu.desktop")], capture_output=True, text=True)
            self.assertEqual(dv.returncode, 0, dv.stdout + dv.stderr)
        got = sorted(str(p.relative_to(d)) for p in d.rglob("*") if p.is_file() or p.is_symlink())
        lib = "usr/lib/open2gpu"
        for want in ("usr/bin/open2gpu", f"{lib}/app/open2gpu", f"{lib}/app/o2gapp/main.py", f"{lib}/app/qml/Main.qml",
                     f"{lib}/app/packaging/open2gpu.svg", f"{lib}/bench/o2gbench/nvml.py", f"{lib}/build-info",
                     "usr/share/applications/open2gpu.desktop", "usr/share/icons/hicolor/scalable/apps/open2gpu.svg",
                     "usr/share/licenses/open2gpu/LICENSE", "usr/share/licenses/open2gpu/NOTICE",
                     "usr/share/licenses/open2gpu/THIRD-PARTY.md"):
            self.assertIn(want, got)
        # only the app, the sampler and the desktop files: no tests, caches, profiles or runs
        allowed = (f"{lib}/app/o2gapp/", f"{lib}/app/qml/", f"{lib}/bench/o2gbench/", "usr/share/", ".DirIcon",
                   "AppRun", "open2gpu.", "usr/bin/open2gpu", f"{lib}/app/open2gpu", f"{lib}/app/packaging/open2gpu.svg",
                   f"{lib}/build-info")
        self.assertEqual([g for g in got if not g.startswith(allowed)], [])
        self.assertFalse([g for g in got if "__pycache__" in g or g.endswith(".pyc") or "/test" in g])
        self.assertEqual(os.readlink(d / "usr/bin/open2gpu"), "../lib/open2gpu/app/open2gpu")
        info = dict(line.split("=", 1) for line in (d / lib / "build-info").read_text(encoding="utf-8").splitlines())
        self.assertEqual((info["name"], info["version"], info["python"]), (brand.NAME, brand.VERSION, "host"))
        self.assertRegex(info["commit"], r"^([0-9a-f]{12}(\+changes)?|unknown)$")
        # an AppDir is never written over
        r2, _ = self.build()
        self.ok(r2, 2)
        self.assertIn("not empty", r2.stderr)

    def test_no_personal_path_inside(self):
        r, d = self.build()
        self.ok(r)
        import getpass
        import socket
        user = getpass.getuser()
        needles = {str(self.home), str(Path.home()), str(self.APP.parent.parent), f"/{user}/", f"{user}@"}
        if not socket.gethostname().startswith("localhost"):
            needles.add(socket.gethostname())
        for p in d.rglob("*"):
            if p.is_file() and not p.is_symlink():
                data = p.read_bytes()
                for n in needles:
                    self.assertNotIn(n.encode(), data, f"{p.relative_to(d)} holds a personal path or name")

    def test_refuses_an_appdir_with_a_personal_path(self):
        src = self.t / "src"
        shutil.copytree(self.APP, src / "tools/app", ignore=shutil.ignore_patterns("__pycache__", "test"))
        shutil.copytree(self.APP.parent / "bench/o2gbench", src / "tools/bench/o2gbench",
                        ignore=shutil.ignore_patterns("__pycache__"))
        for f in ("LICENSE", "NOTICE", "THIRD-PARTY.md"):
            (src / f).write_text(f"{f}\n")
        (src / "tools/app/qml/Leak.txt").write_text(f"left behind: {self.home}/games\n")
        r, _ = self.build(script=src / "tools/app/packaging/appimage.sh")
        self.ok(r, 1)
        self.assertIn("personal path", r.stderr)
        self.assertIn("qml/Leak.txt", r.stderr)

    def test_starter_version_and_offscreen_window(self):
        from o2gapp import brand
        from fakegpu import make_sysfs
        r, d = self.build()
        self.ok(r)
        v = subprocess.run([str(d / "AppRun"), "--version"], env=self.env(), capture_output=True, text=True,
                           timeout=60)
        self.assertEqual((v.returncode, v.stdout.strip()), (0, f"{brand.NAME} {brand.VERSION}"), v.stderr)
        stop = self.t / "GPU_STOP"
        stop.write_text("test\n")
        pci, mod = make_sysfs(self.t / "sys")
        app_root = d / "usr/lib/open2gpu/app"
        w = subprocess.run([str(d / "AppRun"), "--page", "live"], capture_output=True, text=True, timeout=90,
                           env=self.env(O2G_GPU_STOP_FILE=str(stop), O2G_SYS_PCI=pci, O2G_SYS_MODULE=mod,
                                        OPEN2GPU_REDUCED_MOTION="1", PYTHONPATH=str(HERE / "smokeshim"),
                                        O2G_SMOKE_QUIT_MS="1500", O2G_SMOKE_APP_ROOT=str(app_root)))
        self.assertEqual(w.returncode, 0, w.stdout + w.stderr)
        self.assertIn(f"smoke: kind=main app={app_root} live={app_root}/o2gapp/live.py nvml_blocked=True", w.stdout)
        self.assertIn("smoke: quit nvml_opens=0", w.stdout)
        self.assertNotIn("qml:", w.stderr)                    # no QML warning while loading from the AppDir
        self.assertTrue(stop.exists())
        # the AppDir stays clean: no bytecode written into it
        self.assertFalse([p for p in d.rglob("*") if p.name == "__pycache__"])

    def test_starter_without_pyside6(self):
        r, d = self.build()
        self.ok(r)
        fake = self.t / "py"
        fake.write_text("#!/bin/sh\nexit 1\n")
        fake.chmod(0o755)
        a = subprocess.run([str(d / "AppRun"), "--version"], env=self.env(OPEN2GPU_PYTHON=str(fake)),
                           capture_output=True, text=True, timeout=30)
        self.assertEqual(a.returncode, 127)
        self.assertIn("PySide6", a.stderr)
        self.assertIn(str(fake), a.stderr)

    def test_appimagetool_step_runs_offline_only(self):
        """A stand-in appimagetool records how it is called: never without a local runtime file (the real tool
        would download one), then with --no-appstream, --runtime-file, ARCH and VERSION."""
        from o2gapp import brand
        log = self.t / "tool.log"
        tool = self.t / "appimagetool"
        tool.write_text(f'#!/bin/sh\necho "ARCH=$ARCH VERSION=$VERSION $*" >> "{log}"\n: > "$5"\n')
        tool.chmod(0o755)
        r, _ = self.build(APPIMAGETOOL=str(tool))
        self.ok(r)
        self.assertIn("set APPIMAGE_RUNTIME", r.stdout)
        self.assertFalse(log.exists())
        rt = self.t / "runtime-x86_64"
        rt.write_bytes(b"\x7fELF stand-in")
        out = self.t / "out2"
        r, d = self.build(out=out, APPIMAGETOOL=str(tool), APPIMAGE_RUNTIME=str(rt))
        self.ok(r)
        img = out / f"{brand.NAME}-{brand.VERSION}-x86_64.AppImage"
        self.assertEqual(log.read_text(encoding="utf-8").strip(),
                         f"ARCH=x86_64 VERSION={brand.VERSION} --no-appstream --runtime-file {rt} {d} {img}")
        self.assertTrue(img.exists())


if __name__ == "__main__":
    unittest.main()
