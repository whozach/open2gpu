# SPDX-License-Identifier: MIT
"""Unit tests for the app's logic (no window, no GPU, no Wine). Run from tools/app:
    python3 -m unittest test.test_app
"""
import contextlib
import io
import os
import re
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
sys.path.insert(0, str(Path(__file__).resolve().parent))      # fakegpu, homeguard
sys.dont_write_bytecode = True


def launcher_group(pgid):
    """Pids in process group pgid, from /proc/<pid>/stat only (no cmdline reads)."""
    out = []
    for d in os.listdir("/proc"):
        if d.isdigit():
            try:
                with open(f"/proc/{d}/stat") as f:
                    if int(f.read().rsplit(")", 1)[1].split()[2]) == pgid:
                        out.append(int(d))
            except (OSError, ValueError, IndexError):
                pass
    return out


# Windows (docs/app-windows.md): these tests also run in Windows Python. Starting games there is refused until a
# Windows process backend exists, so the Linux process tests skip; known gaps are expected failures there, so a
# fix shows up as an unexpected success.
ON_WINDOWS = os.name == "nt"
LINUX_STARTS = "starts games through the Linux process backend; Windows refuses every start (docs/app-windows.md)"


def linux_only(why):
    return unittest.skipIf(ON_WINDOWS, why)


def windows_gap(test):
    """Known Windows gap, listed in docs/app-windows.md: an expected failure in Windows Python."""
    return unittest.expectedFailure(test) if ON_WINDOWS else test


