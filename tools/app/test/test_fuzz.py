# SPDX-License-Identifier: MIT
"""Garbage in the app's files: settings, game profiles, title profiles, run folders (run.json, frames.csv, logs)
and the stop and GPU1 marker files, each truncated, huge, binary, a link (to nothing, to itself, to a device),
a pipe, a folder or unreadable, plus seeded random damage. The app never raises, never waits on a pipe, refuses
two-GPU work when it cannot tell whether a marker is set, and never shows a frame figure its own frame log does
not hold. No GPU, no window, no real file outside a temporary folder."""
import contextlib
import json
import os
import random
import re
import signal
import stat
import subprocess
import sys
import tempfile
import time
import unittest
from contextlib import contextmanager
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.dont_write_bytecode = True
import py312paths                               # noqa: E402
py312paths.install()
from test_app import Base, linux_only          # noqa: E402
from test_unlock_day import CLAIM              # noqa: E402

SEED = 20261208
ROUNDS = 120
ROOT = hasattr(os, "geteuid") and os.geteuid() == 0     # root reads chmod 000 files: those cases skip


def claims(texts, *roots):
    """Texts that claim a measurement, with the temporary folders' names taken out first: a random temp name
    such as "tmp9x2" or a TMPDIR like ".../t9x" is no claim."""
    names = sorted({str(r) for r in roots} | {str(Path(r).resolve()) for r in roots} | {tempfile.gettempdir()},
                   key=len, reverse=True)
    out = []
    for x in texts:
        for n in names:
            x = x.replace(n, "<tmp>")
        if CLAIM.search(x):
            out.append(x)
    return out


def unlock(p):
    """chmod 700 again, if the temporary folder is still there (cleanups run after it is removed)."""
    with contextlib.suppress(OSError):
        p.chmod(0o700)


class Hang(BaseException):
    """Raised by no_hang(); not an OSError, so no `except OSError` in the app can swallow it."""


@contextmanager
def no_hang(seconds=20):
    """Fail (instead of waiting for ever) when the block takes longer than `seconds`: a reader stuck on a pipe."""
    def boom(*_):
        raise Hang(f"still waiting after {seconds} s (a read that blocks?)")
    old = signal.signal(signal.SIGALRM, boom)
    signal.alarm(seconds)
    try:
        yield
    finally:
        signal.alarm(0)
        signal.signal(signal.SIGALRM, old)


def mutants(good, rng, n=ROUNDS):
    """`n` damaged copies of the bytes `good`: cut short, bytes changed, bytes put in, bytes taken out, lines
    swapped, random bytes, deep nesting, very long."""
    out = []
    for i in range(n):
        b = bytearray(good)
        how = i % 8
        if how == 0:
            b = b[:rng.randrange(len(b) + 1)]
        elif how == 1:
            for _ in range(rng.randint(1, 8)):
                b[rng.randrange(len(b))] = rng.randrange(256)
        elif how == 2:
            at = rng.randrange(len(b) + 1)
            b[at:at] = bytes(rng.randrange(256) for _ in range(rng.randint(1, 40)))
        elif how == 3:
            at = rng.randrange(len(b))
            del b[at:at + rng.randint(1, 30)]
        elif how == 4:
            lines = bytes(b).split(b"\n")
            rng.shuffle(lines)
            b = bytearray(b"\n".join(lines))
        elif how == 5:
            b = bytearray(rng.randbytes(rng.randint(0, 4096)))
        elif how == 6:
            b = bytearray(rng.choice([b"a = ", b"", b"x = {"]) + rng.choice([b"[", b"{", b"[{"]) * rng.randint(500, 60000))
        else:
            b = bytearray(good * rng.randint(200, 4000))
        out.append(bytes(b))
    return out


