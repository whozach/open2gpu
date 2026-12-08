# SPDX-License-Identifier: MIT
"""End to end through the app: a profile of every launch kind started with the Launch button's slot (Backend.launch)
and run to the end, stopped, crashed, hung, and with GPU_STOP appearing during the run. The run folder, the run
record and the report are checked each time.

Nothing real runs: the "game" is test/fakegame.py (CPU only, writes a frame log), Wine, Proton's Wine, wineserver
and gamescope are small shell stand-ins that log how they were called, the GPU guard is a stand-in that logs its
calls, the GPU sampler reads the fake NVML and the PCI devices come from a made-up sysfs. Offscreen Qt, temporary
home. Processes are checked through /proc/<pid>/stat only; the app may signal only what it started.
Run from tools/app:  python3 -m unittest test.test_e2e
"""
import os
import shlex
import shutil
import signal
import subprocess
import sys
import time
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
sys.path.insert(0, str(HERE))
sys.dont_write_bytecode = True
os.environ["QT_QPA_PLATFORM"] = "offscreen"
os.environ["QT_QUICK_BACKEND"] = "software"

from test_app import Base, launcher_group            # noqa: E402
from test_backend import needs_qt, qt_app            # noqa: E402

PY = sys.executable
GAME = HERE / "fakegame.py"

FAKE_WINE = """#!/bin/sh
# stand-in for Wine (or Proton's Wine): wineboot makes the prefix; anything else runs the "exe" as the fake game.
# The .exe file holds "<seconds> <mode>" for test/fakegame.py.
log="$WINEPREFIX/fakewine.log"
if [ "$1" = wineboot ]; then
    mkdir -p "$WINEPREFIX/drive_c/windows/system32" && : > "$WINEPREFIX/system.reg"
    echo "wineboot by $0" >> "$log"
    exit 0
fi
exe="$1"; shift
echo "run by $0: $exe $*" >> "$log"
read secs mode < "$exe"
exec "@PY@" "@GAME@" "$secs" "$mode"
"""
FAKE_WINESERVER = """#!/bin/sh
[ -n "${WINEPREFIX:-}" ] && echo "wineserver $*" >> "$WINEPREFIX/fakewineserver.log"
exit 0
"""
FAKE_GAMESCOPE = """#!/bin/sh
# stand-in for gamescope: logs its options and the display variables it was given, then runs what follows --
echo "gamescope $*" >> gamescope.log
echo "DISPLAY=${DISPLAY-unset} WAYLAND_DISPLAY=${WAYLAND_DISPLAY-unset}" >> gamescope.log
while [ $# -gt 0 ] && [ "$1" != "--" ]; do shift; done
shift
exec "$@"
"""
FAKE_GUARD = """#!/bin/sh
# stand-in GPU guard: logs each call in the run folder; never touches a GPU. With $FAKEGAME_PIDS it also notes
# which of the game's processes are still alive when it is called (a zombie has ended: it only waits to be
# collected by its parent, which can take a moment on a busy machine).
echo "$1" >> "$2/guard.calls"
if [ -n "${FAKEGAME_PIDS:-}" ] && [ -f "$FAKEGAME_PIDS" ]; then
    for p in $(cat "$FAKEGAME_PIDS"); do
        l=""; read -r l 2>/dev/null < "/proc/$p/stat" || [ -n "$l" ] || continue
        set -- "$1" "$2" ${l##*) }
        [ "$3" != Z ] && echo "$1: $p alive" >> "$2/guard.calls"
    done
fi
exit 0
"""


def running(pid, start):
    """Is the exact process (pid and start time, from /proc/<pid>/stat) still there?"""
    from o2gapp import launcher
    return launcher._proc_start(pid) == start