class Base(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self._env = {k: os.environ.get(k) for k in ("HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME", "XDG_DATA_HOME",
                                                     "O2G_GPU_GUARD", "O2G_GPU_STOP_FILE", "O2G_GPU1_IN_VM_FILE",
                                                     "O2G_SYS_PCI", "O2G_SYS_MODULE", "O2G_PCI_IDS")}
        # a made-up sysfs: no test reads the machine's PCI devices (nor its PCI ID list)
        os.environ["O2G_PCI_IDS"] = ""
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        from fakegpu import make_sysfs
        os.environ["O2G_SYS_PCI"], os.environ["O2G_SYS_MODULE"] = make_sysfs(Path(self.tmp.name) / "sysfs")
        os.environ.pop("O2G_GPU_GUARD", None)
        os.environ.pop("O2G_GPU_STOP_FILE", None)
        os.environ.pop("O2G_GPU1_IN_VM_FILE", None)
        os.environ["HOME"] = str(self.root / "home")           # nothing may fall back to the real home
        (self.root / "home").mkdir()
        os.environ["XDG_CONFIG_HOME"] = str(self.root / "c")
        os.environ["XDG_STATE_HOME"] = str(self.root / "s")
        os.environ["XDG_DATA_HOME"] = str(self.root / "d")
        from o2gapp import paths
        paths.ensure()

    def tearDown(self):
        for k, v in self._env.items():
            if v is None:
                os.environ.pop(k, None)
            else:
                os.environ[k] = v
        self.tmp.cleanup()

    def fake_build(self):
        """Settings pointing at fake (empty) files: enough for planning, never executed."""
        from o2gapp import profiles
        dl = self.root / "dxvk"
        dl.mkdir()
        (dl / "d3d11.dll").write_bytes(b"")
        (dl / "dxgi.dll").write_bytes(b"")
        wine = self.root / "wine/bin/wine"
        wine.parent.mkdir(parents=True)
        wine.write_text("#!/bin/sh\n")
        smoke = self.root / "d3d11smoke.exe"
        smoke.write_bytes(b"")
        return profiles.Settings(dxvk_dlls=str(dl), wine=str(wine), smoke_exe=str(smoke), gamescope="/bin/true")


class TestProfiles(Base):
    def test_roundtrip_and_defaults(self):
        from o2gapp import profiles
        p = profiles.Profile(name='Game "One"', kind="native", command="./run --x 'a b'")
        self.assertEqual(profiles.save_profile(p), [])
        self.assertEqual(p.id, "game-one")
        q = profiles.get_profile("game-one")
        self.assertEqual(q.name, 'Game "One"')
        self.assertEqual(q.command, "./run --x 'a b'")
        self.assertEqual((q.split, q.frames_in_flight, q.pacer, q.split_auto, q.cross), ("2:3", 2, "tick", False, "link"))
        text = (profiles.paths.profiles_dir() / "game-one.toml").read_text(encoding="utf-8")
        self.assertIn('split = "2:3"', text)

    def test_unique_ids_and_delete(self):
        from o2gapp import profiles
        for _ in range(2):
            profiles.save_profile(profiles.Profile(name="Same", kind="native", command="x"))
        ids = sorted(p.id for p in profiles.load_profiles())
        self.assertEqual(ids, ["same", "same-2"])
        self.assertTrue(profiles.delete_profile("same-2"))
        self.assertFalse(profiles.delete_profile("../settings"))

    def test_validation(self):
        from o2gapp import profiles
        bad = profiles.Profile(name="", kind="wine", split="0:3", frames_in_flight=7, cross="x", args="'open")
        errs = " ".join(profiles.validate(bad))
        for frag in ("Name", ".exe", "Split", "Frames in flight", "Frame copy", "Arguments"):
            self.assertIn(frag, errs)

    def test_hand_edited_file_with_wrong_types(self):
        from o2gapp import profiles
        (profiles.paths.profiles_dir() / "hand.toml").write_text(
            'name = "Hand"\nkind = "native"\ncommand = "x"\nenabled = "yes"\nframes_in_flight = "3"\nunknown = 1\n')
        p = profiles.get_profile("hand")
        self.assertTrue(p.enabled)              # a non-bool keeps the default
        self.assertEqual(p.frames_in_flight, 3)

    def test_env_on_off(self):
        from o2gapp import profiles
        s = profiles.Settings(gpu1_pci="0000:07:00.0")
        self.assertEqual(profiles.render_env(profiles.Profile(enabled=False), s), {})
        env = profiles.render_env(profiles.Profile(split="1:2", pacer="off", frames_in_flight=3, cross="staging"), s, "/x.csv")
        self.assertEqual(env["O2G_AFR"], "afr")
        self.assertEqual(env["O2G_SPLIT"], "1:2")
        self.assertEqual(env["O2G_CROSS"], "staging")
        self.assertEqual(env["O2G_GPU1"], "0000:07:00.0")
        self.assertEqual(env["DXVK_CONFIG"], "dxgi.maxFrameLatency = 3")
        self.assertEqual(env["O2G_FRAMES_CSV"], "/x.csv")
        env = profiles.render_env(profiles.Profile(split_auto=True, pacer="ema"), s, "/x.csv")
        # only names the render build reads: pacing and auto split have no variable there yet
        self.assertLessEqual({k for k in env if k.startswith("O2G_")}, set(profiles.FORK_ENV))
        self.assertEqual(env["O2G_PACER"], "ema")
        self.assertNotIn("O2G_PACER_HZ", env)              # only tick has a rate
        self.assertEqual(env["O2G_SPLIT"], profiles.Profile().split)   # the fixed ratio still runs

    def test_fork_reads_every_variable_we_set(self):
        """With O2G_FORK_SRC=<DXVK fork checkout>, every O2G_ name the app sets is read by the fork."""
        import re
        from o2gapp import profiles
        src = os.environ.get("O2G_FORK_SRC")
        if not src:
            self.skipTest("O2G_FORK_SRC not set")
        read = set()
        for f in Path(src, "src").rglob("*.cpp"):
            read |= set(re.findall(r'getEnvVar\("(O2G_[A-Z0-9_]+)"\)', f.read_text(errors="replace")))
        self.assertTrue(read, "no getEnvVar calls found: wrong folder?")
        self.assertEqual(set(profiles.FORK_ENV) - read, set())
        self.assertIn("O2G_CLOCK_OFFSET_NS", read)          # set by the launcher under Wine
        for reserved in ("O2G_PACING", "O2G_SPLIT_AUTO", "O2G_FRAMES_IN_FLIGHT"):
            self.assertNotIn(reserved, read, f"{reserved} is read now: wire it in render_env")


class TestPacer(Base):
    def test_default_is_tick(self):
        from o2gapp import profiles
        self.assertEqual(profiles.Profile().pacer, "tick")
        self.assertEqual(profiles.profile_from_dict({"name": "G"}).pacer, "tick")

    def test_note_only_for_ema(self):
        from o2gapp import profiles
        self.assertEqual(profiles.pacer_note("ema"),
                         "Smoother, but may be covered by a third-party patent. Not reviewed by a lawyer. "
                         "Use at your own risk.")
        self.assertEqual(profiles.pacer_note("tick"), "")
        self.assertEqual(profiles.pacer_note("off"), "")

    def test_values_validated_and_old_profiles_migrated(self):
        from o2gapp import paths, profiles
        self.assertTrue(profiles.validate(profiles.Profile(name="G", kind="native", command="x", pacer="alt")))
        d = paths.profiles_dir()
        (d / "old-off.toml").write_text('name = "Off"\nkind = "native"\ncommand = "x"\npacing = false\n')
        (d / "old-on.toml").write_text('name = "On"\nkind = "native"\ncommand = "x"\npacing = true\n')
        (d / "bad.toml").write_text('name = "Bad"\nkind = "native"\ncommand = "x"\npacer = "alt"\n')
        got = {p.id: p.pacer for p in profiles.load_profiles()}
        self.assertEqual(got, {"old-off": "off", "old-on": "tick", "bad": "tick"})
        self.assertNotIn("pacing", profiles.Profile().to_dict())

    def test_pacer_env_and_tick_rate(self):
        from o2gapp import profiles
        s = profiles.Settings()
        self.assertTrue(profiles.pacer_sent())
        env = profiles.render_env(profiles.Profile(), s, display_hz=143.9)
        self.assertEqual((env["O2G_PACER"], env["O2G_PACER_HZ"]), ("tick", "144"))     # display refresh
        env = profiles.render_env(profiles.Profile(pacer_hz=120), s, display_hz=144)
        self.assertEqual(env["O2G_PACER_HZ"], "120")                                   # set in the profile
        env = profiles.render_env(profiles.Profile(kind="test", test_fps=30), s)
        self.assertEqual(env["O2G_PACER_HZ"], "30")                                    # test frame cap
        env = profiles.render_env(profiles.Profile(), s)                               # no display known
        self.assertEqual(env["O2G_PACER"], "tick")
        self.assertNotIn("O2G_PACER_HZ", env)
        self.assertIn("No tick rate", profiles.pacer_status(profiles.Profile()))
        for pacer in ("ema", "off"):
            env = profiles.render_env(profiles.Profile(pacer=pacer), s, display_hz=60)
            self.assertEqual(env["O2G_PACER"], pacer)
            self.assertNotIn("O2G_PACER_HZ", env)
        self.assertIn("does not pace with EMA", profiles.pacer_status(profiles.Profile(pacer="ema")))
        self.assertEqual(profiles.render_env(profiles.Profile(enabled=False), s, display_hz=60), {})
        self.assertTrue(profiles.validate(profiles.Profile(name="G", kind="native", command="x", pacer_hz=5000)))

    def test_pacer_result_from_logs(self):
        from o2gapp import launcher
        d = self.root / "run"
        d.mkdir()
        self.assertEqual(launcher.pacer_from_logs(d), "")
        (d / "log.txt").write_text("info:  O2G: pacer tick at 60 Hz: each present is released on the next free tick\n")
        self.assertEqual(launcher.pacer_from_logs(d), "pacer tick at 60 Hz: each present is released on the next free tick")
        (d / "game_d3d11.log").write_text("info:  O2G: pacer tick at 60 Hz: each present is released\n"
                                          "info:  O2G: pacer tick at 60 Hz: 12 of 600 presents held, avg 0.8 ms, max 3.1 ms\n")
        self.assertEqual(launcher.pacer_from_logs(d), "pacer tick at 60 Hz: 12 of 600 presents held, avg 0.8 ms, max 3.1 ms")
        launcher.write_record({"id": "r", "dir": str(d), "pid": 0, "state": "ended", "started": 1.0, "ended": 2.0,
                               "exit_code": 0})
        from o2gapp import paths
        (paths.runs_dir() / "20260101-000000-r").symlink_to(d)
        rec = launcher.list_runs()[0]
        self.assertIn("12 of 600 presents held", rec["pacer_result"])

    @linux_only(LINUX_STARTS)
    def test_default_launch_path_never_sets_ema(self):
        from o2gapp import launcher, profiles
        saved = profiles.FORK_ENV
        try:
            for fork_env in (tuple(k for k in saved if not k.startswith("O2G_PACER")), saved):   # not sent / sent
                profiles.FORK_ENV = fork_env
                p = profiles.Profile(id="n", name="N", kind="native", command="true")
                pl = launcher.plan(p, profiles.Settings())
                self.assertEqual(pl.errors, [])
                self.assertNotIn("ema", pl.env.get("O2G_PACER", ""))
                self.assertNotIn("O2G_PACER=ema", pl.script + pl.inner)
                if "O2G_PACER" in fork_env:
                    self.assertEqual(pl.env["O2G_PACER"], "tick")
                    pe = launcher.plan(profiles.Profile(id="e", name="E", kind="native", command="true",
                                                        pacer="ema"), profiles.Settings())
                    self.assertEqual(pe.env["O2G_PACER"], "ema")       # only when chosen explicitly
        finally:
            profiles.FORK_ENV = saved


class TestSettingsChecks(Base):
    @windows_gap                  # no executable bit on Windows: "not executable" cannot be seen
    def test_each_field(self):
        from o2gapp import checks, profiles
        sysd = self.root / "sys"
        (sysd / "0000:07:00.0").mkdir(parents=True)
        c = checks.check_settings(profiles.Settings(gamescope="/nope/gamescope"), sys_pci=str(sysd))
        self.assertEqual(c["dxvk_dlls"]["state"], "info")           # not published yet: nothing the user can fix
        self.assertEqual(c["wine"]["state"], "warn")
        self.assertEqual(c["smoke_exe"]["state"], "info")
        self.assertEqual(c["gamescope"]["state"], "warn")
        self.assertEqual(c["gpu1_pci"]["state"], "info")
        self.assertEqual(c["gpu_guard"]["state"], "info")             # optional: not a thing to check
        s = self.fake_build()
        (self.root / "dxvk" / "dxgi.dll").unlink()
        s.wine = str(self.root / "wine/bin/wine")          # exists but is not executable
        s.gpu1_pci = "0000:07:00.0"
        c = checks.check_settings(s, sys_pci=str(sysd))
        self.assertEqual(c["dxvk_dlls"], {"state": "error", "text": "Missing here: dxgi.dll"})
        self.assertEqual(c["wine"]["state"], "error")
        self.assertEqual(c["smoke_exe"]["state"], "ok")
        self.assertEqual(c["gpu1_pci"]["state"], "ok")
        s.gpu1_pci = "07:00.0"
        self.assertEqual(checks.check_settings(s, sys_pci=str(sysd))["gpu1_pci"]["state"], "error")
        s.gpu1_pci = "0000:08:00.0"
        self.assertIn("No PCI device", checks.check_settings(s, sys_pci=str(sysd))["gpu1_pci"]["text"])

    @windows_gap
    def test_guard_and_stop_file(self):
        from o2gapp import checks, profiles
        g = self.root / "testing/tools/guard.sh"
        g.parent.mkdir(parents=True)
        g.write_text("#!/bin/sh\n")
        s = profiles.Settings(gpu_guard=str(g))
        self.assertEqual(checks.check_settings(s)["gpu_guard"]["state"], "error")   # not executable
        g.chmod(0o755)
        self.assertEqual(checks.check_settings(s)["gpu_guard"]["state"], "ok")
        self.assertEqual(checks.check_settings(profiles.Settings(gpu_guard="none"))["gpu_guard"]["state"], "info")
        st = checks.stop_file_state(s)
        self.assertEqual((st["path"], st["set"]), (str(self.root / "testing/GPU_STOP"), False))
        (self.root / "testing/GPU_STOP").write_text("x")
        self.assertTrue(checks.stop_file_state(s)["set"])
        self.assertEqual(checks.stop_file_state(profiles.Settings())["path"], "")
        os.environ["O2G_GPU_GUARD"] = str(g)
        self.assertIn("from $O2G_GPU_GUARD", checks.check_settings(profiles.Settings())["gpu_guard"]["text"])


class TestRunSummary(Base):
    def test_frame_summary(self):
        from o2gapp import live
        f = self.root / "frames.csv"
        rows = ["frame,present_ns,gpu"] + [f"{i},{i * 10_000_000 + (5_000_000 if i == 50 else 0)},{i % 2}"
                                           for i in range(101)]
        f.write_text("\n".join(rows) + "\n")
        s = live.frame_summary(str(f))
        self.assertEqual(s["frames"], 101)
        self.assertAlmostEqual(s["avg_fps"], 100.0, places=1)
        self.assertEqual(s["max_ms"], 15.0)                         # the one late frame
        self.assertEqual([x["gpu"] for x in s["share"]], [0, 1])
        self.assertEqual(live.frame_summary(str(self.root / "none.csv")), {})
        (self.root / "bad.csv").write_text("a,b\n1,2\n")
        self.assertEqual(live.frame_summary(str(self.root / "bad.csv")), {})

    def test_summary_kept_in_record(self):
        from o2gapp import launcher, paths
        d = paths.runs_dir() / "20260101-000000-f"
        d.mkdir(parents=True)
        (d / "frames.csv").write_text("frame,present_ns,gpu\n0,0,0\n1,10000000,1\n2,20000000,0\n")
        (d / "log.txt").write_text(f"{launcher.GUARD_TAG}3\n{launcher.EXIT_TAG}0\n")
        launcher.write_record({"id": d.name, "dir": str(d), "pid": 0, "state": "ended", "started": 1.0,
                               "ended": 2.0, "exit_code": 0, "frames_csv": str(d / "frames.csv")})
        rec = launcher.list_runs()[0]
        self.assertEqual(rec["guard_rc"], 3)                        # an older record gets its guard rc too
        self.assertEqual(rec["frame_summary"]["frames"], 3)
        self.assertEqual(launcher.read_record(d)["frame_summary"]["frames"], 3)   # written back once


class TestSafety(Base):
    def test_steam_library_refused(self):
        from o2gapp import profiles, safety
        exe = self.root / "SteamLibrary/steamapps/common/G/G.exe"
        exe.parent.mkdir(parents=True)
        exe.write_bytes(b"")
        s = self.fake_build()
        errs = safety.check(profiles.Profile(name="G", exe=str(exe)), s, s.wine)
        self.assertTrue(any("Steam" in e for e in errs), errs)

    def test_steam_prefix_refused(self):
        from o2gapp import profiles, safety
        s = self.fake_build()
        exe = self.root / "games/G.exe"
        exe.parent.mkdir(parents=True)
        exe.write_bytes(b"")
        errs = safety.check(profiles.Profile(name="G", exe=str(exe), prefix="/x/steamapps/compatdata/1/pfx"), s, s.wine)
        self.assertTrue(any("prefix" in e for e in errs), errs)

    def test_anticheat_refused(self):
        from o2gapp import profiles, safety
        s = self.fake_build()
        for marker in ("EasyAntiCheat", "BattlEye", "start_protected_game.exe"):
            game = self.root / f"g-{marker}" / "bin"
            game.mkdir(parents=True)
            (game / "G.exe").write_bytes(b"")
            m = game.parent / marker
            (m.mkdir() if "." not in marker else m.write_bytes(b""))
            errs = safety.check(profiles.Profile(name="G", exe=str(game / "G.exe")), s, s.wine)
            self.assertTrue(any("Anti-cheat" in e for e in errs), (marker, errs))

    def test_clean_game_passes(self):
        from o2gapp import profiles, safety
        s = self.fake_build()
        exe = self.root / "games/Fine/Fine.exe"
        exe.parent.mkdir(parents=True)
        exe.write_bytes(b"")
        self.assertEqual(safety.check(profiles.Profile(name="Fine", exe=str(exe)), s, s.wine), [])

    def test_missing_build_and_files(self):
        from o2gapp import profiles, safety
        errs = safety.check(profiles.Profile(name="T", kind="test"), profiles.Settings(gamescope="/bin/true"), "")
        joined = " ".join(errs)
        self.assertIn("Wine", joined)
        self.assertIn("DXVK", joined)
        self.assertIn("d3d11smoke", joined)


@linux_only(LINUX_STARTS)
class TestPlan(Base):
    def test_test_kind_is_hidden_capped_and_timed(self):
        from o2gapp import launcher, profiles
        s = self.fake_build()
        p = profiles.Profile(id="smoke", name="Smoke", kind="test", test_fps=30)
        os.environ["DISPLAY"] = ":0"
        try:
            pl = launcher.plan(p, s)
        finally:
            os.environ.pop("DISPLAY", None)
        self.assertEqual(pl.errors, [])
        self.assertEqual(pl.argv[0], "sh")
        wrapped = next(l for l in pl.script.splitlines() if l.endswith("game.sh")).split()
        self.assertEqual(wrapped[:3], ["timeout", "-k", "5"])
        self.assertEqual(wrapped[wrapped.index("--backend") + 1], "headless")
        self.assertNotIn("DISPLAY", pl.env)
        self.assertNotIn("WAYLAND_DISPLAY", pl.env)
        self.assertIn("dxvk.maxFrameRate = 30", pl.env["DXVK_CONFIG"])
        self.assertTrue(pl.env["O2G_FRAMES_CSV"].endswith("/frames.csv"))
        self.assertIn("d3d11,dxgi=n", pl.env["WINEDLLOVERRIDES"])
        self.assertIn("./d3d11smoke.exe", pl.inner)
        self.assertIn(launcher.EXIT_TAG, pl.inner)

    def test_wine_off_uses_builtin_and_no_o2g(self):
        from o2gapp import launcher, profiles
        s = self.fake_build()
        exe = self.root / "games/G/G.exe"
        exe.parent.mkdir(parents=True)
        exe.write_bytes(b"")
        os.environ["O2G_AFR"] = "broadcast"      # leftovers from the caller must not leak in
        try:
            pl = launcher.plan(profiles.Profile(id="g", name="G", exe=str(exe), enabled=False), s)
        finally:
            os.environ.pop("O2G_AFR")
        self.assertEqual(pl.errors, [])
        self.assertFalse(any(k.startswith("O2G_") for k in pl.env))
        self.assertIn("d3d11,dxgi=b", pl.env["WINEDLLOVERRIDES"])
        self.assertNotIn("system32", pl.inner)           # off: our DLLs are not copied
        self.assertNotIn("gamescope", pl.script)         # not hidden

    def test_wine_on_copies_into_own_prefix(self):
        from o2gapp import launcher, paths, profiles
        s = self.fake_build()
        exe = self.root / "games/G/G.exe"
        exe.parent.mkdir(parents=True)
        exe.write_bytes(b"")
        pl = launcher.plan(profiles.Profile(id="g", name="G", exe=str(exe)), s)
        self.assertEqual(pl.prefix, str(paths.prefixes_dir() / "g"))
        self.assertIn(str(paths.prefixes_dir() / "g") + "/drive_c/windows/system32", pl.inner)
        self.assertEqual(pl.env["O2G_AFR"], "afr")

    def test_refused_plan_has_no_argv(self):
        from o2gapp import launcher, profiles
        pl = launcher.plan(profiles.Profile(id="x", name="X", kind="wine", exe="/nope.exe"), profiles.Settings())
        self.assertTrue(pl.errors)
        self.assertEqual(pl.argv, [])


@linux_only(LINUX_STARTS)
class TestRunner(Base):
    def test_start_wait_and_exit_tag(self):
        from o2gapp import launcher, profiles
        p = profiles.Profile(id="echo", name="Echo", kind="native", command="sh -c 'echo hi; exit 4'", enabled=False)
        r = launcher.Runner()
        rec = r.start(launcher.plan(p, profiles.Settings()), p)
        for _ in range(100):
            if not r.active():
                break
            time.sleep(0.05)
        rec = launcher.read_record(rec["dir"])
        self.assertEqual(rec["state"], "ended")
        self.assertEqual(rec["exit_code"], 4)
        self.assertIn("hi", (Path(rec["dir"]) / "log.txt").read_text(encoding="utf-8"))

    def test_stop_kills_only_its_own_group(self):
        from o2gapp import launcher, profiles
        bystander = subprocess.Popen(["sleep", "30"], start_new_session=True)
        try:
            p = profiles.Profile(id="sl", name="Sleep", kind="native", command="sh -c 'sleep 30 & sleep 30'", enabled=False)
            r = launcher.Runner()
            rec = r.start(launcher.plan(p, profiles.Settings()), p)
            time.sleep(0.3)
            self.assertTrue(r.stop(rec, grace=2))
            for _ in range(100):
                if not r.active():
                    break
                time.sleep(0.05)
            rec = launcher.read_record(rec["dir"])
            self.assertEqual(rec["state"], "stopped")
            self.assertEqual(launcher_group(rec["pid"]), [])  # the whole group is gone
            self.assertIsNone(bystander.poll())            # an unrelated process is untouched
        finally:
            bystander.kill()
            bystander.wait()

    def test_stop_reaches_term_ignoring_child_in_other_group(self):
        from o2gapp import launcher, profiles
        cmd = "sh -c 'trap \"\" TERM; setsid sh -c \"trap \\\"\\\" TERM; sleep 30\" & sleep 30'"
        p = profiles.Profile(id="stub", name="Stubborn", kind="native", command=cmd, enabled=False)
        r = launcher.Runner()
        rec = r.start(launcher.plan(p, profiles.Settings()), p)
        time.sleep(0.4)
        below = launcher.descendants(rec["pid"])
        self.assertGreaterEqual(len(below), 2)
        self.assertTrue(r.stop(rec, grace=0.5))
        for _ in range(100):
            if not r.active() and not any(launcher._proc_start(q) == s for q, s in below):
                break
            time.sleep(0.05)
        self.assertFalse([q for q, s in below if launcher._proc_start(q) == s])

    def test_prefix_sweep_uses_session_not_environ(self):
        from o2gapp import launcher, paths
        pfx = str(paths.prefixes_dir() / "p")
        exe = self.root / "winedevice.exe"
        exe.write_text("#!/bin/sh\nsleep 30\n")
        exe.chmod(0o755)
        lead = subprocess.Popen(["sh", "-c", f"{exe} & wait"], start_new_session=True)
        try:
            time.sleep(0.3)
            got = launcher.prefix_procs(pfx, launcher._proc_start(lead.pid), lead.pid)
            self.assertEqual(len(got), 1)                  # the .exe child in the run's session
            self.assertEqual(launcher.prefix_procs(pfx, 0, os.getsid(0)), [])   # other session: none
            self.assertEqual(launcher.prefix_procs("/elsewhere/p", 0, lead.pid), [])
        finally:
            os.killpg(lead.pid, 9)
            lead.wait()

    def test_list_runs_marks_dead_runs_ended(self):
        from o2gapp import launcher, paths
        d = paths.runs_dir() / "20260101-000000-old"
        d.mkdir(parents=True)
        (d / "log.txt").write_text(f"x\n{launcher.EXIT_TAG}0\n")
        launcher.write_record({"id": d.name, "dir": str(d), "pid": 999999, "pid_start": 1, "state": "running",
                               "started": 1.0, "exit_code": None})
        runs = launcher.list_runs()
        self.assertEqual(runs[0]["state"], "ended")
        self.assertEqual(runs[0]["exit_code"], 0)


@linux_only(LINUX_STARTS)
class TestGuard(Base):
    """The GPU guard around every run, with fake guard scripts (no GPU, no driver call)."""

    def guard(self, pre=0, post=0, slow_post=0):
        g = self.root / "guard.sh"
        g.write_text("#!/bin/sh\n"
                     f'echo "$1" >> "$2/guard.calls"\n'
                     f'[ "$1" = pre ] && exit {pre}\n'
                     f'[ "$1" = post ] && sleep {slow_post} && exit {post}\n'
                     "exit 64\n")
        g.chmod(0o755)
        return str(g)

    def run_native(self, s, cmd="sh -c 'echo hi; exit 4'", stop_after=None):
        from o2gapp import launcher, profiles
        p = profiles.Profile(id="n", name="N", kind="native", command=cmd, enabled=False)
        pl = launcher.plan(p, s)
        self.assertEqual(pl.errors, [])
        r = launcher.Runner()
        rec = r.start(pl, p)
        if stop_after is not None:
            time.sleep(stop_after)
            self.assertTrue(r.stop(rec, grace=0.5))
        for _ in range(200):
            if not r.active():
                break
            time.sleep(0.05)
        return launcher.read_record(rec["dir"])

    def test_guard_wraps_the_run(self):
        from o2gapp import profiles
        rec = self.run_native(profiles.Settings(gpu_guard=self.guard()))
        self.assertEqual(rec["exit_code"], 4)
        self.assertEqual((rec["guard_pre_rc"], rec["guard_rc"]), (0, 0))
        self.assertEqual((Path(rec["dir"]) / "guard.calls").read_text(encoding="utf-8").split(), ["pre", "post"])
        self.assertTrue((Path(rec["dir"]) / "game.sh").is_file())

    def test_pre_refusal_starts_nothing(self):
        from o2gapp import launcher, profiles
        rec = self.run_native(profiles.Settings(gpu_guard=self.guard(pre=1)), cmd="sh -c 'touch ran'")
        self.assertEqual(rec["state"], "refused")
        self.assertEqual(rec["exit_code"], launcher.REFUSED_EXIT)
        self.assertFalse((Path(rec["dir"]) / "ran").exists())
        self.assertEqual((Path(rec["dir"]) / "guard.calls").read_text(encoding="utf-8").split(), ["pre"])

    def test_post_stop_rc_is_recorded(self):
        from o2gapp import profiles
        rec = self.run_native(profiles.Settings(gpu_guard=self.guard(post=3)), cmd="true")
        self.assertEqual(rec["exit_code"], 0)
        self.assertEqual(rec["guard_rc"], 3)
        self.assertIn("STOP all GPU work", (Path(rec["dir"]) / "log.txt").read_text(encoding="utf-8"))

    def test_user_stop_still_runs_post(self):
        from o2gapp import profiles
        rec = self.run_native(profiles.Settings(gpu_guard=self.guard(post=2, slow_post=1)),
                              cmd="sh -c 'sleep 30'", stop_after=0.4)
        self.assertEqual(rec["state"], "stopped")
        self.assertEqual(rec["guard_rc"], 2)       # post ran after the stop, past the 0.5 s grace

    def test_env_guard_none_and_missing(self):
        from o2gapp import launcher, profiles
        os.environ["O2G_GPU_GUARD"] = self.guard()
        self.assertEqual(launcher.guard_for(profiles.Settings()), os.environ["O2G_GPU_GUARD"])
        self.assertEqual(launcher.guard_for(profiles.Settings(gpu_guard="none")), "")
        os.environ["O2G_GPU_GUARD"] = "none"
        self.assertEqual(launcher.guard_for(profiles.Settings()), "")
        p = profiles.Profile(id="n", name="N", kind="native", command="true", enabled=False)
        pl = launcher.plan(p, profiles.Settings(gpu_guard=str(self.root / "missing.sh")))
        self.assertTrue(any("GPU guard" in e for e in pl.errors))

    def test_stop_file_blocks_plan_and_script(self):
        from o2gapp import launcher, profiles
        g = self.root / "testing/tools/guard.sh"
        g.parent.mkdir(parents=True)
        g.write_text("#!/bin/sh\nexit 0\n")
        g.chmod(0o755)
        stopf = self.root / "testing/GPU_STOP"
        s = profiles.Settings(gpu_guard=str(g))
        p = profiles.Profile(id="n", name="N", kind="native", command="sh -c 'touch ran'", enabled=False)
        stopf.write_text("x")
        self.assertTrue(any("GPU_STOP" in e for e in launcher.plan(p, s).errors))
        stopf.unlink()
        pl = launcher.plan(p, s)
        self.assertEqual(pl.errors, [])
        stopf.write_text("x")                     # appears after planning: run.sh still refuses
        r = launcher.Runner()
        rec = r.start(pl, p)
        for _ in range(100):
            if not r.active():
                break
            time.sleep(0.05)
        rec = launcher.read_record(rec["dir"])
        self.assertEqual(rec["state"], "refused")
        self.assertIn("GPU_STOP", rec["refused"])
        self.assertFalse((Path(rec["dir"]) / "ran").exists())
        os.environ["O2G_GPU_STOP_FILE"] = str(self.root / "elsewhere")
        try:
            self.assertEqual(launcher.stop_file_for(str(g)), str(self.root / "elsewhere"))
        finally:
            os.environ.pop("O2G_GPU_STOP_FILE")

    def test_test_runs_keep_a_gap(self):
        from o2gapp import launcher, paths, profiles
        d = paths.runs_dir() / "20260101-000000-prev"
        d.mkdir(parents=True)
        launcher.write_record({"id": d.name, "dir": str(d), "pid": 0, "state": "ended",
                               "started": time.time() - 30, "ended": time.time() - 3, "exit_code": 0})
        s = self.fake_build()
        pl = launcher.plan(profiles.Profile(id="smoke", name="Smoke", kind="test"), s)
        self.assertTrue(any("idle between" in e for e in pl.errors))
        pl = launcher.plan(profiles.Profile(id="smoke", name="Smoke", kind="test"), s, now=time.time() + 20)
        self.assertFalse(any("idle between" in e for e in pl.errors))


class TestGpuState(Base):
    """GPU states for the Live page, with a fake NVML (no driver call)."""

    def setUp(self):
        super().setUp()
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        from fakegpu import FakeNvml
        FakeNvml.mode, FakeNvml.opened = "ok", 0
        FakeNvml._gate.clear()
        self.Fake = FakeNvml
        self.samples = []

    def tearDown(self):
        self.Fake.release()
        super().tearDown()

    def test_no_sample_reaches_a_receiver_after_stop(self):
        from o2gapp import live

        def gone(rows):                       # what a deleted backend's signal does
            raise RuntimeError("Signal source has been deleted")
        s = live.GpuSampler(gone, nvml_factory=self.Fake)
        with self.assertRaises(RuntimeError):
            s._emit([{"index": 0}])
        s.stop()
        s._emit([{"index": 0}])               # stopped: dropped, nothing raised
        got = []
        s2 = live.GpuSampler(got.append, nvml_factory=self.Fake)
        s2.stop()
        s2._emit([{"index": 0}])
        self.assertEqual(got, [])

    def test_stop_waits_for_a_sample_being_handed_over(self):
        """The sampler thread checks "stopped?" and then hands the rows over; stop() in between used to return
        at once and the test deleted the backend under the emit (a segfault). stop() now waits for it."""
        import threading
        from o2gapp import live
        inside, release, log = threading.Event(), threading.Event(), []

        def slow(rows):
            inside.set()
            release.wait(5)
            log.append("emit done")
        s = live.GpuSampler(slow, nvml_factory=self.Fake)
        t = threading.Thread(target=s._emit, args=([{"index": 0}],))
        t.start()
        self.assertTrue(inside.wait(5))
        stopper = threading.Thread(target=lambda: (s.stop(), log.append("stop returned")))
        stopper.start()
        stopper.join(0.2)
        self.assertTrue(stopper.is_alive())           # still waiting for the hand-over
        release.set()
        stopper.join(5)
        t.join(5)
        self.assertEqual(log, ["emit done", "stop returned"])
        s._emit([{"index": 0}])                       # after stop: never called
        self.assertEqual(log, ["emit done", "stop returned"])

    def sampler(self, stop_file=""):
        from o2gapp import live
        s = live.GpuSampler(self.samples.append, interval=0.05, stop_file=lambda: stop_file,
                            nvml_factory=self.Fake)
        s.start()
        self.addCleanup(s.stop)
        return s

    def wait(self, cond, t=3.0):
        t0 = time.time()
        while time.time() - t0 < t and not cond():
            time.sleep(0.02)
        return cond()

    def test_health_rules(self):
        from o2gapp.live import gpu_health
        self.assertEqual(gpu_health(False, None, "", 2, set())[0], "ok")
        self.assertEqual(gpu_health(True, 99, "x", 0, {1})[0], "stop")      # stop file wins
        self.assertEqual(gpu_health(False, 9.0, "", 2, set())[0], "down")   # stalled call
        self.assertEqual(gpu_health(False, 1.0, "", 2, set())[0], "ok")     # slow, not stalled
        self.assertIn("GPU1", gpu_health(False, None, "", 2, {1})[1])
        self.assertEqual(gpu_health(False, None, "", 1, set())[0], "down")  # one of two visible
        self.assertEqual(gpu_health(False, None, "No NVIDIA GPU data", 0, set())[0], "nodata")

    def test_ok_and_nvml_off_the_ui_thread(self):
        from o2gapp import live
        live.GpuSampler(self.samples.append, nvml_factory=self.Fake)
        self.assertEqual(self.Fake.opened, 0)          # the constructor makes no NVML call
        s = self.sampler()
        self.assertTrue(self.wait(lambda: self.samples and len(self.samples[-1]) == 2))
        self.assertEqual(s.health()[0], "ok")

    def test_stop_file_pauses_all_nvml_calls(self):
        stopf = self.root / "GPU_STOP"
        stopf.write_text("x")
        s = self.sampler(str(stopf))
        time.sleep(0.3)
        self.assertEqual(self.Fake.opened, 0)          # NVML never opened while the file exists
        self.assertEqual(s.health()[0], "stop")
        stopf.unlink()
        self.assertTrue(self.wait(lambda: self.samples and len(self.samples[-1]) == 2))
        self.assertEqual(s.health()[0], "ok")

    def test_failing_gpu_is_down_and_kept_on_screen(self):
        self.Fake.mode = "down"
        s = self.sampler()
        self.assertTrue(self.wait(lambda: s.failed == {1}))
        self.assertEqual(s.health()[0], "down")
        self.assertTrue(self.samples[-1][1].get("down"))

    def test_stalled_call_is_down(self):
        from o2gapp import live
        self.Fake.mode = "stall"
        s = self.sampler()
        self.assertTrue(self.wait(lambda: s.busy_for() is not None))
        st, text = s.health(now=time.monotonic() + live.STALL_S + 1)
        self.assertEqual(st, "down")
        self.assertIn("GPU1", text)
        self.assertEqual(len(self.samples[0]), 2)        # cards were shown before the stall

    def test_only_one_gpu_visible(self):
        self.Fake.mode = "one"
        s = self.sampler()
        self.assertTrue(self.wait(lambda: len(s.static) == 1))
        self.assertEqual(s.health()[0], "down")


class TestGpuNvmlPolicy(Base):
    """docs/nvml-policy.md for the Live page: the sampler with the bench's real NVML wrapper (o2gbench.nvml)
    on the fake NVML library (core/link/tests/fake_nvml.cpp, compiled here) and the made-up sysfs. By
    default no NVML call reaches GPU1; asked for, at most one sample per interval; a shorter interval is
    refused before NVML loads. The real libnvidia-ml is never loaded ($O2G_NVML_LIBRARY names the fake)."""
    GPU0, GPU1 = "0000:01:00.0", "0000:07:00.0"

    @classmethod
    def setUpClass(cls):
        sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "bench" / "tests"))
        import fake_nvml_lib
        cls._tmpc = tempfile.TemporaryDirectory()
        path, why = fake_nvml_lib.build(cls._tmpc.name)
        if not path:
            raise unittest.SkipTest(f"fake NVML not built: {why}")
        cls.fake_path, cls.fake = path, fake_nvml_lib.FakeNvmlLib(path)

    @classmethod
    def tearDownClass(cls):
        cls._tmpc.cleanup()

    def setUp(self):
        super().setUp()
        self._lib = os.environ.get("O2G_NVML_LIBRARY")
        os.environ["O2G_NVML_LIBRARY"] = self.fake_path
        self.fake.reset()
        self.fake.add(self.GPU0, 5, 16)
        self.fake.add(self.GPU1, 4, 4)
        self.samples = []

    def tearDown(self):
        if self._lib is None:
            os.environ.pop("O2G_NVML_LIBRARY", None)
        else:
            os.environ["O2G_NVML_LIBRARY"] = self._lib
        super().tearDown()

    def run_sampler(self, seconds=0.5, **kw):
        from o2gapp import live
        from o2gbench import nvml as bench_nvml
        self.assertIs(live.Nvml, bench_nvml.Nvml)          # the real wrapper, no stand-in
        s = live.GpuSampler(self.samples.append, interval=0.05, stop_file=lambda: "", **kw)
        s.start()
        time.sleep(seconds)
        s.stop()
        s._t.join(5)
        return s

    def test_counted_calls_reach_the_diagnostics_bundle(self):
        from o2gapp import diagnostics
        s = self.run_sampler()
        calls = s.nvml_calls()
        self.assertEqual(calls["1"], 0)                      # the wrapper's own count agrees with the fake library
        self.assertEqual(self.fake.calls(self.GPU1), 0)
        self.assertGreater(calls["0"], 10)
        out = diagnostics.make(self.root / "diag", zip_it=False, home=self.root / "h", user="", host="",
                               sampling={"nvml_calls": calls, "gpu1_nvml_ms": s.gpu1_nvml_ms})
        text = (out / "gpu-sampling.txt").read_text(encoding="utf-8")
        self.assertIn(f"GPU0 {calls['0']}, GPU1 0; not tied to a GPU: {calls['system']}", text)
        self.assertIn("GPU1 NVML sampling: off", text)

    def test_default_never_asks_gpu1(self):
        s = self.run_sampler()
        self.assertEqual(self.fake.calls(self.GPU1), 0)     # no handle, no query reached GPU1
        self.assertGreater(self.fake.calls(self.GPU0), 10)
        self.assertEqual(self.fake.init_calls(), 1)
        self.assertEqual(s.health()[0], "ok")
        g0, g1 = self.samples[-1]
        self.assertTrue(g0["nvml"])
        self.assertEqual(g0["util_pct"], 40)
        self.assertFalse(g1["nvml"])
        self.assertIs(g1["polled"], False)                           # listed, never read
        self.assertEqual((g1["util_pct"], g1["mem_used_mib"], g1["vram_total_mib"]), (-1, -1, 0))
        self.assertEqual((g1["pcie_gen"], g1["pcie_width"]), (-1, -1))
        self.assertEqual((g1["max_gen"], g1["max_width"]), (0, 0))
        self.assertEqual(g1["pci"], self.GPU1)

    def test_no_file_of_gpu1_is_read_while_sampling(self):
        from o2gapp import live
        from test_gpu1_vm import touches_gpu1, watch_files
        s = live.GpuSampler(self.samples.append, interval=0.05, stop_file=lambda: "")
        s.start()
        try:
            end = time.monotonic() + 5
            while time.monotonic() < end and not [b for b in self.samples if len(b) == 2 and "util_pct" in b[0]]:
                time.sleep(0.02)
            n = len(self.samples)
            with watch_files() as seen:
                time.sleep(0.5)                                    # about ten rounds
            self.assertGreater(len(self.samples), n + 3)
            self.assertEqual([p for p in seen if touches_gpu1(p)], [])
            self.assertTrue(seen)                                  # the control: GPU0's files are read
        finally:
            s.stop()
            s._t.join(5)

    def test_gpu1_link_only_when_asked(self):
        self.run_sampler(gpu1_poll=True)                           # $O2G_GPU1_SYSFS=1
        g1 = self.samples[-1][1]
        self.assertIs(g1["polled"], True)
        self.assertEqual((g1["pcie_gen"], g1["pcie_width"]), (1, 4))   # the port above GPU1 (made-up sysfs)
        self.assertEqual((g1["max_gen"], g1["max_width"]), (4, 4))
        self.assertEqual(self.fake.calls(self.GPU1), 0)

    def test_marker_removed_two_gpu_mode_returns(self):
        """GPU1_IN_VM (or GPU1_VM_ONLY) deleted: launches are allowed again, the sampler lists both cards,
        the state is ok (no banner), GPU1 is still not read and gets no NVML call."""
        from o2gapp import checks, launcher, live, profiles
        from test_gpu1_vm import touches_gpu1, watch_files
        vm = self.root / "testing" / "GPU1_VM_ONLY"
        vm.parent.mkdir(parents=True, exist_ok=True)
        vm.write_text("x")
        os.environ["O2G_GPU1_IN_VM_FILE"] = str(vm.parent / "GPU1_IN_VM")
        s_ = self.fake_build()
        p = profiles.Profile(id="n", name="N", kind="native", command="true", enabled=False)
        self.assertTrue([e for e in launcher.plan(p, s_).errors if "virtual machine" in e])
        sm = live.GpuSampler(self.samples.append, interval=0.05, stop_file=lambda: "",
                             vm_file=lambda: launcher.vm_file_set(""))

        def wait(cond):
            end = time.monotonic() + 5
            while time.monotonic() < end and not cond():
                time.sleep(0.02)
            return cond()
        sm.start()
        try:
            self.assertTrue(wait(lambda: self.samples and len(self.samples[-1]) == 1 and "pcie_gen" in self.samples[-1][0]))
            self.assertEqual(sm.health()[0], "vm")
            vm.unlink()
            self.assertTrue(wait(lambda: len(self.samples[-1]) == 2))
            self.assertTrue(wait(lambda: sm.health()[0] == "ok"))
            self.assertFalse(checks.gpu1_vm_state(profiles.Settings())["set"])
            self.assertFalse([e for e in launcher.plan(p, s_).errors if "virtual machine" in e])
            with watch_files() as seen:
                time.sleep(0.3)
            self.assertEqual([x for x in seen if touches_gpu1(x)], [])
            g1 = self.samples[-1][1]
            self.assertEqual((g1["pci"], g1["polled"]), (self.GPU1, False))
            self.assertEqual(self.fake.calls(self.GPU1), 0)
        finally:
            sm.stop()
            sm._t.join(5)

    def test_gpu1_when_asked_once_per_interval(self):
        self.run_sampler(gpu1_nvml_ms=5000)
        # handle, name and memory when the cards are set up, then one sample (utilisation, memory, power,
        # clock, temperature) in the first 5 s; GPU0 every 50 ms
        self.assertEqual(self.fake.calls(self.GPU1), 1 + 2 + 5)
        self.assertGreater(self.fake.calls(self.GPU0), 20)
        self.assertTrue(self.samples[-1][1]["nvml"])
        self.assertEqual(self.samples[-1][1]["util_pct"], 40)          # the last reading, shown in between

    def test_short_interval_refused(self):
        from o2gapp import live
        for ms in (1000, 4999, -1):
            with self.assertRaises(ValueError):
                live.GpuSampler(self.samples.append, gpu1_nvml_ms=ms)
        self.assertEqual(self.fake.init_calls(), 0)