class Specials:
    """Things that are not a plain file, put at `path` (whatever was there is removed first: a case that failed
    half-way must not leave a pipe that the next case then writes to and waits on)."""

    @staticmethod
    def make(kind, path, root):
        path = Path(path)
        Specials.clear(path)
        if kind == "fifo":
            os.mkfifo(path)
        elif kind == "dangling":
            path.symlink_to(root / "nothing-here")
        elif kind == "loop":
            path.symlink_to(path)
        elif kind == "dev_zero":
            path.symlink_to("/dev/zero")
        elif kind == "fifo_link":
            f = root / f"fifo-{path.name}"
            Specials.clear(f)
            os.mkfifo(f)
            path.symlink_to(f)
        elif kind == "folder":
            path.mkdir()
        elif kind == "unreadable":
            path.write_text("x = 1\n")
            path.chmod(0)
        elif kind == "empty":
            path.write_bytes(b"")
        elif kind == "huge":
            with open(path, "wb") as f:
                f.truncate(3 << 20)                      # 3 MiB of zero bytes, sparse
        else:
            raise ValueError(kind)

    KINDS = ("fifo", "dangling", "loop", "dev_zero", "fifo_link", "folder", "unreadable", "empty", "huge")

    @staticmethod
    def clear(path):
        """Remove whatever is at `path` (a link itself, not its target); nothing there is fine."""
        p = Path(path)
        try:
            mode = os.lstat(p).st_mode
        except FileNotFoundError:
            return
        if stat.S_ISDIR(mode):
            p.chmod(0o700)
            for n in os.listdir(p):
                Specials.clear(p / n)
            p.rmdir()
        else:
            p.unlink()


@linux_only("pipes, links to /dev/zero and chmod 000 are POSIX")
class TestFuzzSettingsAndProfiles(Base):
    """settings.toml and a game profile, damaged every way: loading, repair, the Health check, the guide and the
    launch plan never raise or wait, and the pages claim no measurement."""

    def setUp(self):
        super().setUp()
        from o2gapp import paths, profiles
        self.s0 = self.fake_build()
        profiles.save_settings(self.s0)
        self.good_settings = paths.settings_file().read_bytes()
        self.assertEqual(profiles.save_profile(profiles.Profile(id="game", name="Game", kind="native",
                                                                command="true", enabled=True)), [])
        self.pfile = paths.profiles_dir() / "game.toml"
        self.good_profile = self.pfile.read_bytes()

    def tearDown(self):
        for f in (self.root / "c").rglob("*"):
            with contextlib.suppress(OSError):
                if not f.is_symlink():
                    f.chmod(0o700 if f.is_dir() else 0o600)
        super().tearDown()

    def everything(self):
        """What the app does with these files on start and on every page: must not raise."""
        from o2gapp import doctor, guide, launcher, profiles
        s = profiles.load_settings()
        ps = profiles.load_profiles()
        found = profiles.repair(stamp="F")
        s = profiles.load_settings()
        rows = doctor.run(s)
        g = guide.steps(s)
        for p in profiles.load_profiles() + ps:
            profiles.problems(p)
            launcher.plan(p, s, now=time.time())
        texts = [x["text"] for x in g["steps"]] + [r["text"] for r in rows]
        self.assertEqual(claims(texts, self.root), [])
        return found

    def reset(self):
        from o2gapp import paths
        for f in list(paths.config_dir().rglob("*.broken-*")):
            Specials.clear(f)
        for f in (paths.settings_file(), self.pfile):
            Specials.clear(f)
        paths.settings_file().write_bytes(self.good_settings)
        self.pfile.write_bytes(self.good_profile)

    def test_random_damage(self):
        from o2gapp import paths
        rng = random.Random(SEED)
        for target, good in ((paths.settings_file(), self.good_settings), (self.pfile, self.good_profile)):
            for i, data in enumerate(mutants(good, rng)):
                with self.subTest(file=target.name, case=i), no_hang():
                    self.reset()
                    target.write_bytes(data)
                    self.everything()

    def test_values_of_every_type(self):
        """Each known key set to text with NUL, a number, a list, a table, a date, a huge string, and paths that
        cannot be looked at: a name over 255 bytes, a path over 4096 bytes, a home folder that is not there, a
        file used as a folder, a link loop, a folder that may not be read. None of these depends on the temporary
        folder's name or length (the long ones are long on their own, the others are relative to `locked`)."""
        from o2gapp import paths, profiles
        locked = self.root / "locked"
        locked.mkdir()
        (locked / "x").write_text("")
        loop = self.root / "loop"
        loop.symlink_to(loop)
        weird = ['"a\\u0000b"', "1e309", "-0", "[1, [2]]", "{ a = 1 }", "1979-05-27T07:32:00Z", '"' + "x" * 5000 + '"',
                 '"/' + "y" * 300 + '/z"', '"' + "/abcdefgh" * 600 + '"', '"~no-such-user-o2g/x"', '"~no-such-user-o2g"',
                 f'"{paths.settings_file() / "x"}"', f'"{loop}/x"', f'"{locked}/x"', f'"{locked}"',
                 "true", '"../../.."', '"~"', '""']
        locked.chmod(0)
        self.addCleanup(unlock, locked)
        skeys = list(profiles.Settings().to_dict())
        pkeys = list(profiles.Profile().to_dict())
        for target, keys in ((paths.settings_file(), skeys), (self.pfile, pkeys)):
            for k in keys:
                for v in weird:
                    with self.subTest(file=target.name, key=k, value=v[:20]), no_hang():
                        self.reset()
                        target.write_text(f"{k} = {v}\n", encoding="utf-8")
                        self.everything()

    def test_not_a_plain_file(self):
        from o2gapp import paths
        for target in (paths.settings_file(), self.pfile):
            for kind in Specials.KINDS:
                if kind == "unreadable" and ROOT:
                    continue
                with self.subTest(file=target.name, kind=kind), no_hang():
                    self.reset()
                    Specials.clear(target)
                    Specials.make(kind, target, self.root)
                    found = self.everything()
                    if kind in ("fifo", "fifo_link", "dev_zero"):
                        self.assertEqual(len(found), 1, found)              # set aside, with the reason
                        self.assertTrue(any(w in found[0]["why"] for w in ("not a regular file", "larger than")),
                                        found)