@needs_qt
class TestEndToEnd(Base):
    def setUp(self):
        super().setUp()
        self.qapp = qt_app()
        from o2gapp import live, profiles
        from fakegpu import FakeNvml
        self._nvml, live.Nvml = live.Nvml, FakeNvml
        FakeNvml.mode = "ok"
        self._saved_env = {k: os.environ.get(k) for k in ("DISPLAY", "WAYLAND_DISPLAY", "FAKEGAME_PIDS")}
        r = self.root
        # fake build, Wine, Proton (a path with spaces and parentheses), gamescope and guard
        dl = r / "build/bin"
        dl.mkdir(parents=True)
        (dl / "d3d11.dll").write_bytes(b"MZ fake")
        (dl / "dxgi.dll").write_bytes(b"MZ fake")
        self.wine = self.tool(r / "wine/bin/wine", FAKE_WINE)
        self.tool(r / "wine/bin/wineserver", FAKE_WINESERVER)
        self.proton = self.tool(r / "Proton 9.0 (Beta)/files/bin/wine", FAKE_WINE)
        self.tool(r / "Proton 9.0 (Beta)/files/bin/wineserver", FAKE_WINESERVER)
        self.gamescope = self.tool(r / "gamescope/gamescope", FAKE_GAMESCOPE)
        self.guard = self.tool(r / "lab/tools/guard.sh", FAKE_GUARD)
        self.stop = r / "lab" / "GPU_STOP"                # where the app looks: next to the guard's folder
        smoke = r / "smoke/d3d11smoke.exe"
        smoke.parent.mkdir()
        smoke.write_text("1.5 0\n")
        profiles.save_settings(profiles.Settings(dxvk_dlls=str(dl), wine=str(self.wine), smoke_exe=str(smoke),
                                                 gamescope=str(self.gamescope), gpu_guard=str(self.guard)))
        from o2gapp.backend import Backend
        self.b = Backend(reduced_motion=True)
        self.toasts = []
        self.b.toast.connect(lambda text, kind: self.toasts.append((kind, text)))

    def tearDown(self):
        from o2gapp import live, main
        for rec in self.b.runner.active():                # never leave a run behind
            self.b.runner.stop(rec, grace=0.5)
        self.pump_until(lambda: not self.b.runner.active(), 15)
        main.close_window(self.qapp, {"backend": self.b})
        live.Nvml = self._nvml
        for k, v in self._saved_env.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v
        super().tearDown()

    # ---------- helpers ----------
    def tool(self, path, text):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text.replace("@PY@", PY).replace("@GAME@", str(GAME)))
        path.chmod(0o755)
        return path

    def game_exe(self, name, secs, mode="0"):
        exe = self.root / "games" / name / "Game.exe"
        exe.parent.mkdir(parents=True)
        exe.write_text(f"{secs} {mode}\n")
        return exe

    def native_cmd(self, secs, mode="0"):
        return f"{shlex.quote(PY)} {shlex.quote(str(GAME))} {secs} {mode}"

    def profile(self, **kw):
        from o2gapp import profiles
        p = profiles.Profile(**kw)
        self.assertEqual(profiles.save_profile(p), [])
        self.b._load_profiles()
        return p

    def pump_until(self, cond, timeout):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            self.qapp.processEvents()
            if cond():
                return True
            time.sleep(0.02)
        self.qapp.processEvents()
        return cond()

    def launch(self, pid):
        r = self.b.launch(pid)
        self.assertTrue(r["ok"], r["errors"])
        return r["runId"]

    def record(self, run_id):
        from o2gapp import launcher, paths
        return launcher.read_record(paths.runs_dir() / run_id)

    def wait_end(self, run_id, timeout=30):
        self.assertTrue(self.pump_until(lambda: (self.record(run_id) or {}).get("state") not in (None, "running")
                                        and not self.b.runner.active(), timeout),
                        f"run {run_id} did not end: {self.record(run_id)}")
        self.pump_until(lambda: False, 0.2)              # the app's own update after the end
        return self.record(run_id)

    def wait_frames(self, run_id, n=20, timeout=15):
        """Wait until the game has written at least n whole frame rows; returns how many it had then. The file
        only grows, so a later count is at least this one (assert >= it, never > n: exactly n is normal)."""
        csv = Path(self.record(run_id)["frames_csv"])
        rows = lambda: csv.read_text(encoding="utf-8").count("\n") - 1 if csv.exists() else 0   # noqa: E731 (header)
        self.assertTrue(self.pump_until(lambda: rows() >= n, timeout), "the game wrote no frames")
        return rows()

    def files(self, run_id):
        from o2gapp import paths
        return sorted(p.name for p in (paths.runs_dir() / run_id).iterdir())

    def report(self, run_id):
        r = self.b.exportReport(run_id)
        self.assertTrue(r["ok"], r)
        from o2gapp import paths
        text = (paths.runs_dir() / run_id / "report.md").read_text(encoding="utf-8")
        self.assertNotIn(str(self.root), text)            # no personal or temporary path in a shareable report
        self.assertNotIn(str(Path.home()), text)
        return text

    def check_finished(self, run_id, frames=True, kind="native"):
        from o2gapp import launcher
        from o2gapp.strings import t
        rec = self.wait_end(run_id)
        self.assertEqual((rec["state"], rec["exit_code"], rec["stopped_by_user"]), ("ended", 0, False), rec)
        self.assertEqual((rec["guard_pre_rc"], rec["guard_rc"]), (0, 0))
        d = Path(rec["dir"])
        self.assertEqual((d / "guard.calls").read_text(encoding="utf-8").split(), ["pre", "post"])
        want = {"run.sh", "game.sh", "env.txt", "argv.txt", "log.txt", "run.json", "guard.calls"}
        if frames:
            want.add("frames.csv")
        self.assertLessEqual(want, set(self.files(run_id)))
        log = (d / "log.txt").read_text(encoding="utf-8")
        self.assertIn(f"{launcher.EXIT_TAG}0", log)
        self.assertIn(f"{launcher.GUARD_PRE_TAG}0", log)
        self.assertIn(f"{launcher.GUARD_TAG}0", log)
        fs = rec["frame_summary"]
        if frames:
            self.assertGreater(fs["frames"], 20)
            self.assertEqual(sorted(x["gpu"] for x in fs["share"]), [0, 1])   # split 2:3 over both GPUs
        else:
            self.assertEqual(fs, {})
        self.assertEqual(rec["kind"], kind)
        self.assertIn(("info", t("toast.ended", name=rec["profile_name"])), self.toasts)
        rep = self.report(run_id)
        self.assertIn(f"| {t('rpt.state')} | ended |", rep)
        self.assertIn(f"| {t('rpt.exit_code')} | 0 |", rep)
        self.assertIn(t("rpt.guard", pre=0, post=0), rep)
        if frames:
            self.assertIn(f"| {t('rpt.frames')} | {fs['frames']} |", rep)
        listed = [r for r in self.b.runs if r["id"] == run_id]
        self.assertEqual(len(listed), 1)                  # the Runs page lists it, ended
        self.assertEqual(listed[0]["state"], "ended")
        return rec, d, rep

    def env_txt(self, d):
        return dict(line.split("=", 1) for line in (d / "env.txt").read_text(encoding="utf-8").splitlines() if "=" in line)

    # ---------- every launch kind, start to end ----------
    def test_native(self):
        self.profile(id="native", name="Native game", kind="native", command=self.native_cmd(1.5))
        rec, d, rep = self.check_finished(self.launch("native"))
        env = self.env_txt(d)
        self.assertEqual((env["O2G_AFR"], env["O2G_SPLIT"]), ("afr", "2:3"))
        self.assertEqual(env["O2G_FRAMES_CSV"], str(d / "frames.csv"))
        self.assertNotIn("WINEPREFIX", env)
        self.assertNotIn("gamescope", (d / "run.sh").read_text(encoding="utf-8"))
        self.assertIn(f"| {t_('rpt.kind')} | native |", rep)

    def test_wine(self):
        exe = self.game_exe("Wine Game", 1.5)
        self.profile(id="wine-game", name="Wine game", kind="wine", exe=str(exe))
        rec, d, rep = self.check_finished(self.launch("wine-game"), kind="wine")
        env = self.env_txt(d)
        prefix = Path(env["WINEPREFIX"])
        from o2gapp import paths
        self.assertEqual(prefix.parent, paths.prefixes_dir())       # an app-made prefix, never Steam's
        self.assertEqual(env["WINEDLLOVERRIDES"].split(";")[0], "d3d11,dxgi=n")
        self.assertEqual(env["DXVK_LOG_PATH"], str(d))
        wl = (prefix / "fakewine.log").read_text(encoding="utf-8")
        self.assertIn(f"wineboot by {self.wine}", wl)
        self.assertIn(f"run by {self.wine}: {exe}", wl)
        self.assertTrue((prefix / "drive_c/windows/system32/d3d11.dll").is_file())   # the build's DLLs in the prefix
        self.assertIn("-k", (prefix / "fakewineserver.log").read_text(encoding="utf-8"))   # wineserver ended after the game
        self.assertIn(f"| {t_('rpt.kind')} | wine |", rep)

    def test_proton(self):
        """A Wine profile pointing at Proton's Wine (<Proton>/files/bin/wine): that binary runs the game."""
        exe = self.game_exe("Proton Game", 1.5)
        self.profile(id="proton-game", name="Proton game", kind="wine", exe=str(exe), wine=str(self.proton))
        rec, d, rep = self.check_finished(self.launch("proton-game"), kind="wine")
        prefix = Path(self.env_txt(d)["WINEPREFIX"])
        wl = (prefix / "fakewine.log").read_text(encoding="utf-8")
        self.assertIn(f"run by {self.proton}: {exe}", wl)
        self.assertNotIn(str(self.wine), wl)                        # not the default Wine
        self.assertIn(shlex.quote(str(self.proton)), (d / "game.sh").read_text(encoding="utf-8"))
        self.assertIn(str(self.proton.parent / "wineserver"), rec["wineserver"])

    def test_gamescope_hidden(self):
        """A hidden run goes through headless gamescope, without the desktop's display variables."""
        os.environ["DISPLAY"], os.environ["WAYLAND_DISPLAY"] = ":fake", "fake-wayland"
        self.profile(id="hidden", name="Hidden game", kind="native", command=self.native_cmd(1.5), hidden=True,
                     hidden_size="1280x720")
        rec, d, rep = self.check_finished(self.launch("hidden"))
        self.assertTrue(rec["hidden"])
        gl = (d / "gamescope.log").read_text(encoding="utf-8").splitlines()
        self.assertEqual(gl[0], f"gamescope --backend headless -W 1280 -H 720 -- sh {d / 'game.sh'}")
        self.assertEqual(gl[1], "DISPLAY=unset WAYLAND_DISPLAY=unset")
        self.assertIn(t_("rpt.kind_hidden", kind="native"), rep)
        self.assertIn(("info", t_("toast.started_hidden", name="Hidden game")), self.toasts)

    def test_smoke_test_profile(self):
        """The built-in smoke test: Wine, the build's DLLs copied next to it, headless gamescope, a time limit."""
        self.profile(id="smoke", name="Smoke", kind="test")
        rec, d, rep = self.check_finished(self.launch("smoke"), kind="test")
        self.assertTrue({"d3d11.dll", "dxgi.dll", "d3d11smoke.exe", "gamescope.log"} <= set(self.files(rec["id"])))
        run_sh = (d / "run.sh").read_text(encoding="utf-8")
        self.assertIn("timeout -k 5", run_sh)
        self.assertIn("gamescope --backend headless", (d / "gamescope.log").read_text(encoding="utf-8"))
        self.assertIn("dxvk.maxFrameRate", self.env_txt(d)["DXVK_CONFIG"])

    # ---------- stop, crash, hang ----------
    def test_stop(self):
        self.profile(id="long", name="Long game", kind="native", command=self.native_cmd(60))
        run_id = self.launch("long")
        seen = self.wait_frames(run_id)
        pid = self.record(run_id)["pid"]
        self.assertTrue(self.b.stopRun())
        rec = self.wait_end(run_id, 20)
        self.assertEqual((rec["state"], rec["stopped_by_user"]), ("stopped", True))
        self.assertEqual(launcher_group(pid), [])                  # the run's whole process group is gone
        d = Path(rec["dir"])
        self.assertEqual((d / "guard.calls").read_text(encoding="utf-8").split(), ["pre", "post"])   # post check after a stop
        self.assertIn("open2gpu: stop requested", (d / "log.txt").read_text(encoding="utf-8"))
        self.assertGreaterEqual(rec["frame_summary"]["frames"], max(seen, 20))   # every frame before Stop is kept
        self.assertIn(("info", t_("toast.stopped", name="Long game")), self.toasts)
        rep = self.report(run_id)
        self.assertIn(t_("rpt.state_by_user", state="stopped"), rep)
        self.assertFalse(self.b.stopRun())                          # nothing left to stop

    def test_crash(self):
        """The game segfaults: the run ends with the shell's code for it (128 + 11) and says so."""
        self.profile(id="crash", name="Crashing game", kind="native", command=self.native_cmd(1, "segv"))
        run_id = self.launch("crash")
        rec = self.wait_end(run_id)
        self.assertEqual((rec["state"], rec["exit_code"], rec["stopped_by_user"]), ("ended", 128 + signal.SIGSEGV, False))
        self.assertEqual(Path(rec["dir"], "guard.calls").read_text(encoding="utf-8").split(), ["pre", "post"])
        self.assertGreater(rec["frame_summary"]["frames"], 10)     # the frames before the crash are kept
        self.assertIn(("error", t_("toast.ended_code", name="Crashing game", code=139)), self.toasts)
        rep = self.report(run_id)
        self.assertIn(f"| {t_('rpt.exit_code')} | 139 |", rep)
        listed = [r for r in self.b.runs if r["id"] == run_id][0]
        self.assertEqual((listed["state"], listed["exit_code"]), ("ended", 139))

    def test_hang_kills_only_its_own_processes(self):
        """A game that stops answering and ignores SIGTERM (with a child that does too): Stop ends both after the
        grace time, and an identical game started outside the app keeps running (nothing is killed by name)."""
        pids = self.root / "game.pids"
        os.environ["FAKEGAME_PIDS"] = str(pids)
        bystander = subprocess.Popen([PY, str(GAME), "1", "hang"], start_new_session=True,
                                     env={**os.environ, "FAKEGAME_PIDS": str(self.root / "bystander.pids")},
                                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            self.profile(id="hang", name="Hanging game", kind="native", command=self.native_cmd(1, "hang"))
            run_id = self.launch("hang")
            self.assertTrue(self.pump_until(lambda: pids.exists() and pids.read_text(encoding="utf-8").strip(), 20), "game never hung")
            self.assertTrue(self.pump_until(lambda: (self.root / "bystander.pids").exists(), 20))
            from o2gapp import launcher
            game, child = (int(x) for x in pids.read_text(encoding="utf-8").split())
            procs = [(p, launcher._proc_start(p)) for p in (game, child)]
            outside = [int(x) for x in (self.root / "bystander.pids").read_text(encoding="utf-8").split()]
            outside = [(p, launcher._proc_start(p)) for p in outside]
            self.assertTrue(all(running(p, s) for p, s in procs + outside))
            pid = self.record(run_id)["pid"]
            t0 = time.monotonic()
            self.assertTrue(self.b.stopRun())
            rec = self.wait_end(run_id, 30)
            took = time.monotonic() - t0
            self.assertTrue(self.pump_until(lambda: not any(running(p, s) for p, s in procs), 10),
                            "the hung game or its child survived Stop")
            self.assertGreaterEqual(took, 4.0)                      # SIGTERM first, SIGKILL only after the grace time
            self.assertEqual((rec["state"], rec["stopped_by_user"]), ("stopped", True))
            self.assertEqual(launcher_group(pid), [])
            self.assertTrue(all(running(p, s) for p, s in outside))  # the same program outside the app: untouched
            self.assertIsNone(bystander.poll())
            # the post check ran after the game and its child were gone, not while they still held a GPU
            self.assertEqual(Path(rec["dir"], "guard.calls").read_text(encoding="utf-8").split("\n"), ["pre", "post", ""])
            self.assertIn("open2gpu: stop requested", Path(rec["dir"], "log.txt").read_text(encoding="utf-8"))
            self.report(run_id)
        finally:
            bp = self.root / "bystander.pids"
            own = [int(p) for p in bp.read_text(encoding="utf-8").split()] if bp.exists() else [bystander.pid]
            if pids.exists():                                 # the hung game, if a failed check left it
                own += [int(p) for p in pids.read_text(encoding="utf-8").split()]
            for p in own:                                     # this test's own processes, by pid
                try:
                    os.kill(p, signal.SIGKILL)
                except ProcessLookupError:
                    pass
            bystander.wait(10)

    def test_post_check_waits_for_left_children(self):
        """The game exits but leaves a child that ends 2 s later: the guard's post check waits for it (bounded),
        so it never runs while a process of the run could still hold a GPU."""
        pids = self.root / "game.pids"
        os.environ["FAKEGAME_PIDS"] = str(pids)     # the child ends by itself: nothing to clean up
        self.profile(id="leave", name="Leaving game", kind="native", command=self.native_cmd(0.5, "leave"))
        run_id = self.launch("leave")
        rec = self.wait_end(run_id, 30)
        self.assertEqual((rec["state"], rec["exit_code"]), ("ended", 0))
        self.assertTrue(pids.exists(), "the game never left its child")
        d = Path(rec["dir"])
        self.assertEqual((d / "guard.calls").read_text(encoding="utf-8").split("\n"), ["pre", "post", ""])
        from o2gapp import launcher
        log = (d / "log.txt").read_text(encoding="utf-8")
        self.assertIn("fakegame: leaving a child behind", log)
        self.assertNotIn(launcher.GROUP_LEFT_TAG, log)              # ended within the bound
        self.assertEqual(launcher_group(rec["pid"]), [])

    # ---------- GPU_STOP appears during a run ----------
    def test_gpu_stop_mid_run(self):
        """GPU_STOP appears while a game runs: GPU readings pause at once (no NVML call), the Live page and the
        overlay say so, no new run starts, the running game is left to the user (the app never stops it on its
        own) and Stop still works, with the guard's post check."""
        self.profile(id="long", name="Long game", kind="native", command=self.native_cmd(60))
        self.profile(id="other", name="Other game", kind="native", command=self.native_cmd(1))
        run_id = self.launch("long")
        self.wait_frames(run_id)
        calls = lambda: sum((self.b.sampler.nvml_calls() or {}).values())    # noqa: E731
        self.assertTrue(self.pump_until(lambda: calls() > 0, 10))
        self.stop.write_text("test: stop all GPU work\n")
        self.assertTrue(self.pump_until(lambda: self.b.gpuState["state"] == "stop", 5))
        self.pump_until(lambda: False, 1.2)                          # a sample already under way may finish
        before = calls()
        self.pump_until(lambda: False, 2.5)
        self.assertEqual(calls(), before, "NVML was called while GPU_STOP was set")
        self.assertIn("GPU_STOP", self.b.overlay.get("gpu_note", ""))
        self.assertTrue(all(g.get("paused") for g in self.b.gpus))
        r = self.b.launch("other")                                   # no new run while the stop file is there
        self.assertFalse(r["ok"])
        self.assertEqual(r["errors"], [self.b.gpuState["text"]])
        self.assertEqual(len(self.b.runner.active()), 1)             # the running game is not touched by the app
        rec = self.record(run_id)
        self.assertEqual(rec["state"], "running")
        self.assertTrue(self.b.stopRun())
        rec = self.wait_end(run_id, 20)
        self.assertEqual((rec["state"], rec["stopped_by_user"]), ("stopped", True))
        self.assertEqual(Path(rec["dir"], "guard.calls").read_text(encoding="utf-8").split(), ["pre", "post"])
        self.assertEqual(calls(), before)
        rep = self.report(run_id)
        self.assertIn(t_("rpt.state_by_user", state="stopped"), rep)
        # a run planned before the file appeared would still be refused by run.sh itself
        from o2gapp import launcher, profiles
        self.stop.unlink()
        pl = launcher.plan(profiles.get_profile("other"), profiles.load_settings())
        self.assertEqual(pl.errors, [])
        self.stop.write_text("test\n")
        run = launcher.Runner().start(pl, profiles.get_profile("other"))
        self.assertTrue(self.pump_until(lambda: (launcher.read_record(run["dir"]) or {}).get("state") != "running", 15))
        late = launcher.read_record(run["dir"])
        self.assertEqual((late["state"], late["exit_code"]), ("refused", launcher.REFUSED_EXIT))
        self.assertFalse((Path(run["dir"]) / "guard.calls").exists())   # refused before the guard and the game
        self.assertFalse((Path(run["dir"]) / "frames.csv").exists())
        self.stop.unlink()
        self.assertTrue(self.pump_until(lambda: calls() > before, 5))   # readings resume once it is gone


def t_(key, **fields):
    from o2gapp.strings import t
    return t(key, **fields)


if __name__ == "__main__":
    unittest.main()