class TestFrames(Base):
    def test_tail_and_stats(self):
        from o2gapp import live
        f = self.root / "frames.csv"
        rows = ["frame,present_ns,gpu,present_call_ns"]
        t = 1_000_000_000
        for i in range(300):                       # 60 fps, 2:3 split pattern
            rows.append(f"{i},{t},{[0, 1, 0, 1, 1][i % 5]},{t}")
            t += 16_666_667
        text = "\n".join(rows) + "\n"
        f.write_text(text[:5000])                  # first part, cut mid-line
        tail = live.FramesTail(str(f))
        n1 = tail.poll()
        with open(f, "a") as fh:
            fh.write(text[5000:])
        n2 = tail.poll()
        self.assertEqual(n1 + n2, 300)
        st = tail.stats()
        self.assertAlmostEqual(st["fps"], 60.0, delta=0.5)
        self.assertAlmostEqual(st["avg_ms"], 16.667, delta=0.01)
        shares = {s["gpu"]: round(s["pct"]) for s in st["share"]}
        self.assertEqual(shares, {0: 40, 1: 60})
        self.assertEqual(len(st["graph"]), 240)

    def test_missing_or_foreign_file(self):
        from o2gapp import live
        self.assertEqual(live.FramesTail(str(self.root / "none.csv")).poll(), 0)
        f = self.root / "other.csv"
        f.write_text("a,b\n1,2\n")
        t = live.FramesTail(str(f))
        t.poll()
        self.assertFalse(t.stats()["has_frames"])