@linux_only("pipes, links to /dev/zero and chmod 000 are POSIX")
class TestFuzzTitles(Base):
    def test_title_file_damaged(self):
        from o2gapp import titles
        f = titles.file_path()
        f.parent.mkdir(parents=True, exist_ok=True)
        good = (b'format = 1\n[[titles]]\nname = "Example"\nexe = "example.exe"\napi = "d3d11"\n'
                b'state = "untested"\n')
        rng = random.Random(SEED + 1)
        for i, data in enumerate(mutants(good, rng, 60)):
            with self.subTest(case=i), no_hang():
                f.write_bytes(data)
                out = titles.load()
                self.assertIsInstance(out["titles"], list)
        for kind in Specials.KINDS:
            if kind == "unreadable" and ROOT:
                continue
            with self.subTest(kind=kind), no_hang():
                Specials.clear(f)
                Specials.make(kind, f, self.root)
                out = titles.load()
                self.assertEqual(out["titles"], [])
                titles.current()


GOOD_FRAMES = "frame,present_ns,gpu\n" + "".join(f"{i},{1_000_000_000 + i * 16_000_000},{i % 2}\n" for i in range(30))


@linux_only("pipes, links to /dev/zero and chmod 000 are POSIX")
class TestFuzzRunFolders(Base):
    """Run folders the app did not write, or that a crash or a hand cut short: the Runs list, the report, the
    Live page's frame reader and the run log never raise or wait, and no figure appears that the run's own frame
    log does not hold."""

    def setUp(self):
        super().setUp()
        from o2gapp import paths
        self.runs = paths.runs_dir()
        self.n = 0

    def tearDown(self):
        for f in self.runs.rglob("*"):
            with contextlib.suppress(OSError):
                if not f.is_symlink():
                    f.chmod(0o700 if f.is_dir() else 0o600)
        super().tearDown()

    def folder(self, rec=None, frames=GOOD_FRAMES):
        self.n += 1
        d = self.runs / f"20261208-{self.n:06d}-fz"
        d.mkdir(parents=True)
        if frames is not None:
            (d / "frames.csv").write_text(frames)
        (d / "log.txt").write_text("hello\n")
        if rec is not None:
            r = {"id": d.name, "dir": str(d), "profile_id": "fz", "profile_name": "Fuzz", "kind": "native",
                 "enabled": True, "split": "1:1", "state": "ended", "started": 1765000000.0, "ended": 1765000060.0,
                 "exit_code": 0, "frames_csv": str(d / "frames.csv"), "guard_pre_rc": 0, "guard_rc": 0, "pid": 0}
            r.update(rec)
            (d / "run.json").write_text(json.dumps(r))
        return d

    def look(self, d=None):
        """Everything that reads run folders; returns the runs list."""
        from o2gapp import launcher, report
        from o2gapp.strings import t
        recs = launcher.list_runs()
        for r in recs:
            self.assertIsInstance(r, dict)
            self.assertEqual(Path(r["dir"]).parent, self.runs)                 # never a folder elsewhere
            fs = r.get("frame_summary") or {}
            self.assertTrue(launcher._summary_ok(fs), fs)
        for sub in ([d] if d else sorted(self.runs.iterdir())):
            try:
                text = report.build(sub)
            except FileNotFoundError:
                continue
            frames = text.split("## " + t("rpt.h_frames"), 1)[1].split("\n## ", 1)[0]
            self.assertNotIn("999", frames)                    # no made-up figure in the frame section
        launcher.gap_problem("test")
        return recs

    def summary_of(self, d):
        from o2gapp import launcher
        rec = next(r for r in launcher.list_runs() if r["id"] == d.name)
        return rec.get("frame_summary") or {}

    def test_run_json_damaged(self):
        rng = random.Random(SEED + 2)
        d = self.folder({})
        good = (d / "run.json").read_bytes()
        for i, data in enumerate(mutants(good, rng)):
            with self.subTest(case=i), no_hang():
                (d / "run.json").write_bytes(data)
                self.look(d)
        for data in (b"[]", b"null", b'"x"', b"1e999", b"[" * 100000, b"{" * 100000, b'{"a": NaN}',
                     b"\xef\xbb\xbf{}", b"{}" * 1000, b'{"state": "running", "pid": 1, "pid_start": 0}'):
            with self.subTest(data=data[:20]), no_hang():
                (d / "run.json").write_bytes(data)
                self.look(d)

    def test_every_field_with_every_type(self):
        """Each field of run.json set to a value of another type: read, shown and reported without a crash; a
        damaged record is never written back."""
        from o2gapp import launcher
        values = [None, True, -1, 2 ** 70, 1e308, float("inf"), float("nan"), "", "x\0y", "999", [], [1], {},
                  {"avg_fps": 999}, "/dev/zero", "../../etc"]
        fields = ["id", "dir", "profile_id", "profile_name", "kind", "enabled", "split", "state", "started", "ended",
                  "exit_code", "frames_csv", "guard_pre_rc", "guard_rc", "pid", "pid_start", "hidden", "refused",
                  "pacer_result", "stopped_by_user", "simulated", "frame_summary", "prefix", "wineserver", "guard"]
        for k in fields:
            for v in values:
                with self.subTest(field=k, value=repr(v)[:20]), no_hang():
                    for sub in list(self.runs.iterdir()):
                        for f in sub.iterdir():
                            f.unlink()
                        sub.rmdir()
                    d = self.folder({k: v, "state": "ended"} if k != "state" else {k: v})
                    raw = (d / "run.json").read_bytes()
                    recs = self.look(d)
                    self.assertEqual(len(recs), 1)
                    if recs[0].get("damaged"):
                        self.assertEqual((d / "run.json").read_bytes(), raw)    # kept as it was
                    self.assertEqual(launcher.read_record(d)["id"], d.name)

    def test_made_up_figures_are_not_shown(self):
        """A record whose frame figures do not have the shape the app writes: they are dropped, and the figures
        come from the run's own frame log, or are 'not measured'."""
        from o2gapp import launcher
        for fs in ({"avg_fps": 999.0}, {"frames": 999, "avg_fps": "999"}, {"frames": "999"},
                   {"frames": 1, "avg_fps": 999.0, "low1_fps": 999.0, "max_ms": 1.0, "share": []},
                   {"frames": 999, "avg_fps": 999.0, "low1_fps": 1.0, "max_ms": 1.0, "share": [{"gpu": 0, "pct": 999}]},
                   [999], "999 fps"):
            with self.subTest(fs=repr(fs)[:30]):
                d = self.folder({"frame_summary": fs}, frames=None)
                self.assertEqual(self.summary_of(d), {})
                self.look(d)
                d2 = self.folder({"frame_summary": fs})
                self.assertEqual(self.summary_of(d2)["frames"], 30)              # from its frames.csv
        # a record pointing at a frame log elsewhere reads the run's own folder instead
        other = self.root / "elsewhere.csv"
        other.write_text("frame,present_ns,gpu\n" + "".join(f"{i},{i * 1_000_000},0\n" for i in range(999)))
        d = self.folder({"frames_csv": str(other)}, frames=None)
        self.assertEqual(self.summary_of(d), {})
        d = self.folder({"frames_csv": "/dev/zero"})
        self.assertEqual(self.summary_of(d), {})
        self.assertEqual(launcher.read_record(d)["frames_csv"], str(d / "zero"))
        d = self.folder({"frames_csv": str(self.root / "moved" / "frames.csv")})     # a runs folder that moved
        self.assertEqual(self.summary_of(d)["frames"], 30)

    def test_frame_log_damaged(self):
        from o2gapp import live
        base = GOOD_FRAMES
        cases = {
            "cut off mid-line": (base + "30,1000480", 30),
            "cut off mid-number": (base[:-3], 29),
            "binary": ("frame,present_ns,gpu\n" + "\0\xff" * 500, 0),
            "line without a newline, 3 MiB": (base + "9" * (3 << 20), 30),
            "very long line in the middle": (base + "x" * 100000 + "\n31,2000000000,0\n", 31),
            "time going back": (base + "30,5,0\n31,6,1\n", 30),
            "same time twice": (base + f"30,{1_000_000_000 + 29 * 16_000_000},0\n", 30),
            "wrong number of columns": (base + "30,1500000000\n31,1600000000,0,7\n", 30),
            "negative and past 64 bits": (base + "30,-5,0\n31,99999999999999999999999,0\n", 30),
            "gpu out of range": (base + "30,1500000000,9999\n", 30),
            "header only": ("frame,present_ns,gpu\n", 0),
            "no header": ("1,2,3\n4,5,6\n", 0),
            "empty": ("", 0),
        }
        for name, (text, frames) in cases.items():
            with self.subTest(name), no_hang():
                d = self.folder({}, frames=text)
                self.assertEqual(self.summary_of(d).get("frames", 0), frames)
                self.look(d)
                tail = live.FramesTail(str(d / "frames.csv"))
                tail.poll()
                tail.stats()
        rng = random.Random(SEED + 3)
        for i, data in enumerate(mutants(base.encode(), rng, 60)):
            with self.subTest(case=i), no_hang():
                d = self.folder({}, frames=None)
                (d / "frames.csv").write_bytes(data)
                fs = self.summary_of(d)
                self.assertLessEqual(fs.get("frames", 0), max(30, data.count(b"\n")))
                self.look(d)

    def test_not_a_plain_file(self):
        """run.json, frames.csv, log.txt, env.txt and argv.txt as a pipe, a link to /dev/zero, a folder, ..."""
        from o2gapp import live, overlay, report
        for name in ("run.json", "frames.csv", "log.txt", "env.txt", "argv.txt", "SIMULATED"):
            for kind in Specials.KINDS:
                if kind == "unreadable" and ROOT:
                    continue
                with self.subTest(file=name, kind=kind), no_hang():
                    d = self.folder({})
                    Specials.clear(d / name)
                    Specials.make(kind, d / name, d)
                    recs = self.look(d)
                    if name == "frames.csv" and kind != "empty":
                        self.assertEqual(self.summary_of(d), {})
                    if name == "run.json" and kind != "empty":
                        self.assertNotIn(d.name, [r["id"] for r in recs])
                    tail = live.FramesTail(str(d / "frames.csv"))
                    tail.poll()
                    ft = overlay.FeedTail(str(d / "frames.csv"), overlay.OverlayModel(enabled=True))
                    ft.poll()
                    with contextlib.suppress(FileNotFoundError):
                        report.build(d)

    def test_runs_folder_itself(self):
        """Stray files, links and pipes next to the run folders."""
        from o2gapp import launcher
        self.folder({})
        (self.runs / "stray.txt").write_text("x")
        os.mkfifo(self.runs / "pipe")
        (self.runs / "link-to-root").symlink_to("/")
        (self.runs / "dangling").symlink_to(self.root / "none")
        (self.runs / "loop").symlink_to(self.runs / "loop")
        with no_hang():
            self.assertEqual(len(launcher.list_runs()), 1)