class TestDryRun(Base):
    """The Games page dry run: the exact launch, nothing started, nothing written."""

    def files_under(self, d):
        return sorted(str(x.relative_to(d)) for x in Path(d).rglob("*"))

    @linux_only(LINUX_STARTS)
    def test_shows_scripts_and_writes_nothing(self):
        from o2gapp import launcher, paths, profiles
        s = self.fake_build()
        p = profiles.Profile(id="t", name="T", kind="test")
        before = self.files_under(self.root)
        d = launcher.dry_run(p, s)
        self.assertEqual(self.files_under(self.root), before)
        self.assertTrue(d["ok"], d["errors"])
        self.assertEqual(d["argv"], ["sh", f"{launcher.RUN_FOLDER}/run.sh"])
        self.assertEqual(d["command"], f"sh {launcher.RUN_FOLDER}/run.sh")     # quoted as the real path is
        self.assertIn("--backend headless", d["run_sh"])
        self.assertIn("d3d11smoke.exe", d["game_sh"])
        self.assertNotIn(str(paths.runs_dir()), d["run_sh"] + d["game_sh"] + str(d["env"]))
        env = {r["k"]: r["v"] for r in d["env"]}
        self.assertEqual(env["O2G_FRAMES_CSV"], f"{launcher.RUN_FOLDER}/frames.csv")
        self.assertIn("run.sh", d["files"])

    @linux_only(LINUX_STARTS)
    def test_refused_launch_still_shows_what_it_would_run(self):
        from o2gapp import launcher, profiles
        stop = self.root / "GPU_STOP"
        stop.write_text("x")
        os.environ["O2G_GPU_STOP_FILE"] = str(stop)
        g = self.root / "g.sh"
        g.write_text("#!/bin/sh\nexit 0\n")
        g.chmod(0o755)
        s = self.fake_build()
        s.gpu_guard = str(g)
        d = launcher.dry_run(profiles.Profile(id="t", name="T", kind="test"), s)
        self.assertFalse(d["ok"])
        self.assertTrue(any("GPU_STOP" in e for e in d["errors"]))
        self.assertIn(f"{g} pre", d["run_sh"])
        txt = launcher.dry_run_text(d)
        self.assertIn("refused now", txt)
        self.assertIn("## run.sh", txt)

    def test_hidden_run_lists_removed_variables(self):
        from o2gapp import launcher, profiles
        os.environ["WAYLAND_DISPLAY"] = os.environ.get("WAYLAND_DISPLAY", "wayland-test")
        p = profiles.Profile(id="n", name="N", kind="native", command="true", hidden=True, enabled=False)
        d = launcher.dry_run(p, self.fake_build())
        self.assertIn("WAYLAND_DISPLAY", d["removed"])

    def test_unbuildable_profile(self):
        from o2gapp import launcher, profiles
        p = profiles.Profile(id="n", name="N", kind="native", command="'open", enabled=False)
        d = launcher.dry_run(p, profiles.Settings())
        self.assertFalse(d["ok"])
        self.assertTrue(d["errors"])
        self.assertEqual(d["command"], "")
        self.assertNotIn("## run.sh", launcher.dry_run_text(d))

    @linux_only(LINUX_STARTS)
    def test_cli(self):
        from o2gapp import main, profiles
        p = profiles.Profile(name="Cli", kind="native", command="true", enabled=False)
        self.assertEqual(profiles.save_profile(p), [])
        import contextlib
        import io
        import json
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = main.main(["dry-run", p.id, "--json"])
        self.assertEqual(rc, 0)
        self.assertTrue(json.loads(buf.getvalue())["ok"])
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(main.main(["dry-run", "no-such-profile"]), 2)


class TestFieldProblems(Base):
    """Inline editor messages: every problem names the field that shows it."""

    def test_profile_problems_have_fields(self):
        from o2gapp import profiles
        p = profiles.Profile(name=" ", kind="wine", exe="", args="'x", split="0:9", pacer_hz=5000)
        keys = {k for k, _ in profiles.problems(p)}
        self.assertEqual(keys, {"name", "exe", "args", "split", "pacer_hz"})
        self.assertEqual(profiles.validate(p), [m for _, m in profiles.problems(p)])

    def test_path_checks_per_field(self):
        from o2gapp import profiles, safety
        s = self.fake_build()
        p = profiles.Profile(name="W", kind="wine", exe=str(self.root / "missing.exe"),
                             prefix=str(self.root / "steamapps/pfx"), wine=str(self.root / "nowine"))
        got = dict(safety.check_fields(p, s, p.wine))
        self.assertIn("missing.exe", got["exe"])
        self.assertIn("Steam", got["prefix"])
        self.assertIn("nowine", got["wine"])
        self.assertEqual(safety.check(p, s, p.wine), [m for _, m in safety.check_fields(p, s, p.wine)])

    def test_settings_problems_and_native_workdir(self):
        from o2gapp import profiles, safety
        t = profiles.Profile(name="T", kind="test")
        self.assertEqual({k for k, _ in safety.check_fields(t, profiles.Settings(gamescope="/bin/true"), "")},
                         {"settings"})
        n = profiles.Profile(name="N", kind="native", command="true", workdir=str(self.root / "nope"))
        self.assertEqual([k for k, _ in safety.check_fields(n, profiles.Settings(), "")], ["workdir"])
        n.workdir = str(self.root)
        self.assertEqual(safety.check_fields(n, profiles.Settings(), ""), [])

    def test_empty_exe_reported_once(self):
        from o2gapp import launcher, profiles
        p = profiles.Profile(name="W", kind="wine", exe="")
        errs = launcher.plan(p, self.fake_build()).errors
        self.assertEqual(sum("exe" in e or "game file" in e for e in errs), 1)


class TestDoctor(Base):
    """Health check on a synthetic sysfs tree: files only, no GPU, no NVML."""

    def sysfs(self, devs):
        """devs: [(pci, class, vendor, driver or "")] -> a fake /sys/bus/pci/devices."""
        root = self.root / "sys"
        for pci, cls, vendor, drv in devs:
            d = root / pci
            d.mkdir(parents=True)
            (d / "class").write_text(cls + "\n")
            (d / "vendor").write_text(vendor + "\n")
            if drv:
                (self.root / "drv" / drv).mkdir(parents=True, exist_ok=True)
                (d / "driver").symlink_to(self.root / "drv" / drv)
        return str(root)

    def by_id(self, rows):
        return {r["id"]: r for r in rows}

    def test_two_gpus_and_all_set_is_ready(self):
        from o2gapp import doctor
        sp = self.sysfs([("0000:01:00.0", "0x030000", "0x10de", "nvidia"),
                         ("0000:07:00.0", "0x030200", "0x10de", "nvidia"),
                         ("0000:00:1f.3", "0x040300", "0x8086", "snd")])
        g = self.root / "guard.sh"
        g.write_text("#!/bin/sh\nexit 0\n")
        g.chmod(0o755)
        s = self.fake_build()
        s.gpu_guard = str(g)
        Path(s.wine).chmod(0o755)
        rows = doctor.run(s, sys_pci=sp, free_bytes=50 << 30)
        import importlib.util
        if importlib.util.find_spec("PySide6") is None:          # a Python without Qt (O2G_REQUIRE_QT=0): its row warns
            rows = [x for x in rows if x["id"] != "pyside6"]
        r = self.by_id(rows)
        self.assertEqual(r["gpus"]["state"], "ok")
        self.assertIn("0000:07:00.0 NVIDIA (nvidia)", r["gpus"]["text"])
        self.assertEqual(r["gpu_stop"]["state"], "ok")
        self.assertEqual(r["disk"]["state"], "ok")
        self.assertNotIn("gpu_driver", r)
        self.assertEqual(doctor.summary(rows)[0], "ok", doctor.text(rows))
        self.assertTrue(all(x["fix"] == "" for x in rows if x["state"] in ("ok", "info")))

    def test_failures_each_say_what_to_do(self):
        from o2gapp import doctor, profiles
        sp = self.sysfs([("0000:01:00.0", "0x030000", "0x10de", "")])
        stop = self.root / "GPU_STOP"
        stop.write_text("x")
        os.environ["O2G_GPU_STOP_FILE"] = str(stop)
        os.environ["O2G_GPU_GUARD"] = str(self.root / "missing-guard.sh")
        s = profiles.Settings(dxvk_dlls=str(self.root / "nodlls"), wine=str(self.root / "nowine"),
                              gamescope=str(self.root / "nogs"))
        rows = doctor.run(s, sys_pci=sp, free_bytes=100 << 20)
        r = self.by_id(rows)
        for k in ("gpu_stop", "dxvk_dlls", "wine", "gpu_guard", "disk"):
            self.assertEqual(r[k]["state"], "error", k)
            self.assertTrue(r[k]["fix"], k)
        self.assertEqual(r["gpus"]["state"], "warn")                 # one card: a hint, not a fault
        self.assertTrue(r["gpus"]["fix"])
        self.assertEqual(r["gpu_driver"]["state"], "warn")
        self.assertEqual(r["gamescope"]["state"], "warn")
        state, text = doctor.summary(rows)
        self.assertEqual(state, "error")
        self.assertIn("5 problems", text)
        self.assertIn("what to do:", doctor.text(rows))

    def test_no_sysfs_and_low_disk_warning(self):
        from o2gapp import doctor, profiles
        rows = doctor.run(profiles.Settings(), sys_pci=str(self.root / "none"), free_bytes=1 << 30)
        r = self.by_id(rows)
        self.assertEqual(r["gpus"]["state"], "error")
        self.assertEqual(r["disk"]["state"], "warn")
        self.assertEqual(doctor.display_gpus(str(self.root / "none")), [])

    def test_reads_no_device_files(self):
        """Only class, vendor and the driver link are opened: a config or link file is never read."""
        from o2gapp import doctor
        sp = self.sysfs([("0000:01:00.0", "0x030000", "0x10de", "nvidia")])
        bad = Path(sp) / "0000:01:00.0"
        for name in ("config", "current_link_speed", "resource0"):
            (bad / name).mkdir()                    # reading any of these as a file would fail loudly
        self.assertEqual(len(doctor.display_gpus(sp)), 1)

    def test_cli_json(self):
        import contextlib
        import io
        import json
        from o2gapp import main
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            rc = main.main(["doctor", "--json"])
        d = json.loads(buf.getvalue())
        self.assertEqual(rc, 1 if d["state"] == "error" else 0)
        self.assertIn("gpus", [c["id"] for c in d["checks"]])


def without_fixed_text(text):
    """text with every fixed part of the app's messages (strings.py) blanked out: what is left came from data."""
    from o2gapp.strings import MESSAGES
    parts = {c for v in MESSAGES.values() for c in re.split(r"\{[^}]*\}", v) if len(c.strip()) >= 4}
    for c in sorted(parts, key=len, reverse=True):
        text = text.replace(c, "\n")
    return text


@linux_only("report.Scrubber does not know Windows paths yet; the leak check refuses instead "
            "(docs/app-windows.md)")
class TestReport(Base):
    """Run reports from synthetic run folders: honest gaps, no personal paths."""

    def make_run(self, name="20260101-120000-demo", enabled=True, frames=True, guard_rc=0, pacer=True,
                 kind="wine", refused=""):
        from o2gapp import launcher, paths
        d = paths.runs_dir() / name
        d.mkdir(parents=True)
        home = str(Path.home())
        csv = d / "frames.csv"
        if frames:
            t, rows = 1_000_000_000, ["frame,present_ns,gpu"]
            for i in range(300):
                t += 16_666_667 if i % 50 else 25_000_000
                rows.append(f"{i},{t},{[0, 0, 1, 1, 1][i % 5]}")
            csv.write_text("\n".join(rows) + "\n")
        env = {"O2G_AFR": "afr", "O2G_SPLIT": "2:3", "O2G_CROSS": "link", "O2G_PACER": "tick",
               "O2G_PACER_HZ": "60", "DXVK_CONFIG": "dxgi.maxFrameLatency = 2", "O2G_FRAMES_CSV": str(csv),
               "WINEPREFIX": f"{home}/.local/share/open2gpu/prefixes/demo",
               "DXVK_LOG_PATH": str(d)} if enabled else {"WINEPREFIX": f"{home}/Games/My Prefix"}
        (d / "env.txt").write_text("".join(f"{k}={v}\n" for k, v in env.items()))
        log = [f"open2gpu: guard pre rc=0", f"running {home}/Games/Demo Game/Demo.exe on {self.host}"]
        if pacer:
            log.append("O2G: pacer tick at 60 Hz: 12 of 300 presents held, avg 1.2 ms, max 4.0 ms")
        log += ["open2gpu: exit=0", f"open2gpu: guard rc={guard_rc}"]
        (d / "log.txt").write_text("\n".join(log) + "\n")
        (d / "guard.pre.txt").write_text("serial 1234\n")
        rec = {"id": name, "dir": str(d), "profile_id": "demo", "profile_name": "Demo Game", "kind": kind,
               "enabled": enabled, "split": "2:3", "hidden": False, "frames_csv": str(csv) if frames else "",
               "guard": "/opt/guard.sh", "started": 1_700_000_000.0, "ended": 1_700_000_065.0,
               "exit_code": 0, "state": "refused" if refused else "ended", "stopped_by_user": False}
        if refused:
            rec["refused"] = refused
        launcher.write_record(rec)
        launcher._guard_fields(rec)
        launcher.write_record(rec)
        return d

    def setUp(self):
        super().setUp()
        import socket
        self.host = socket.gethostname()

    def assert_private(self, text):
        import getpass
        self.assertNotIn(str(Path.home()), text)
        self.assertNotIn(str(self.root), text)
        # The user or host name may be an ordinary word that the report's own wording uses (a CI user
        # is called "runner", and the report says "the bench runner"): look for it outside that wording.
        data = without_fixed_text(text)
        user = getpass.getuser()
        if len(user) > 2:
            self.assertNotRegex(data, rf"\b{re.escape(user)}\b")
        if len(self.host) > 2:
            self.assertNotRegex(data, rf"\b{re.escape(self.host)}\b")

    def test_user_named_like_a_word_of_the_report(self):
        """A user called "runner" (as on CI) is still found in data, and the report's wording does not trip it."""
        for k in ("USER", "LOGNAME"):
            old = os.environ.get(k)
            self.addCleanup(lambda k=k, old=old: os.environ.pop(k, None) if old is None
                            else os.environ.__setitem__(k, old))
            os.environ[k] = "runner"
        from o2gapp import report
        d = self.make_run()
        text = report.build(d)
        self.assertIn("bench runner", text)                 # the report's own wording stays as it is
        self.assertNotRegex(without_fixed_text(text), r"\brunner\b")
        self.assertRegex(without_fixed_text("profile of runner"), r"\brunner\b")   # data is still checked

    def test_full_run(self):
        from o2gapp import report
        d = self.make_run()
        text = report.build(d)
        self.assert_private(text)
        self.assertIn("| Split (GPU0 : GPU1) | 2:3 |", text)
        self.assertIn("| Pacer | tick at 60 Hz |", text)
        self.assertIn("12 of 300 presents held", text)
        self.assertIn("pre rc 0, post rc 0", text)
        self.assertIn("GPU0 40 % / GPU1 60 %", text)
        self.assertIn("| Frames | 300 |", text)
        self.assertIn(f"O2G_FRAMES_CSV={report.RUN_FOLDER}/frames.csv", text)
        self.assertRegex(text, r"WINEPREFIX=demo #[0-9a-f]{8}")
        self.assertIn("GPU load, VRAM used", text)          # honest: the app keeps no GPU samples per run
        self.assertIn("not measured", text)
        self.assertIn("`guard.pre.txt`", text)
        self.assertNotIn("serial 1234", text)                # guard files are listed, not copied
        self.assertIn("| Duration | 1:05 (m:ss) |", text)

    def test_off_run_and_no_frames_say_not_measured(self):
        from o2gapp import report
        d = self.make_run(enabled=False, frames=False, pacer=False)
        text = report.build(d)
        self.assert_private(text)
        self.assertIn("| Two-GPU rendering | off |", text)
        self.assertIn("not measured (Open2GPU was off for this run)", text)
        self.assertIn("Pacer result: not measured", text)
        self.assertRegex(text, r"WINEPREFIX=My Prefix #[0-9a-f]{8}")

    def test_guard_stop_and_refusal_are_reported(self):
        from o2gapp import report
        d = self.make_run(guard_rc=3, refused=f"GPU_STOP is set ({Path.home()}/x/GPU_STOP)")
        text = report.build(d)
        self.assert_private(text)
        self.assertIn("post rc 3 (STOP", text)
        self.assertRegex(text, r"\| Refused \| GPU_STOP is set \(GPU_STOP #[0-9a-f]{8}\) \|")

    def test_scrubber_rules(self):
        from o2gapp import report
        sc = report.Scrubber("/r/run1", home="/home/someone", user="someone", host="box-17")
        self.assertEqual(sc.path("/r/run1/frames.csv"), "<run folder>/frames.csv")
        self.assertEqual(sc.value("/a b/c d.exe"), f"c d.exe #{report.short_hash('/a b/c d.exe')}")
        self.assertEqual(sc.text("GPU0 : GPU1 / 2:3"), "GPU0 : GPU1 / 2:3")
        self.assertEqual(sc.text("someone@box-17 ran it"), "<user>@<host> ran it")
        self.assertNotIn("/srv/data", sc.text("see /srv/data/x.log and <run folder>/log.txt"))
        self.assertIn("<run folder>/log.txt", sc.text("see <run folder>/log.txt"))

    def test_export_and_cli(self):
        import contextlib
        import io
        from o2gapp import main, report
        d = self.make_run()
        out = report.export(d)
        self.assertEqual(out, d / "report.md")
        self.assertTrue(out.read_text(encoding="utf-8").startswith("# Open2GPU run report"))
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            self.assertEqual(main.main(["report", d.name, "--stdout"]), 0)
        self.assertIn("## Frames", buf.getvalue())
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(main.main(["report", "no-such-run"]), 2)
        self.assertIsNone(report.find_run("../etc"))
        with self.assertRaises(FileNotFoundError):
            report.build(self.root)


class TestOverlayModel(unittest.TestCase):
    """Overlay data model from synthetic frames (CPU only; no game, no hook, no GPU)."""

    def model(self, frames, **kw):
        from o2gapp import overlay
        m = overlay.OverlayModel(**kw)
        for f in frames:
            m.add(f)
        return m

    def test_parser_reads_fork_columns_and_skips_junk(self):
        from o2gapp import overlay
        p = overlay.FeedParser()
        lines = ["frame,present_ns,gpu,present_call_ns,gpu_done_ns,extra",
                 "0,1000,0,900,950,x", "", "garbage", "1,2000,1,1900,1950,y", "2,3000"]
        recs = [r for r in (p.line(x) for x in lines) if r]
        self.assertEqual([(r.frame, r.gpu) for r in recs], [(0, 0), (1, 1), (2, -1)])
        self.assertEqual(recs[0].present_call_ns, 900)
        self.assertIsNone(recs[0].copy_ns)
        with self.assertRaises(ValueError):
            overlay.FeedParser().line("a,b,c")
        q = overlay.FeedParser()
        q.line("frame,present_ns,gpu,wait_copy_ns")
        self.assertEqual(q.line("5,100,1,2500000").copy_ns, 2_500_000)

    def test_afr_stats_share_and_graph(self):
        from o2gapp import overlay
        m = self.model(overlay.fake_frames(600, fps=60, split=(2, 3)), split="2:3", pacer="tick")
        s = m.snapshot()
        self.assertEqual(s["mode"], "afr")
        self.assertAlmostEqual(s["fps"], 60, delta=0.5)
        self.assertAlmostEqual(s["frame_ms"], 16.67, delta=0.05)
        for got, want in zip([x["pct"] for x in s["share"]], [40.0, 60.0]):
            self.assertAlmostEqual(got, want, delta=0.5)        # the 5 s window need not hold whole 2:3 rounds
        self.assertEqual(len(s["graph"]), overlay.GRAPH_POINTS)
        self.assertEqual({p["gpu"] for p in s["graph"]}, {0, 1})
        self.assertIsNone(s["copy_ms"])                    # the feed has no copy column: not measured
        self.assertEqual(s["gpus"], [])
        self.assertFalse(s["stale"])
        self.assertEqual(s["frames_total"], 600)

    def test_window_spikes_copy_and_stale(self):
        from o2gapp import overlay
        fr = overlay.fake_frames(1200, fps=60, spike_every=50, spike_ms=20, copy_ms=1.5)
        m = self.model(fr)
        s = m.snapshot()
        span = (m.frames[-1].present_ns - m.frames[0].present_ns) / 1e9
        self.assertLessEqual(span, overlay.WINDOW_S)
        self.assertAlmostEqual(s["worst_ms"], 36.67, delta=0.05)
        self.assertLess(s["low1_fps"], 59)
        self.assertEqual(s["copy_ms"], {"avg": 1.5, "max": 1.5})
        self.assertTrue(m.snapshot(now_ns=fr[-1].present_ns + 2_000_000_000)["stale"])
        self.assertFalse(m.add(fr[10]))                    # out-of-order record ignored

    def test_modes_and_empty(self):
        from o2gapp import overlay
        one = self.model(overlay.fake_frames(100, split=(1, 0)))
        self.assertEqual(one.snapshot()["mode"], "single")
        self.assertEqual(one.snapshot()["share"], [{"gpu": 0, "pct": 100.0}, {"gpu": 1, "pct": 0.0}])
        self.assertEqual(self.model([], enabled=False).snapshot()["mode"], "off")
        e = overlay.OverlayModel().snapshot()
        self.assertEqual(e["mode"], "waiting")
        self.assertIsNone(e["fps"])
        self.assertTrue(e["stale"])
        m = overlay.OverlayModel()
        m.set_gpus([{"index": 0, "util_pct": 41, "vram_used_mib": 900, "vram_total_mib": 16303}])
        self.assertEqual(m.snapshot()["gpus"][0]["util_pct"], 41)


class TestFeedTail(Base):
    """Following a live frame CSV: half-written lines, truncation, replacement, missing file."""

    def tail(self):
        from o2gapp import overlay
        self.csv = self.root / "frames.csv"
        m = overlay.OverlayModel(split="2:3")
        return overlay.FeedTail(str(self.csv), m), m

    def test_partial_last_line_waits_for_its_newline(self):
        t, m = self.tail()
        self.assertEqual(t.poll(), 0)                          # no file yet
        self.csv.write_text("frame,present_ns,gpu\n0,1000000,0\n1,17")
        self.assertEqual(t.poll(), 1)
        with open(self.csv, "a") as f:
            f.write("000000,1\n2,33000000,1\n")
        self.assertEqual(t.poll(), 2)
        self.assertEqual([(r.frame, r.present_ns, r.gpu) for r in m.frames],
                         [(0, 1000000, 0), (1, 17000000, 1), (2, 33000000, 1)])
        self.assertEqual(t.poll(), 0)
        self.assertLess(t.idle_s(), 5)

    def test_broken_lines_are_skipped(self):
        t, m = self.tail()
        self.csv.write_text("frame,present_ns,gpu\n0,1000000,0\nxx,yy\n1,2000000,1\n")
        self.assertEqual(t.poll(), 2)
        self.assertEqual(t.bad_lines, 1)

    def test_truncated_file_starts_over(self):
        t, m = self.tail()
        self.csv.write_text("frame,present_ns,gpu\n" + "".join(f"{i},{(i + 1) * 10**7},{i % 2}\n" for i in range(50)))
        self.assertEqual(t.poll(), 50)
        with open(self.csv, "w") as f:                         # same file, truncated and rewritten
            f.write("frame,present_ns,gpu\n0,500,0\n1,600,1\n")
        self.assertEqual(t.poll(), 2)
        self.assertEqual(t.resets, 1)
        self.assertEqual(m.total, 2)

    def test_replaced_file_starts_over(self):
        t, m = self.tail()
        self.csv.write_text("frame,present_ns,gpu\n" + "".join(f"{i},{(i + 1) * 10**7},0\n" for i in range(5)))
        self.assertEqual(t.poll(), 5)
        new = self.root / "frames.new"
        new.write_text("frame,present_ns,gpu\n" + "".join(f"{i},{(i + 1) * 10**6},1\n" for i in range(9)))
        os.replace(new, self.csv)                              # a new file under the same name
        self.assertEqual(t.poll(), 9)
        self.assertEqual(t.resets, 1)
        self.assertEqual({r.gpu for r in m.frames}, {1})

    def test_foreign_file_gives_nothing(self):
        t, m = self.tail()
        self.csv.write_text("a,b,c\n1,2,3\n")
        self.assertEqual(t.poll(), 0)
        self.assertEqual(m.total, 0)


class TestProfileFile(Base):
    """Profile export and import: strict checks on hostile files; import never starts anything."""

    def setUp(self):
        super().setUp()
        import json
        self.json = json
        from o2gapp import launcher, profile_io, profiles
        self.io, self.pr = profile_io, profiles
        # anything that could start a program fails the test while these tests run
        import subprocess as sp
        self._saved = (sp.Popen, os.system, launcher.launch if hasattr(launcher, "launch") else None)
        def boom(*a, **k):
            raise AssertionError("import started a program")
        sp.Popen = boom
        os.system = boom
        if hasattr(launcher, "launch"):
            launcher.launch = boom

    def tearDown(self):
        import subprocess as sp
        from o2gapp import launcher
        sp.Popen, os.system = self._saved[0], self._saved[1]
        if self._saved[2] is not None:
            launcher.launch = self._saved[2]
        super().tearDown()

    def doc(self, **profile):
        d = {"name": "Demo Game", "kind": "wine", "exe": "~/Games/Demo/Demo.exe"}
        d.update(profile)
        return {"format": "open2gpu-profile", "version": 1, "profile": d}

    def write(self, obj, name="p.open2gpu.json"):
        f = self.root / name
        if isinstance(obj, (bytes, str)):
            f.write_bytes(obj if isinstance(obj, bytes) else obj.encode())
        else:
            f.write_text(self.json.dumps(obj))
        return f

    def errors(self, obj):
        pv = self.io.preview(self.write(obj))
        self.assertFalse(pv["ok"], pv)
        return " ".join(pv["errors"])

    def test_round_trip_and_home_paths(self):
        home = str(Path.home())
        p = self.pr.Profile(name="Round Trip", kind="wine", exe=home + "/Games/RT/rt.exe", split="1:2",
                            pacer="ema", pacer_hz=144, frames_in_flight=3, prefix="/opt/pfx", args="-dx11 -w 1280")
        d = self.io.export_dict(p)
        self.assertEqual(d["profile"]["exe"], "~/Games/RT/rt.exe")
        self.assertEqual(d["profile"]["prefix"], "/opt/pfx")
        self.assertNotIn("id", d["profile"])
        self.assertNotIn(home, self.io.export_text(p))
        f = self.io.export_file(p, self.root / "rt")
        self.assertEqual(f.name, "rt.open2gpu.json")
        pid, errs = self.io.import_file(f)
        self.assertEqual(errs, [])
        q = self.pr.get_profile(pid)
        for k in ("name", "kind", "split", "pacer", "pacer_hz", "frames_in_flight", "prefix", "args"):
            self.assertEqual(getattr(q, k), getattr(p, k), k)
        self.assertEqual(q.exe, "~/Games/RT/rt.exe")          # the launcher expands ~

    def test_never_overwrites_without_asking(self):
        f = self.write(self.doc(split="1:1"))
        self.assertEqual(self.io.import_file(f)[1], [])
        mine = self.pr.paths.profiles_dir() / "demo-game.toml"
        before = mine.read_text(encoding="utf-8")
        pid, errs = self.io.import_file(self.write(self.doc(split="3:1"), "b.json"))
        self.assertEqual(pid, "")
        self.assertIn("exists", errs[0])
        self.assertEqual(mine.read_text(encoding="utf-8"), before)
        pv = self.io.preview(self.root / "b.json")
        self.assertTrue(pv["exists"])
        self.assertEqual(pv["existing_name"], "Demo Game")
        pid, errs = self.io.import_file(self.root / "b.json", "copy")
        self.assertEqual((pid, errs), ("demo-game-2", []))
        self.assertEqual(mine.read_text(encoding="utf-8"), before)
        pid, errs = self.io.import_file(self.root / "b.json", "replace")
        self.assertEqual((pid, errs), ("demo-game", []))
        self.assertEqual(self.pr.get_profile("demo-game").split, "3:1")
        self.assertEqual(self.io.import_file(f, "merge")[0], "")

    def test_wrong_types(self):
        for bad, word in ((dict(enabled=1), "enabled"), (dict(pacer_hz="60"), "pacer_hz"),
                          (dict(pacer_hz=60.0), "pacer_hz"), (dict(split=23), "split"),
                          (dict(name=None), "name"), (dict(frames_in_flight=True), "frames_in_flight"),
                          (dict(args=["-x"]), "args"), (dict(hidden={"a": 1}), "hidden")):
            with self.subTest(bad=bad):
                self.assertIn(f'"{word}" must be', self.errors(self.doc(**bad)))

    def test_ranges_and_values(self):
        for bad, msg in ((dict(pacer="fast"), "Pacer must be tick, ema or off"),
                         (dict(pacer_hz=1001), "Tick rate"), (dict(pacer_hz=-1), "Tick rate"),
                         (dict(frames_in_flight=0), "Frames in flight"), (dict(frames_in_flight=5), "Frames in flight"),
                         (dict(split="0:3"), "Split"), (dict(split="100:1"), "Split"),
                         (dict(cross="nvlink"), "Frame copy"), (dict(kind="steam"), "Unknown kind"),
                         (dict(hidden_size="99999x99999x1"), "too long"), (dict(name="   "), "Name is empty"),
                         (dict(pacer_hz=10**12), "out of range"), (dict(args='"unclosed'), "Arguments")):
            with self.subTest(bad=bad):
                self.assertIn(msg, self.errors(self.doc(**bad)))
        for ok in ("tick", "ema", "off"):
            self.assertTrue(self.io.preview(self.write(self.doc(pacer=ok, pacer_hz=1000)))["ok"])

    def test_unknown_keys(self):
        e = self.errors(self.doc(id="../../evil", pacer_div=2, O2G_PACER_DIV=2, env={"LD_PRELOAD": "/x.so"}))
        for k in ("id", "pacer_div", "O2G_PACER_DIV", "env"):
            self.assertIn(k, e)
        d = self.doc()
        d["extra"] = 1
        self.assertIn("Unknown top-level keys: extra", self.errors(d))

    def test_control_characters_and_path_tricks(self):
        for bad, msg in ((dict(kind="native", command="true\nrm -rf ~"), "control characters"),
                         (dict(name="Demo\u0000"), "control characters"),
                         (dict(exe="../../x.exe"), "full path"), (dict(exe="~root/x.exe"), "full path"),
                         (dict(exe="C:\\Games\\x.exe"), "full path"), (dict(prefix="pfx"), "full path"),
                         (dict(workdir="./w"), "full path")):
            with self.subTest(bad=bad):
                self.assertIn(msg, self.errors(self.doc(**bad)))
        # a name that looks like a path only becomes a file name inside the profiles folder
        pid, errs = self.io.import_file(self.write(self.doc(name="../../../etc/passwd")))
        self.assertEqual((pid, errs), ("etc-passwd", []))
        self.assertTrue((self.pr.paths.profiles_dir() / "etc-passwd.toml").is_file())
        self.assertEqual(sorted(p.name for p in self.root.rglob("*.toml")), ["etc-passwd.toml"])

    def test_hostile_files(self):
        big = self.write(b" " * (self.io.MAX_BYTES + 1) + b"{}")
        self.assertIn("too large", " ".join(self.io.preview(big)["errors"]))
        self.assertIn("Not UTF-8", self.errors(b"\xff\xfe{"))
        self.assertIn("Not valid JSON", self.errors("{"))
        self.assertIn("Not valid JSON", self.errors("{\"a\": " + "9" * 5000 + "}"))
        deep = self.errors("[" * 30000 + "]" * 30000)                      # rejected, never a crash
        self.assertTrue("Nested too deeply" in deep or "expected a JSON object" in deep, deep)
        self.assertIn('"hidden" must be', self.errors(self.doc(hidden=self.json.loads("[" * 500 + "]" * 500))))
        self.assertIn("not a number", self.errors('{"format": "open2gpu-profile", "version": NaN}'))
        self.assertIn("given twice", self.errors('{"format": "x", "format": "open2gpu-profile"}'))
        self.assertIn("expected a JSON object", self.errors("[1, 2]"))
        self.assertIn("Not an Open2GPU profile", self.errors({"format": "other", "profile": {}}))
        d = self.doc(); d["version"] = 2
        self.assertIn("newer Open2GPU", self.errors(d))
        d = self.doc(); d["version"] = True
        self.assertIn("whole number", self.errors(d))
        d = self.doc(); d["profile"] = "Demo"
        self.assertIn('"profile" must be a JSON object', self.errors(d))
        # not regular files: a folder, a pipe (must not block), a link to a device
        self.assertIn("Not a regular file", " ".join(self.io.preview(self.root)["errors"]))
        if ON_WINDOWS:
            return                                          # no FIFO or /dev/zero there
        fifo = self.root / "pipe.json"
        os.mkfifo(fifo)
        self.assertIn("Not a regular file", " ".join(self.io.preview(fifo)["errors"]))
        dev = self.root / "zero.json"
        dev.symlink_to("/dev/zero")
        self.assertIn("Not a regular file", " ".join(self.io.preview(dev)["errors"]))
        self.assertIn("Cannot read", " ".join(self.io.preview(self.root / "missing.json")["errors"]))
        self.assertEqual(list(self.pr.paths.profiles_dir().glob("*")), [])

    def test_preview_says_what_it_would_run(self):
        pv = self.io.preview(self.write(self.doc(kind="native", command="./game --vk", exe="", args="-w")))
        self.assertTrue(pv["ok"], pv)
        self.assertEqual(pv["runs"], "./game --vk -w")
        self.assertEqual(list(self.pr.paths.profiles_dir().glob("*")), [])   # preview writes nothing

    def test_cli(self):
        from o2gapp import main
        f = self.write(self.doc())
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.assertEqual(main.main(["import", str(f), "--check"]), 0)
        self.assertIn("nothing saved", out.getvalue())
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(main.main(["import", str(f)]), 0)
        err = io.StringIO()
        with contextlib.redirect_stderr(err), contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(main.main(["import", str(f)]), 2)
        self.assertIn("--replace", err.getvalue())
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(main.main(["import", str(self.write("[]", "bad.json"))]), 1)
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.assertEqual(main.main(["export", "demo-game"]), 0)
        self.assertEqual(self.json.loads(out.getvalue())["profile"]["name"], "Demo Game")
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(main.main(["export", "nope"]), 2)