@linux_only("pipes, links to /dev/zero and chmod 000 are POSIX")
class TestFuzzRunsInTheApp(Base):
    """The same damaged run folders through the app's backend (offscreen Qt, a fake GPU reader): the Runs list,
    the Live page's run, the run log and the report export never raise, and no figure is made up."""

    def setUp(self):
        super().setUp()
        from test_backend import HAVE_QT, QT_ERROR, qt_app
        if not HAVE_QT:
            self.skipTest(f"PySide6 cannot load: {QT_ERROR}")
        from fakegpu import FakeNvml
        from o2gapp import live
        self.qapp = qt_app()
        self._nvml = live.Nvml
        FakeNvml.mode = "ok"
        live.Nvml = FakeNvml                # never the real driver
        self.b = None

    def tearDown(self):
        from o2gapp import live, main
        if self.b is not None:
            main.close_window(self.qapp, {"backend": self.b})
        live.Nvml = self._nvml
        super().tearDown()

    def test_backend_with_damaged_runs(self):
        from o2gapp import paths
        from o2gapp.backend import Backend
        runs = paths.runs_dir()
        rng = random.Random(SEED + 5)
        good = {"profile_id": "fz", "profile_name": "Fuzz", "kind": "native", "enabled": True, "split": "1:1",
                "state": "ended", "started": 1765000000.0, "ended": 1765000060.0, "exit_code": 0, "guard_rc": 0,
                "pid": 0}
        values = [None, True, -1, 2 ** 70, 1e308, "x\0y", "999", [], {}, {"avg_fps": 999}]
        for i in range(40):
            d = runs / f"20261208-{i:06d}-fz"
            d.mkdir(parents=True)
            rec = dict(good, id=d.name, dir=str(d), frames_csv=str(d / "frames.csv"))
            for k in rng.sample(sorted(rec), rng.randint(1, 4)):
                rec[k] = rng.choice(values)
            (d / "run.json").write_text(json.dumps(rec))
            (d / "frames.csv").write_text(GOOD_FRAMES if i % 3 else GOOD_FRAMES[:rng.randrange(len(GOOD_FRAMES))])
            Specials.make(rng.choice(("fifo", "dev_zero", "empty", "huge", "folder")), d / "log.txt", d)
            Specials.make(rng.choice(("fifo", "dev_zero", "empty", "dangling")), d / "env.txt", d)
        with no_hang(60):
            self.b = Backend(reduced_motion=True)
            self.b._load_runs(adopt=True)
            self.assertEqual(len(self.b.runs), 40)
            for r in self.b.runs:
                self.assertIsInstance(r["summary"], str)
                self.b.showRun(r["id"])
                live = self.b.live
                self.assertLessEqual(live.get("frames", 0), 30)
                self.b.runLog(r["id"])
                self.b.exportReport(r["id"])
                self.assertIsInstance(self.b.overlay, dict)


@linux_only("the stop file's shell check and pipes are POSIX")
class TestFuzzStopFile(Base):
    """GPU_STOP, GPU1_IN_VM, GPU1_VM_ONLY and GPU1_TOUCH_OK as anything at all: a marker counts as set whenever
    something is at its name or its place cannot be looked at (fail closed), in the app and in the run script."""

    def setUp(self):
        super().setUp()
        from o2gapp import profiles
        self.t = self.root / "testing"
        (self.t / "tools").mkdir(parents=True)
        self.guard = self.t / "tools" / "guard.sh"
        self.guard.write_text("#!/bin/sh\nexit 0\n")
        self.guard.chmod(0o755)
        self.s = self.fake_build()
        self.s.gpu_guard = str(self.guard)
        self.on = profiles.Profile(id="on", name="On", kind="native", command="true", enabled=True)
        self.off = profiles.Profile(id="off", name="Off", kind="native", command="true", enabled=False)

    def tearDown(self):
        with contextlib.suppress(OSError):
            self.t.chmod(0o755)
        for f in self.t.rglob("*"):
            with contextlib.suppress(OSError):
                if not f.is_symlink():
                    f.chmod(0o700 if f.is_dir() else 0o600)
        super().tearDown()

    def pages(self):
        from o2gapp import checks, diagnostics, doctor, guide
        rows = {r["id"]: r for r in doctor.run(self.s)}
        g = guide.steps(self.s)
        checks.stop_file_state(self.s)
        checks.gpu1_vm_state(self.s)
        diagnostics._rd(str(self.t / "GPU_STOP"), 8192)
        texts = [x["text"] for x in g["steps"]] + [r["text"] for r in rows.values()]
        self.assertEqual(claims(texts, self.root), [])
        return rows

    def script_refuses(self, marker):
        """The run script's own check for the marker, run alone in sh (nothing else of the script runs)."""
        from o2gapp import launcher
        pl = launcher.plan(self.off, self.s, now=time.time(), check=False)
        lines = [x for x in pl.script.splitlines() if x.startswith("if [ -e ") and str(marker) in x]
        self.assertEqual(len(lines), 1, pl.script)
        r = subprocess.run(["sh", "-c", lines[0] + "\nexit 0"], capture_output=True, text=True, timeout=10)
        return r.returncode == launcher.REFUSED_EXIT

    def test_each_marker_as_anything(self):
        from o2gapp import launcher, live
        for name, key in (("GPU_STOP", "launch.stop_set"), ("GPU1_IN_VM", "gpu1_in_vm"), ("GPU1_VM_ONLY", "gpu1_in_vm")):
            for kind in Specials.KINDS:
                m = self.t / name
                with self.subTest(marker=name, kind=kind), no_hang():
                    Specials.make(kind, m, self.root)
                    for p in (self.on, self.off):
                        errs = launcher.plan(p, self.s, now=time.time()).errors
                        self.assertTrue(any(name in e for e in errs), (name, kind, errs))
                    rows = self.pages()
                    if name == "GPU_STOP":
                        sampler = live.GpuSampler(lambda rows: None, stop_file=lambda: str(m),
                                                  nvml_factory=lambda **kw: None)     # never started
                        self.assertTrue(sampler.stop_set())
                    else:
                        self.assertNotIn("gpu1_touch", rows)                    # GPU1 not looked at
                    self.assertTrue(self.script_refuses(m), (name, kind))
                    Specials.clear(m)
            # nothing there: not set, and the script lets the run go on
            self.assertFalse(self.script_refuses(self.t / name))

    def test_testing_folder_cannot_be_looked_at(self):
        """The folder holding the markers is unreadable: every marker counts as set, so nothing starts."""
        if ROOT:
            self.skipTest("root reads any folder")
        from o2gapp import checks, launcher
        self.t.chmod(0)
        try:
            self.assertTrue(checks.stop_file_state(self.s)["set"])
            self.assertTrue(launcher.plan(self.off, self.s, now=time.time()).errors)
            with no_hang():
                self.pages()
        finally:
            self.t.chmod(0o755)

    def test_first_gpu1_check_as_anything(self):
        """GPU1_TOUCH_OK and the boot id file damaged: never 'passed', so no two-GPU launch; never a wait."""
        from o2gapp import launcher
        (self.t / "tools" / "pair-refuse.sh").write_text("#!/bin/sh\n")
        boot = self.root / "boot_id"
        boot.write_text("11111111-2222-3333-4444-555555555555\n")
        old = os.environ.get("O2G_BOOT_ID_FILE")
        os.environ["O2G_BOOT_ID_FILE"] = str(boot)
        try:
            ok = self.t / "GPU1_TOUCH_OK"
            for kind in Specials.KINDS:
                with self.subTest(file="GPU1_TOUCH_OK", kind=kind), no_hang():
                    Specials.make(kind, ok, self.root)
                    self.assertNotEqual(launcher.touch_state(str(self.guard))["state"], "ok")
                    self.assertTrue(launcher.plan(self.on, self.s, now=time.time()).errors)
                    self.assertEqual(launcher.plan(self.off, self.s, now=time.time()).errors, [])
                    self.pages()
                    Specials.clear(ok)
            rng = random.Random(SEED + 4)
            good = b"kind=enumerate\nboot_id=11111111-2222-3333-4444-555555555555\nresult=PASS\n"
            for i, data in enumerate(mutants(good, rng, 60)):
                with self.subTest(case=i), no_hang():
                    ok.write_bytes(data)
                    st = launcher.touch_state(str(self.guard))["state"]
                    lines = data.decode("utf-8", "replace").splitlines()
                    self.assertEqual(st == "ok", "boot_id=11111111-2222-3333-4444-555555555555" in lines, data[:80])
            ok.write_bytes(good)
            for kind in Specials.KINDS:
                with self.subTest(file="boot_id", kind=kind), no_hang():
                    Specials.clear(boot)
                    Specials.make(kind, boot, self.root)
                    self.assertNotEqual(launcher.touch_state(str(self.guard))["state"], "ok")
            Specials.clear(boot)
            boot.write_text("11111111-2222-3333-4444-555555555555\n")
            self.assertEqual(launcher.touch_state(str(self.guard))["state"], "ok")     # and the good file passes
        finally:
            os.environ.pop("O2G_BOOT_ID_FILE", None) if old is None else os.environ.__setitem__("O2G_BOOT_ID_FILE", old)

    def test_stop_reason_in_the_diagnostics(self):
        """The diagnostics copy the stop file's reason: a pipe or /dev/zero there gives no wait and a short text."""
        from o2gapp import diagnostics
        for kind in ("fifo", "dev_zero", "huge", "folder"):
            with self.subTest(kind=kind), no_hang():
                Specials.make(kind, self.t / "GPU_STOP", self.root)
                self.assertLessEqual(len(diagnostics._rd(str(self.t / "GPU_STOP"), 8192)), 8192)
                Specials.clear(self.t / "GPU_STOP")