class TestDiagnostics(Base):
    """The diagnostics bundle holds no home path, user or host name, e-mail, Steam ID or secret."""
    USER, HOST = "tess-user", "box-7-host"
    MAIL = "tess" + chr(64) + "example.org"        # built from parts: no address literal in the source

    def setUp(self):
        super().setUp()
        from o2gapp import launcher, paths, profiles
        self.home = self.root / "home" / self.USER
        h = str(self.home)
        profiles.save_settings(profiles.Settings(dxvk_dlls=h + "/Projects/dxvk/out/win64/bin",
                                                 wine=h + "/.steam/root/compatibilitytools.d/GE/files/bin/wine",
                                                 gamescope="/usr/bin/gamescope", gpu_guard=h + "/tools/guard.sh"))
        self.assertEqual(profiles.save_profile(profiles.Profile(
            name=f"{self.USER}'s racing game", kind="wine", exe=h + "/Games/Racing/race.exe",
            args=f"+login tess-user hunter2 -steamid 76561198000000001 -mail {self.MAIL}")), [])
        self.assertEqual(profiles.save_profile(profiles.Profile(
            name="Native", kind="native", command=f"env STEAM_TOKEN=abc123 {h}/bin/game")), [])
        d = paths.runs_dir() / "20260102-030405-racing"
        d.mkdir(parents=True)
        (d / "env.txt").write_text(f"O2G_AFR=afr\nO2G_SPLIT=2:3\nWINEPREFIX={h}/pfx\nSTEAM_TOKEN=abc123\n"
                                   f"MAIL={self.MAIL}\nSteamUser={self.USER}\n")
        (d / "frames.csv").write_text("frame,present_ns,gpu\n0,1000000,0\n1,17000000,1\n2,33000000,0\n")
        (d / "guard.pre.txt").write_text(f"host {self.HOST} user {self.USER}\nlog {h}/x.log\nok\n")
        (d / "guard.big.log").write_text("x" * (40 * 1024))
        launcher.write_record({"id": d.name, "dir": str(d), "profile_name": f"{self.USER}'s racing game",
                               "kind": "wine", "enabled": True, "state": "ended", "exit_code": 0,
                               "started": 1.0, "ended": 9.0, "guard": h + "/tools/guard.sh",
                               "guard_pre_rc": 0, "guard_rc": 0, "frames_csv": str(d / "frames.csv")})
        self.stop = self.root / "GPU_STOP"
        self.stop.write_text(f"stopped by {self.USER} on {self.HOST} ({self.MAIL}): link errors on 07:00.0\n")
        os.environ["O2G_GPU_STOP_FILE"] = str(self.stop)
        self.sys = self.root / "sys"
        for addr, drv in (("0000:01:00.0", "nvidia"), ("0000:07:00.0", "nvidia")):
            dev = self.sys / "pci" / addr
            dev.mkdir(parents=True)
            (dev / "class").write_text("0x030000\n")
            (dev / "vendor").write_text("0x10de\n")
            (self.sys / "drivers" / drv).mkdir(parents=True, exist_ok=True)
            (dev / "driver").symlink_to(self.sys / "drivers" / drv)
        (self.sys / "module" / "nvidia").mkdir(parents=True)
        (self.sys / "module" / "nvidia" / "version").write_text("590.48.01\n")

    def make(self, **kw):
        from o2gapp import diagnostics
        args = dict(home=self.home, user=self.USER, host=self.HOST, sys_pci=str(self.sys / "pci"),
                    sys_module=str(self.sys / "module"), free_bytes=50 << 30)
        args.update(kw)
        return diagnostics.make(self.root / "out", **args)

    def all_text(self, z):
        import zipfile
        with zipfile.ZipFile(z) as zf:
            return {n: zf.read(n).decode() for n in zf.namelist()}

    def test_error_log_is_included_redacted(self):
        from o2gapp import errors
        errors.log("python", f'Traceback (most recent call last):\n  File "{self.home}/Projects/app/x.py", line 3\n'
                             f"ValueError: cannot read {self.home}/Games/save.dat for {self.MAIL}")
        files = self.all_text(self.make())
        err = next(v for k, v in files.items() if k.endswith("/errors.txt"))
        self.assertIn("ValueError: cannot read", err)
        for bad in (str(self.home), self.MAIL):
            self.assertNotIn(bad, err)

    def test_nvml_calls_per_gpu_are_a_line(self):
        files = self.all_text(self.make(sampling={"nvml_calls": {"0": 57, "1": 0, "system": 2}, "gpu1_nvml_ms": 0}))
        text = next(v for k, v in files.items() if k.endswith("/gpu-sampling.txt"))
        self.assertEqual(text.splitlines(), [
            "GPU1 NVML sampling: off (the default; GPU1 is listed but not read, docs/nvml-policy.md)",
            "NVML calls since the app started: GPU0 57, GPU1 0; not tied to a GPU: 2"])
        readme = next(v for k, v in files.items() if k.endswith("/README.txt"))
        self.assertIn("gpu-sampling.txt", readme)

    def test_nvml_not_loaded_says_so(self):
        files = self.all_text(self.make())          # the command line: no NVML in that process
        text = next(v for k, v in files.items() if k.endswith("/gpu-sampling.txt"))
        self.assertIn("NVML calls since the app started: none (NVML not loaded)", text)
        files = self.all_text(self.make(sampling={"nvml_calls": {"0": 3, "1": 9, "system": 1}, "gpu1_nvml_ms": 5000}))
        text = next(v for k, v in files.items() if k.endswith("/gpu-sampling.txt"))
        self.assertIn("GPU1 NVML sampling: on, once every 5000 ms", text)
        self.assertIn("GPU0 3, GPU1 9; not tied to a GPU: 1", text)

    def test_a_failing_part_keeps_the_others(self):
        from unittest import mock
        from o2gapp import doctor
        with mock.patch.object(doctor, "run", side_effect=RuntimeError("boom")):
            files = self.all_text(self.make())
        names = {k.split("/", 1)[1]: v for k, v in files.items()}
        self.assertEqual(names["health-check.txt"], "health-check: not made (RuntimeError)\n")
        for want in ("versions.txt", "profiles.txt", "gpu-stop.txt", "errors.txt", "README.txt"):
            self.assertIn(want, names)

    @windows_gap
    def test_bundle_contents_and_redaction(self):
        import re
        z = self.make()
        self.assertTrue(z.name.endswith(".zip"))
        files = self.all_text(z)
        names = {n.split("/", 1)[1] for n in files}
        for want in ("README.txt", "versions.txt", "settings.txt", "health-check.txt", "profiles.txt",
                     "last-run-report.md", "guard-files.txt", "guard/guard.pre.txt", "gpu-stop.txt"):
            self.assertIn(want, names)
        self.assertNotIn("guard/guard.big.log", names)
        text = "\n".join(files.values())
        for bad in (str(self.home), self.USER, self.HOST, self.MAIL, "76561198000000001",
                    "hunter2", "abc123", "+login", str(Path.home()) + "/"):
            self.assertNotIn(bad, text, bad)
        self.assertIsNone(re.search(r"[A-Za-z0-9._%+-]+@[A-Za-z0-9-]+\.[A-Za-z]{2,}", text))
        v = [t for n, t in files.items() if n.endswith("versions.txt")][0]
        self.assertIn("NVIDIA driver (kernel module): 590.48.01", v)
        self.assertIn("Wine or Proton: not measured", v)
        st = [t for n, t in files.items() if n.endswith("settings.txt")][0]
        self.assertIn("gamescope = /usr/bin/gamescope", st)          # system paths stay readable
        self.assertRegex(st, r"dxvk_dlls = bin #[0-9a-f]{8}")
        stop = [t for n, t in files.items() if n.endswith("gpu-stop.txt")][0]
        self.assertIn("GPU_STOP: set", stop)
        self.assertIn("link errors on 07:00.0", stop)
        prof = [t for n, t in files.items() if n.endswith("profiles.txt")][0]
        self.assertIn("<user>'s racing game", prof)
        self.assertIn("not included", prof)
        guards = [t for n, t in files.items() if n.endswith("guard-files.txt")][0]
        self.assertIn("guard.big.log  40960 bytes  not copied", guards)
        rep = [t for n, t in files.items() if n.endswith("last-run-report.md")][0]
        self.assertIn("STEAM_TOKEN=<removed>", rep)
        self.assertIn("SteamUser=<removed>", rep)
        self.assertIn("Average FPS", rep)
        hc = [t for n, t in files.items() if n.endswith("health-check.txt")][0]
        self.assertIn("2 display devices", hc)
        # the folder next to the zip holds the same files
        self.assertTrue(z.with_suffix("").is_dir())

    def test_fails_closed_on_a_leak(self):
        from o2gapp import diagnostics, report
        orig = report.Scrubber.text
        report.Scrubber.text = lambda self, s: str(s)
        try:
            with self.assertRaises(diagnostics.Leak):
                self.make()
        finally:
            report.Scrubber.text = orig
        self.assertEqual(list((self.root / "out").iterdir()), [])     # nothing kept

    def test_no_runs_and_no_stop(self):
        import shutil
        from o2gapp import paths
        shutil.rmtree(paths.runs_dir())
        self.stop.unlink()
        files = self.all_text(self.make())
        text = "\n".join(files.values())
        self.assertIn("no runs yet", text)
        self.assertIn("GPU_STOP: not set", text)

    def test_cli(self):
        from o2gapp import main
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            self.assertEqual(main.main(["diagnostics", "--out", str(self.root / "cli"), "--no-zip"]), 0)
        folder = Path(out.getvalue().strip())
        self.assertTrue((folder / "README.txt").is_file())
        self.assertEqual(folder.parent, self.root / "cli")


class TestGuide(Base):
    """Setup guide: read-only steps from files and a made-up sysfs; nothing GPU-related under GPU_STOP."""

    def sysfs(self, name, **kw):
        from fakegpu import make_sysfs
        return make_sysfs(self.root / name, **kw)

    def steps(self, pci=None, mod=None):
        from o2gapp import guide
        r = guide.steps(sys_pci=pci, sys_module=mod)
        return r, {x["id"]: x for x in r["steps"]}

    def test_ready_machine(self):
        from o2gapp import profiles
        profiles.save_settings(self.fake_build())
        r, st = self.steps()
        self.assertFalse(r["paused"])
        self.assertEqual([x["id"] for x in r["steps"]],
                         ["driver", "gpus", "link", "fork", "wine", "stop", "unknown", "games"])
        self.assertEqual(st["driver"]["state"], "ok")
        self.assertIn("NVIDIA driver 590.48.01", st["driver"]["text"])
        self.assertEqual(st["gpus"]["state"], "ok")
        self.assertIn("GPU0: slot up to Gen5 x16, now Gen1 x16", st["link"]["text"])
        self.assertIn("GPU1: slot up to Gen4 x4, now Gen1 x4", st["link"]["text"])
        self.assertIn("GPU1 (x4) sits on a narrow link", st["link"]["text"])
        self.assertEqual(st["fork"]["state"], "ok")
        self.assertIn("not measured", st["unknown"]["text"])
        self.assertEqual(st["games"]["state"], "info")             # no profiles yet
        self.assertEqual(st["games"]["action"], "games")

    def test_gpu_stop_pauses_and_reads_no_link(self):
        from o2gapp import guide
        stop = self.root / "GPU_STOP"
        stop.write_text("x\n")
        os.environ["O2G_GPU_STOP_FILE"] = str(stop)
        orig = guide.link_of
        guide.link_of = lambda *a: self.fail("a link was read under GPU_STOP")
        try:
            r, st = self.steps()
        finally:
            guide.link_of = orig
        self.assertTrue(r["paused"])
        self.assertEqual(r["state"], "paused")
        self.assertEqual(st["link"]["state"], "paused")
        self.assertIn("Not read while a stop file exists", st["link"]["text"])
        self.assertEqual(st["stop"]["state"], "paused")
        self.assertEqual(st["driver"]["state"], "ok")              # file-only steps still show

    def test_link_not_measured_without_ports(self):
        pci, mod = self.sysfs("noports", ports=False)
        r, st = self.steps(pci, mod)
        self.assertEqual(st["link"]["state"], "info")
        self.assertIn("GPU0: not measured", st["link"]["text"])

    def test_one_gpu_and_no_driver(self):
        pci, mod = self.sysfs("one", gpus=1)
        r, st = self.steps(pci, mod)
        self.assertEqual(st["gpus"]["state"], "warn")               # one card: the way on is one-GPU mode
        self.assertIn("1 card seen", st["gpus"]["text"])
        self.assertIn("One GPU", st["gpus"]["fix"])
        self.assertEqual(st["gpus"]["action"], "settings")
        self.assertNotEqual(r["state"], "ok")
        pci, mod = self.sysfs("nodrv", driver="", module_version="")
        r, st = self.steps(pci, mod)
        self.assertEqual(st["driver"]["state"], "error")
        self.assertIn("No driver bound", st["driver"]["text"])
        pci, mod = self.sysfs("none", gpus=0)
        r, st = self.steps(pci, mod)
        self.assertIn("No graphics card", st["driver"]["text"])
        self.assertEqual(st["link"]["id"] if "link" in st else None, None)   # nothing to read

    def test_speed_parsing(self):
        from o2gapp import guide
        self.assertEqual(guide._gen("16.0 GT/s PCIe"), 4)
        self.assertEqual(guide._gen("2.5 GT/s"), 1)
        self.assertIsNone(guide._gen("Unknown"))
        self.assertIsNone(guide._gen(""))
        self.assertEqual(guide._width("16"), 16)
        self.assertIsNone(guide._width(""))


KILL_CHILD = r"""
import os, sys, time
sys.path.insert(0, sys.argv[1])
sys.dont_write_bytecode = True
from o2gapp import profiles
real = os.write
def half(fd, data):                        # write half the bytes, say so, then hang until killed
    n = real(fd, bytes(data[:max(1, len(data) // 2)]))
    sys.stdout.write("half\n"); sys.stdout.flush()
    time.sleep(60)
    return n
os.write = half
if sys.argv[2] == "profile":
    profiles.save_profile(profiles.Profile(id="game", name="Second " + "x" * 2000, kind="native", command="true"))
else:
    profiles.save_settings(profiles.Settings(wine="/new/wine/" + "y" * 2000))
"""


class TestAtomicWrites(Base):
    """A crash or kill in the middle of saving never leaves half a profile or settings file."""

    def test_write_replace_and_no_leftovers(self):
        from o2gapp import fileio
        f = self.root / "a" / "x.toml"
        fileio.atomic_write(f, "one\n")
        fileio.atomic_write(f, "two\n")
        self.assertEqual(f.read_text(encoding="utf-8"), "two\n")
        self.assertEqual(sorted(p.name for p in f.parent.iterdir()), ["x.toml"])
        if not ON_WINDOWS:                                  # Windows: the folder's permissions apply
            self.assertEqual(f.stat().st_mode & 0o777, 0o644)
        fileio.atomic_write(f, b"\x00" * 200000)                 # several chunks
        self.assertEqual(f.stat().st_size, 200000)

    def test_failed_write_keeps_old_file(self):
        from unittest import mock
        from o2gapp import fileio
        f = self.root / "x.toml"
        fileio.atomic_write(f, "old\n")
        with mock.patch.object(fileio.os, "fsync", side_effect=OSError(28, "No space left on device")):
            with self.assertRaises(OSError):
                fileio.atomic_write(f, "new\n")
        self.assertEqual(f.read_text(encoding="utf-8"), "old\n")
        self.assertEqual([p.name for p in self.root.iterdir() if p.name.endswith(".tmp")], [])

    def kill_mid_write(self, what):
        app_dir = str(Path(__file__).resolve().parent.parent)
        env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1")
        proc = subprocess.Popen([sys.executable, "-c", KILL_CHILD, app_dir, what], env=env,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            line = proc.stdout.readline()                 # the child is now inside the write
            self.assertEqual(line.strip(), "half", proc.stderr.read() if not line else "")
        finally:
            proc.kill()                                   # SIGKILL to our own child only
            proc.communicate(timeout=10)
        self.assertEqual(proc.returncode, -9)

    @linux_only("kills a child with SIGKILL")
    def test_kill_while_saving_a_profile(self):
        from o2gapp import fileio, paths, profiles
        self.assertEqual(profiles.save_profile(profiles.Profile(id="game", name="First", kind="native",
                                                                command="true")), [])
        before = (paths.profiles_dir() / "game.toml").read_bytes()
        self.kill_mid_write("profile")
        self.assertEqual((paths.profiles_dir() / "game.toml").read_bytes(), before)     # old file, whole
        left = [p for p in paths.profiles_dir().iterdir() if p.name != "game.toml"]
        self.assertEqual(len(left), 1)                    # the half-written temporary file, hidden
        self.assertTrue(left[0].name.startswith(".") and left[0].name.endswith(".tmp"))
        self.assertEqual([p.name for p in profiles.load_profiles()], ["First"])          # not loaded
        self.assertEqual(profiles.repair(), [])           # nothing broken; a fresh temp file is kept
        self.assertEqual(fileio.clean_temp(paths.profiles_dir(), max_age_s=-1), 1)
        self.assertEqual(sorted(p.name for p in paths.profiles_dir().iterdir()), ["game.toml"])

    @linux_only("kills a child with SIGKILL")
    def test_kill_while_saving_new_settings(self):
        from o2gapp import paths, profiles
        self.assertFalse(paths.settings_file().exists())
        self.kill_mid_write("settings")
        self.assertFalse(paths.settings_file().exists())  # no file rather than half of one
        self.assertEqual(profiles.load_settings(), profiles.Settings())

    def test_run_record_and_exports_are_atomic(self):
        import inspect
        from o2gapp import launcher, main, profile_io, report
        for fn in (launcher.write_record, launcher.Runner.start, profile_io.export_file, report.export,
                   main._save_geometry):
            src = inspect.getsource(fn)
            self.assertIn("atomic_write", src, fn.__qualname__)
            self.assertNotIn("write_text", src, fn.__qualname__)


class TestBrokenFiles(Base):
    """Corrupt profile or settings files on start: the app starts, sets them aside and says so."""

    def setUp(self):
        super().setUp()
        from o2gapp import paths, profiles
        self.assertEqual(profiles.save_profile(profiles.Profile(id="good", name="Good", kind="native",
                                                                command="true")), [])
        self.pd = paths.profiles_dir()

    def test_each_kind_of_broken_profile(self):
        from o2gapp import profiles
        (self.pd / "bad-toml.toml").write_text('name = "x\nkind = \n')
        (self.pd / "not-utf8.toml").write_bytes(b'name = "\xff\xfe caf\xe9"\n')
        (self.pd / "folder.toml").mkdir()
        (self.pd / "huge.toml").write_text("# x\n" * 70000)
        (self.pd / "binary.toml").write_bytes(bytes(range(256)) * 4)
        (self.pd / "types.toml").write_text('name = 5\nkind = ["wine"]\nsplit = 3\nframes_in_flight = "x"\n'
                                            'enabled = "yes"\npacer = {a = 1}\n')
        names = {p.id: p for p in profiles.load_profiles()}           # never raises
        self.assertEqual(set(names), {"good", "types"})
        t = names["types"]                                 # wrong types: defaults, or text the editor flags
        self.assertEqual((t.name, t.kind, t.split, t.frames_in_flight, t.enabled, t.pacer),
                         ("5", "wine", "3", 2, True, "tick"))
        self.assertIn("split", [f for f, _ in profiles.problems(t)])
        found = profiles.repair(stamp="T")
        whys = {r["file"]: r["why"] for r in found}
        self.assertEqual(set(whys), {f"Profile file {n}.toml" for n in
                                     ("bad-toml", "not-utf8", "folder", "huge", "binary")})
        self.assertIn("not valid TOML", whys["Profile file bad-toml.toml"])
        self.assertIn("not UTF-8", whys["Profile file not-utf8.toml"])
        self.assertIn("folder", whys["Profile file folder.toml"])
        self.assertIn("larger than", whys["Profile file huge.toml"])
        for r in found:
            self.assertTrue((self.pd / r["kept_as"]).exists(), r)   # kept for the user, renamed
        self.assertEqual((self.pd / "not-utf8.toml.broken-T").read_bytes(), b'name = "\xff\xfe caf\xe9"\n')
        self.assertEqual(sorted(p.name for p in self.pd.glob("*.toml")), ["good.toml", "types.toml"])
        self.assertEqual(profiles.repair(stamp="T"), [])               # nothing left to set aside

    def test_broken_settings(self):
        from o2gapp import paths, profiles
        for data in (b"wine = \n", b"\xff\xfe\x00w\x00", b"[[x]]\n" * 3 + b"wine = 1 = 2\n"):
            with self.subTest(data=data):
                paths.settings_file().write_bytes(data)
                self.assertEqual(profiles.load_settings(), profiles.Settings())
                found = profiles.repair()
                self.assertEqual(len(found), 1)
                self.assertEqual(found[0]["file"], "Settings file settings.toml")
                self.assertFalse(paths.settings_file().exists())
                self.assertTrue((paths.config_dir() / found[0]["kept_as"]).is_file())
                for f in paths.config_dir().glob("settings.toml.broken-*"):
                    f.unlink()
        paths.settings_file().write_text('wine = 7\ngamescope = "gs"\nunknown = 1\n')   # wrong type: kept
        self.assertEqual(profiles.repair(), [])
        self.assertEqual((profiles.load_settings().wine, profiles.load_settings().gamescope), ("7", "gs"))

    def test_same_stamp_twice_never_overwrites(self):
        from o2gapp import profiles
        (self.pd / "a.toml").write_text("= x\n")
        profiles.repair(stamp="T")
        (self.pd / "a.toml").write_text("= y\n")
        r = profiles.repair(stamp="T")
        self.assertEqual(r[0]["kept_as"], "a.toml.broken-T-2")
        self.assertEqual((self.pd / "a.toml.broken-T").read_text(encoding="utf-8"), "= x\n")

    def test_old_temp_files_are_removed_at_start(self):
        from o2gapp import paths, profiles
        old = self.pd / ".good.toml.abc.tmp"
        old.write_text("half")
        os.utime(old, (time.time() - 7200, time.time() - 7200))
        new = paths.config_dir() / ".settings.toml.def.tmp"
        new.write_text("half")
        profiles.repair()
        self.assertFalse(old.exists())
        self.assertTrue(new.exists())                     # may belong to a save happening now


class TestErrorLog(Base):
    """Uncaught errors are logged and handed to the window; QML warnings are sorted."""

    def setUp(self):
        super().setUp()
        from o2gapp import errors
        self.errors = errors
        self.shown = []
        self.addCleanup(errors.uninstall)

    def test_log_tail_and_cap(self):
        e = self.errors
        e.log("python", "Traceback\nValueError: one")
        self.assertIn("ValueError: one", e.tail())
        self.assertRegex(e.tail(), r"=== \d{4}-\d\d-\d\d \d\d:\d\d:\d\d python")
        for i in range(400):
            e.log("python", f"entry {i}\n" + "x" * 1000)
        self.assertLess(e.log_file().stat().st_size, e.LOG_MAX + 4096)
        self.assertTrue(e.log_file().read_text(encoding="utf-8").startswith("=== "))  # cut at an entry
        self.assertIn("entry 399", e.tail())

    def test_errors_before_the_window_are_shown_later(self):
        e = self.errors
        e.report("python", "early", "details")
        self.assertEqual(e.pending(), [("early", "details")])
        e.set_handler(lambda t, d: self.shown.append(t))
        self.assertEqual(self.shown, ["early"])
        e.report("python", "late", "d")
        self.assertEqual(self.shown, ["early", "late"])

    def test_excepthook_and_thread_hook(self):
        import threading
        e = self.errors
        e.install()
        e.set_handler(lambda t, d: self.shown.append((t, d)))
        with contextlib.redirect_stderr(io.StringIO()):
            try:
                {}["missing"]
            except KeyError:
                sys.excepthook(*sys.exc_info())
            th = threading.Thread(target=lambda: 1 / 0, name="worker")
            th.start()
            th.join()
        self.assertEqual(self.shown[0][0], "KeyError: 'missing'")
        self.assertIn("Traceback", self.shown[0][1])
        self.assertEqual(self.shown[1][0], "ZeroDivisionError: division by zero")
        self.assertIn("in thread worker", self.shown[1][1])
        self.assertIn("ZeroDivisionError", e.tail())

    def test_qml_warnings(self):
        e = self.errors
        e.set_handler(lambda t, d: self.shown.append(t))
        e.qml_warning("file:///x/qml/GamesPage.qml:12:5: QML Text: Binding loop detected for property \"width\"")
        self.assertEqual(self.shown, [])                  # a warning: logged only
        self.assertIn("Binding loop", e.tail())
        e.qml_warning("file:///x/qml/GamesPage.qml:40: TypeError: Cannot read property 'name' of undefined")
        self.assertEqual(self.shown, ["TypeError: Cannot read property 'name' of undefined (GamesPage.qml:40)"])
        e._remember_py(ValueError("slot failed"))         # a Python slot error comes back as a QML Error
        e.qml_warning("file:///x/qml/Main.qml:3: Error: slot failed")
        self.assertEqual(len(self.shown), 1)


@linux_only(LINUX_STARTS)
class TestProcessBackend(Base):
    """The Runner through the process interface (o2gapp/procs.py), with the in-memory fake
    (test/fakeprocs.py): no process is started, so stop, kill and leftover handling are exact."""

    def setUp(self):
        super().setUp()
        from fakeprocs import FakeProcesses
        from o2gapp import launcher, profiles
        self.fake = FakeProcesses()
        self.changes = []
        self.r = launcher.Runner(on_change=self.changes.append, backend=self.fake)
        self.p = profiles.Profile(id="game", name="Game", kind="native", command="true", enabled=False)
        self.launcher, self.profiles = launcher, profiles

    def start(self):
        pl = self.launcher.plan(self.p, self.profiles.Settings())
        self.assertEqual(pl.errors, [])
        return pl, self.r.start(pl, self.p)

    def settle(self, cond, t=3.0):
        end = time.time() + t
        while time.time() < end and not cond():
            time.sleep(0.01)
        return cond()

    def test_start_and_end(self):
        pl, rec = self.start()
        argv, env, cwd, log = self.fake.spawned[0]
        self.assertEqual(argv, ["sh", str(pl.run_dir / "run.sh")])
        self.assertEqual((cwd, log), (str(pl.run_dir), str(pl.run_dir / "log.txt")))
        self.assertEqual(env, pl.env)
        for f in ("run.sh", "game.sh", "env.txt", "argv.txt", "run.json"):
            self.assertTrue((pl.run_dir / f).is_file(), f)
        self.assertEqual(rec["pid_start"], self.fake.start_time(rec["pid"]))
        self.assertTrue(self.r.alive(rec))
        self.fake.exit(rec["pid"], 3)
        self.assertTrue(self.settle(lambda: not self.r.active()))
        rec = self.launcher.read_record(pl.run_dir)
        self.assertEqual((rec["state"], rec["exit_code"]), ("ended", 3))
        self.assertEqual(self.changes[-1]["state"], "ended")

    def test_stop_ends_the_group_then_kills_what_ignored_it(self):
        pl, rec = self.start()
        lead = rec["pid"]
        game = self.fake.child(lead, "game")
        reaper = self.fake.child(lead, "gamescope-reaper", ignores_term=True)
        grand = self.fake.child(game, "helper")
        self.assertTrue(self.r.stop(rec, grace=0.2))
        self.assertTrue(self.settle(lambda: not self.r.active() and not self.fake.running(reaper)))
        codes = {pid: self.fake.table[pid].code for pid in (lead, game, reaper, grand)}
        self.assertEqual(codes, {lead: -15, game: -15, reaper: -9, grand: -15})
        kinds = [e[0] if e[0] != "signal" else ("hard" if e[2] else "soft") for e in self.fake.log
                 if e[0] != "signal" or e[1]]                    # signals that named a process
        self.assertEqual(kinds, ["spawn", "end_group", "soft", "hard"])
        self.assertEqual(self.launcher.read_record(pl.run_dir)["state"], "stopped")

    def test_guard_post_check_is_not_killed(self):
        pl, rec = self.start()
        lead = rec["pid"]
        rec["guard"] = str(self.root / "guard.sh")          # run.sh traps SIGTERM to run the guard's post check
        self.fake.table[lead].ignores_term = True
        game = self.fake.child(lead, "game", ignores_term=True)
        self.r.stop(rec, grace=0.1)
        self.assertTrue(self.settle(lambda: not self.fake.running(game)))
        time.sleep(0.1)
        self.assertTrue(self.fake.running(lead))            # left to finish the post check
        self.fake.exit(lead, 0)
        self.assertTrue(self.settle(lambda: not self.r.active()))

    def test_wine_services_of_an_app_prefix_end_with_the_run(self):
        from o2gapp import paths
        pl, rec = self.start()
        lead = rec["pid"]
        rec["prefix"] = str(paths.prefixes_dir() / "game")
        wine = [self.fake.service(lead, n) for n in ("winedevice.exe", "wineserver", "explorer.exe")]
        other = self.fake.service(lead, "bash")                 # same session, not Wine: kept
        self.fake.exit(lead, 0)
        self.assertTrue(self.settle(lambda: not self.r.active()))
        self.assertEqual([self.fake.running(w) for w in wine], [False, False, False])
        self.assertTrue(self.fake.running(other))

    def test_prefix_outside_the_app_folder_is_never_touched(self):
        pl, rec = self.start()
        rec["prefix"] = str(self.root / "someone-elses-prefix")
        svc = self.fake.service(rec["pid"], "winedevice.exe")
        self.fake.exit(rec["pid"], 0)
        self.assertTrue(self.settle(lambda: not self.r.active()))
        self.assertTrue(self.fake.running(svc))

    def test_reused_pid_is_never_signalled(self):
        pl, rec = self.start()
        kid = self.fake.child(rec["pid"], "game")
        old = self.fake.table[kid].start
        self.fake.reuse(kid)                                     # the pid now belongs to another process
        self.fake.signal_exact([(kid, old)], hard=True)
        self.assertTrue(self.fake.running(kid))
        self.fake.exit(kid)
        self.fake.exit(rec["pid"])
        self.settle(lambda: not self.r.active())

    def test_stop_of_an_adopted_run(self):
        from fakeprocs import FakeProcesses
        from o2gapp import launcher
        from o2gapp import paths
        d = paths.runs_dir() / "20260101-000000-game"           # started by an earlier app instance
        d.mkdir(parents=True)
        h = self.fake.spawn(["sh", "run.sh"], {}, d, d / "log.txt")
        rec = {"id": d.name, "dir": str(d), "profile_name": "Game", "kind": "native", "enabled": False,
               "state": "running", "pid": h.pid, "pid_start": self.fake.start_time(h.pid), "started": 1.0}
        launcher.write_record(rec)
        other = launcher.Runner(on_change=self.changes.append, backend=self.fake)   # the app restarted
        self.assertTrue(other.alive(rec))
        self.assertTrue(other.stop(dict(rec), grace=0.1))
        self.assertTrue(self.settle(lambda: self.launcher.read_record(d)["state"] == "stopped"))
        self.assertFalse(self.fake.running(h.pid))
        self.assertFalse(other.stop({"id": "x", "pid": 0}))
        self.assertFalse(launcher.Runner(backend=FakeProcesses()).stop(dict(rec, state="running")))   # unknown pid

    def test_spawn_failure_raises_and_leaves_no_running_record(self):
        from fakeprocs import FakeProcesses
        from o2gapp import launcher
        r = launcher.Runner(backend=FakeProcesses(fail_spawn="no sh here"))
        pl = launcher.plan(self.p, self.profiles.Settings())
        with self.assertRaises(OSError):
            r.start(pl, self.p)
        self.assertEqual(r.active(), [])
        self.assertIsNone(launcher.read_record(pl.run_dir))

    def test_unsupported_system_refuses_every_start(self):
        from unittest import mock
        from o2gapp import launcher, paths, procs
        old = procs.set_current(None)
        try:
            with mock.patch.object(paths, "is_windows", return_value=True):
                self.assertIsInstance(procs.current(), procs.UnsupportedProcesses)
                pl = launcher.plan(self.p, self.profiles.Settings())
                self.assertIn(procs.NOT_ON_WINDOWS, pl.errors)
                self.assertEqual(launcher.dry_run(self.p, self.profiles.Settings())["ok"], False)
                with self.assertRaises(OSError):
                    procs.current().spawn(["x"], {}, self.root, self.root / "log")
                self.assertIsNone(procs.current().start_time(os.getpid()))
            procs.set_current(None)
            self.assertIsInstance(procs.current(), procs.LinuxProcesses)
        finally:
            procs.set_current(old)

    def test_linux_backend_contract(self):
        """The real backend on a CPU-only `sleep`: identity by start time, exact signals, group end."""
        from o2gapp import procs
        px = procs.LinuxProcesses()
        h = px.spawn(["sh", "-c", "sleep 30 & sleep 30"], dict(os.environ), self.root, self.root / "log.txt")
        try:
            self.assertTrue(self.settle(lambda: len(px.descendants(h.pid)) >= 2))
            st = px.start_time(h.pid)
            self.assertIsNotNone(st)
            px.signal_exact([(h.pid, st + 1)], hard=True)             # wrong start time: untouched
            time.sleep(0.1)
            self.assertEqual(px.start_time(h.pid), st)
            self.assertIn((h.pid, st), px.session_procs(h.pid, 0, lambda n: n == "sh"))
            kids = px.descendants(h.pid)
            px.end_group(h.pid)
            self.assertEqual(h.wait(timeout=5), -15)
            self.assertTrue(self.settle(lambda: all(px.start_time(k) != s for k, s in kids)))
        finally:
            px.signal_exact([(h.pid, px.start_time(h.pid))] + px.descendants(h.pid), hard=True)
            h.wait(timeout=5)
        self.assertEqual(px.run_quiet(["sh", "-c", "exit 3"], dict(os.environ), 5), 3)
        self.assertIsNone(px.run_quiet([str(self.root / "missing")], {}, 5))


class TestFaq(unittest.TestCase):
    """docs/app-faq.md quotes the app's messages: each one must still be in the code."""

    def test_every_faq_message_is_in_the_code(self):
        import re
        app = Path(__file__).resolve().parent.parent
        src = ""
        for f in sorted(app.glob("o2gapp/*.py")) + sorted(app.glob("qml/*.qml")):
            src += re.sub(r'"\s*\n\s*(?:f?")', "", f.read_text(encoding="utf-8"))    # join "a " "b" split over lines
        faq = (app.parent.parent / "docs" / "app-faq.md").read_text(encoding="utf-8")
        heads = re.findall(r'^### "(.+)"$', faq, re.M)
        self.assertGreater(len(heads), 30)
        self.assertEqual(len(heads), len(set(heads)))
        missing = []
        for h in heads:
            for part in re.split(r"<[^>]+>", h):
                part = part.strip()
                if len(part) >= 4 and part not in src:
                    missing.append(f"{h!r}: {part!r}")
        self.assertEqual(missing, [])


class TestHealthDoc(unittest.TestCase):
    """docs/health-check.md has a section for every row the Health check can show."""

    def test_every_row_has_a_section(self):
        import re
        from o2gapp.strings import MESSAGES
        doc = (Path(__file__).resolve().parent.parent.parent.parent / "docs" / "health-check.md").read_text(encoding="utf-8")
        heads = "\n".join(re.findall(r"^## (.+)$", doc, re.M))
        titles = [v for k, v in MESSAGES.items() if k.startswith("doctor.title_")]
        self.assertGreater(len(titles), 14)
        self.assertEqual([x for x in titles if x not in heads], [])
        doctor = (Path(__file__).resolve().parent.parent / "o2gapp" / "doctor.py").read_text(encoding="utf-8")
        used = set(re.findall(r't\("(doctor\.title_\w+)"\)', doctor)) | {"doctor.title_broken"}
        self.assertEqual(used - {k for k in MESSAGES if k.startswith("doctor.title_")}, set())


class TestPortable(unittest.TestCase):
    """The app's Python runs on Windows too (docs/app-windows.md): found by running these tests in Windows Python.
    Every text file is read and written as UTF-8 (Windows would use its ANSI code page), and no module needs a
    Unix-only module or call just to load or to run its everyday code."""

    APP = Path(__file__).resolve().parent.parent / "o2gapp"
    UNIX_MODULES = {"pwd", "grp", "fcntl", "termios", "resource", "posix"}

    def trees(self):
        import ast
        for f in sorted(self.APP.glob("*.py")):
            yield f.name, ast.parse(f.read_text(encoding="utf-8"))

    def test_text_files_say_their_encoding(self):
        import ast
        bad = []
        for name, tree in self.trees():
            for n in ast.walk(tree):
                if not isinstance(n, ast.Call):
                    continue
                fn = n.func.attr if isinstance(n.func, ast.Attribute) else getattr(n.func, "id", "")
                kw = {k.arg for k in n.keywords}
                if fn in ("read_text", "write_text") and "encoding" not in kw:
                    bad.append(f"{name}:{n.lineno} {fn}()")
                elif fn == "open" and isinstance(n.func, ast.Name):
                    mode = n.args[1] if len(n.args) > 1 else next((k.value for k in n.keywords if k.arg == "mode"), None)
                    m = mode.value if isinstance(mode, ast.Constant) else "r"
                    if "b" not in m and "encoding" not in kw and not (isinstance(n.args[0], ast.JoinedStr)
                                                                      and "/proc/" in ast.unparse(n.args[0])):
                        bad.append(f"{name}:{n.lineno} open(..., {m!r})")
        self.assertEqual(bad, [])

    def test_no_unix_only_module_at_load(self):
        import ast
        bad = []
        for name, tree in self.trees():
            for n in tree.body:                          # module level only: a function may import one late
                mods = [a.name for a in n.names] if isinstance(n, ast.Import) else \
                    [n.module] if isinstance(n, ast.ImportFrom) and n.module else []
                bad += [f"{name}:{n.lineno} import {m}" for m in mods if m.split(".")[0] in self.UNIX_MODULES]
        self.assertEqual(bad, [])

    def test_clock_offset_without_linux_clocks(self):
        from unittest import mock
        from o2gapp import launcher
        with mock.patch.object(launcher.time, "clock_gettime_ns", None, create=True), \
                mock.patch.object(launcher, "time", mock.Mock(spec=["monotonic", "time"])):
            self.assertEqual(launcher.clock_offset_ns(), "0")
        self.assertRegex(launcher.clock_offset_ns(), r"^-?\d+$")

    def test_sampler_thread_survives_without_os_nice(self):
        from unittest import mock
        from o2gapp import live
        got = []
        s = live.GpuSampler(got.append, interval=0.01, nvml_factory=lambda: (_ for _ in ()).throw(OSError("no NVML")))
        with mock.patch.object(live.os, "nice", side_effect=AttributeError("nice"), create=True):
            s._stop.set()
            s._loop()                                    # returns: no AttributeError out of the thread


class TestStrings(unittest.TestCase):
    """Every message the app shows or writes for people is in o2gapp/strings.py (window, command line,
    report.md, diagnostics bundle): keys and fields match the code, nothing is left inline."""

    # Calls whose arguments are messages; a bare sentence in them means a message was not moved.
    MESSAGE_CALLS = {"append", "emit", "_row", "_step", "from_settings", "ImportError_", "Unreadable", "print",
                     "write", "Leak", "FileNotFoundError", "row"}
    MODULES = ("backend", "checks", "diagnostics", "doctor", "fileio", "guide", "launcher", "live", "main", "procs",
               "profile_io", "profiles", "report", "results", "safety", "titles")
    # Not messages: TOML text, the run log viewer's text, the error log, shell scripts.
    NOT_MESSAGES = {"profiles.dumps", "backend.runLog", "launcher.plan", "launcher.write_record"}
    NOT_MESSAGE_LISTS = set()
    WORDS = re.compile(r"[A-Za-z]{2,}\s+[A-Za-z]{2,}")      # two words in a row: text for people

    @classmethod
    def setUpClass(cls):
        import ast
        from o2gapp import strings
        cls.ast, cls.S = ast, strings
        app = Path(__file__).resolve().parent.parent
        cls.trees = {m: ast.parse((app / "o2gapp" / f"{m}.py").read_text(encoding="utf-8")) for m in cls.MODULES}

    def fields(self, key):
        import string
        return {f for _, f, _, _ in string.Formatter().parse(self.S.MESSAGES[key]) if f is not None}

    def t_calls(self):
        ast = self.ast
        for mod, tree in self.trees.items():
            for n in ast.walk(tree):
                if isinstance(n, ast.Call) and isinstance(n.func, ast.Name) and n.func.id == "t":
                    yield mod, n

    def test_every_key_used_exists_and_has_its_fields(self):
        ast, bad, used = self.ast, [], 0
        for mod, call in self.t_calls():
            self.assertTrue(call.args, f"{mod}: t() without a key")
            if isinstance(call.args[0], (ast.Name, ast.Subscript)):
                continue                       # key picked from a table of keys: tables are checked when they run
            keys = self.keys_of(call.args[0])
            given = {k.arg for k in call.keywords}
            for k in keys:
                used += 1
                if k not in self.S.MESSAGES:
                    bad.append(f"{mod}:{call.lineno}: unknown key {k}")
                elif given != self.fields(k):
                    bad.append(f"{mod}:{call.lineno}: {k} needs {sorted(self.fields(k))}, gets {sorted(given)}")
        self.assertEqual(bad, [])
        self.assertGreater(used, 150)

    def keys_of(self, node):
        """Keys in t()'s first argument: a constant, or either side of `a if cond else b`."""
        if isinstance(node, self.ast.Constant):
            return [node.value]
        if isinstance(node, self.ast.IfExp):
            return self.keys_of(node.body) + self.keys_of(node.orelse)
        self.fail(f"t() key is not a constant: {self.ast.unparse(node)}")

    def test_every_key_is_used(self):
        ast, found = self.ast, set()
        for tree in self.trees.values():
            found |= {n.value for n in ast.walk(tree) if isinstance(n, ast.Constant) and isinstance(n.value, str)}
        self.assertEqual(sorted(set(self.S.MESSAGES) - found), [])

    def test_no_message_left_inline(self):
        """No text with a space, and no f-string, as an argument of a message call (outside t())."""
        ast, bad = self.ast, []

        def text_of(node):
            if isinstance(node, ast.Constant) and isinstance(node.value, str):
                return node.value
            if isinstance(node, ast.JoinedStr):
                return " ".join(v.value for v in node.values if isinstance(v, ast.Constant))
            return None

        def inline(node, where):
            if isinstance(node, ast.Call):
                return                         # t(), or a call checked on its own (strftime formats and such)
            text = text_of(node)
            if text is not None:
                if self.WORDS.search(text):
                    bad.append(f"{where}:{node.lineno}: {ast.unparse(node)[:70]}")
                return
            for c in ast.iter_child_nodes(node):
                inline(c, where)

        for mod, tree in self.trees.items():
            for fn in ast.walk(tree):
                if not isinstance(fn, (ast.FunctionDef, ast.Module)) or f"{mod}.{getattr(fn, 'name', '')}" in self.NOT_MESSAGES:
                    continue
                body = fn.body if isinstance(fn, ast.FunctionDef) else [s for s in fn.body if not isinstance(
                    s, (ast.FunctionDef, ast.ClassDef))]
                for stmt in body:
                    for n in ast.walk(stmt):
                        if isinstance(n, ast.Call):
                            name = n.func.attr if isinstance(n.func, ast.Attribute) else getattr(n.func, "id", "")
                            on = getattr(getattr(n.func, "value", None), "id", "")
                            if name in self.MESSAGE_CALLS and on not in self.NOT_MESSAGE_LISTS:
                                for a in n.args:
                                    inline(a, f"{mod}.{getattr(fn, 'name', '')}")
                        elif isinstance(n, ast.AugAssign):                # L += ["## Heading", ...]
                            inline(n.value, f"{mod}.{getattr(fn, 'name', '')}")
        self.assertEqual(sorted(set(bad)), [])

    def test_t_is_never_shadowed(self):
        """A local named t in a module that imports t() breaks every message after it in that function."""
        ast, bad = self.ast, []
        for mod, tree in self.trees.items():
            for n in ast.walk(tree):
                if (isinstance(n, ast.Name) and n.id == "t" and isinstance(n.ctx, ast.Store)) or \
                        (isinstance(n, ast.arg) and n.arg == "t"):
                    bad.append(f"{mod}:{n.lineno}")
        self.assertEqual(bad, [])

    def test_every_message_formats(self):
        for k in self.S.MESSAGES:
            text = self.S.t(k, **{f: "X" for f in self.fields(k)})
            self.assertNotIn("{", text, k)
            self.assertEqual(text, text.strip(" \t"), k)

    def test_unknown_key_or_missing_field_raises(self):
        with self.assertRaises(KeyError):
            self.S.t("no.such_key")
        with self.assertRaises(KeyError):
            self.S.t("launch.stop_set")
        self.assertEqual(self.S.t("import.too_long", key="name", limit=80), '"name" is too long (over 80 characters).')

    def test_a_translation_reaches_the_window(self):
        """Swapping a message changes what the app says, with no code change (how a translation would work)."""
        from o2gapp import doctor
        old = dict(self.S.MESSAGES)
        try:
            self.S.MESSAGES["doctor.sum_ok"] = "Prêt : tout est en place."
            self.S.MESSAGES["doctor.sum_errors_n_warn"] = "{warnings} à vérifier, {errors} problèmes à corriger."
            self.assertEqual(doctor.summary([{"state": "ok"}]), ("ok", "Prêt : tout est en place."))
            rows = [{"state": "error"}] * 2 + [{"state": "warn"}]
            self.assertEqual(doctor.summary(rows)[1], "1 à vérifier, 2 problèmes à corriger.")
        finally:
            self.S.MESSAGES.clear()
            self.S.MESSAGES.update(old)

    def test_key_tables(self):
        from o2gapp import doctor, profile_io
        self.assertTrue(set(profile_io.TYPE_NAMES.values()) <= set(self.S.MESSAGES))
        for e in (1, 2):
            for w in (0, 1):
                rows = [{"state": "error"}] * e + [{"state": "warn"}] * w
                self.assertNotIn("{", doctor.summary(rows)[1])

    def test_exact_texts_kept(self):
        from o2gapp import profiles, procs
        self.assertEqual(profiles.PACER_NOTES["ema"], "Smoother, but may be covered by a third-party patent. "
                         "Not reviewed by a lawyer. Use at your own risk.")
        self.assertIn("docs/app-windows.md", procs.NOT_ON_WINDOWS)


class TestHomeGuard(unittest.TestCase):
    """The guard that fails the run when a test writes into the real app folders."""

    def test_detects_added_changed_removed(self):
        import homeguard
        with tempfile.TemporaryDirectory() as t:
            h = Path(t)
            self.assertEqual(homeguard.snapshot(h), {})
            a = homeguard.snapshot(h)
            st = h / ".local/state/open2gpu"
            st.mkdir(parents=True)
            (st / "errors.log").write_text("x")
            b = homeguard.snapshot(h)
            self.assertIn(f"added {st / 'errors.log'}", homeguard.changes(a, b))
            (st / "errors.log").write_text("xy")
            c = homeguard.snapshot(h)
            self.assertEqual(homeguard.changes(b, c), [f"changed {st / 'errors.log'}"])
            (st / "errors.log").unlink()
            self.assertEqual(homeguard.changes(c, homeguard.snapshot(h)), [f"removed {st / 'errors.log'}"])
            self.assertIn("REAL APP FOLDERS", homeguard.report(a, b))
            self.assertEqual(homeguard.report(b, b), "")

    def test_real_home_is_not_the_test_home(self):
        import homeguard
        if ON_WINDOWS:                                       # %APPDATA% and %LOCALAPPDATA% from the shell
            self.assertEqual([p.name for p in homeguard.watched()], ["open2gpu"] * 2)
            return
        self.assertNotEqual(homeguard.real_home(), Path(tempfile.gettempdir()))
        self.assertEqual([p.name for p in homeguard.watched()], ["open2gpu"] * 3)


if __name__ == "__main__":
    unittest.main()