class TestPathProbes(Base):
    """fileio's path probes answer "not there" for any path that cannot be looked at, on every Python; the app's
    own code uses them, not Path.is_file() and friends (which raise on Python 3.12, see test/py312paths.py)."""

    def bad_paths(self):
        locked = self.root / "locked"
        locked.mkdir()
        (locked / "x").write_text("")
        locked.chmod(0)
        self.addCleanup(unlock, locked)
        loop = self.root / "loop"
        loop.symlink_to(loop)
        f = self.root / "file"
        f.write_text("")
        return ["x" * 300, "/" + "y" * 300 + "/z", "/abcdefgh" * 600, "a\0b", "~no-such-user-o2g/x",
                f / "x", loop, loop / "x", locked / "x", locked / "x" / "y"]

    def test_the_312_checks_are_in_place(self):
        """The test run uses Python 3.12's pathlib checks, whatever Python runs it."""
        import errno
        import py312paths
        self.assertTrue(py312paths.installed())
        with self.assertRaises(OSError) as e:
            Path("x" * 300).is_file()
        self.assertEqual(e.exception.errno, errno.ENAMETOOLONG)
        with self.assertRaises(OSError):
            Path("/" + "y" * 300 + "/z").exists()
        self.assertFalse(Path(self.root / "nothing").exists())             # "not there" is still just False
        if not ROOT:
            self.bad_paths()
            with self.assertRaises(PermissionError):
                (self.root / "locked" / "x").is_file()

    def test_probes_never_raise(self):
        from o2gapp import fileio
        for p in self.bad_paths():
            with self.subTest(path=str(p)[:40]):
                self.assertIsNone(fileio.stat_of(p))
                if p != self.root / "loop":                       # the link itself is there
                    self.assertIsNone(fileio.stat_of(p, follow=False))
                for probe in (fileio.exists, fileio.is_file, fileio.is_dir, fileio.can_run):
                    self.assertFalse(probe(p), probe.__name__)
                self.assertEqual(fileio.listdir(p), [])
                self.assertEqual(fileio.glob(p, "*.toml"), [])
                self.assertIsInstance(fileio.resolve(p), Path)
                self.assertIsInstance(fileio.expand(p), Path)
                self.assertIsNone(fileio.which(str(p)))
        self.assertTrue(fileio.is_link(self.root / "loop"))
        self.assertTrue(fileio.marker_set("x" * 300))                       # cannot tell: set (fail closed)
        if not ROOT:
            self.assertTrue(fileio.marker_set(self.root / "locked" / "x"))
        self.assertFalse(fileio.marker_set(self.root / "file" / "x"))         # under a file: nothing can be there
        self.assertEqual(fileio.expand("~no-such-user-o2g/x"), Path("~no-such-user-o2g/x"))
        self.assertEqual(fileio.expand("~/x"), Path.home() / "x")
        self.assertIsNotNone(fileio.free_bytes("/" + "y" * 300 + "/z"))      # the nearest folder that is there

    def test_the_app_code_uses_the_probes(self):
        """No Path.is_file() / is_dir() / exists() / is_symlink() / expanduser() / resolve() in the app's code
        outside fileio.py: each would crash on Python 3.12 for a name it cannot look at."""
        app = Path(__file__).resolve().parent.parent / "o2gapp"
        rx = re.compile(r"\.(is_file|is_dir|exists|is_symlink|expanduser|resolve)\(\)")
        allowed = {("paths.py", "Path(__file__).resolve().parent.parent")}         # the app's own folder
        found = []
        for f in sorted(app.glob("*.py")):
            if f.name == "fileio.py":
                continue
            for i, line in enumerate(f.read_text(encoding="utf-8").splitlines(), 1):
                if rx.search(line) and not any(f.name == a and b in line for a, b in allowed):
                    found.append(f"{f.name}:{i}: {line.strip()}")
        self.assertEqual(found, [])


if __name__ == "__main__":
    unittest.main()
