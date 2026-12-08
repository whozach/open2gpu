# SPDX-License-Identifier: MIT
"""GPU1_IN_VM: while the file exists, GPU1 is handed to a virtual machine (vfio-pci). Nothing from the app
touches GPU1 and no run starts. Checked here, CPU only, with a made-up sysfs tree and fake NVML:
  - every launch kind is refused at planning, and run.sh refuses when the file appears after planning;
  - the GPU sampler opens for GPU0 alone (factory(gpu0_only=True)) and never asks about GPU1, even from a
    factory that lists it; it switches when the file appears or goes;
  - the health check, the setup guide, the Settings checks and o2gbench's sysfs reader read no file of GPU1
    (nor its port's link files); a control run without the file shows the same code does read them;
  - the GPU state for the window is "vm", outranked only by GPU_STOP and a GPU that does not answer.
Run from tools/app:  python3 -m unittest test.test_gpu1_vm
"""
import builtins
from contextlib import contextmanager
import os
import sys
import threading
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.dont_write_bytecode = True
from test_app import Base, linux_only, LINUX_STARTS          # noqa: E402

GPU1 = "0000:07:00.0"
GPU1_PORT = "0000:00:02.2"           # the port above GPU1 in fakegpu.make_sysfs


def touches_gpu1(path):
    p = str(path)
    return GPU1 in p or (GPU1_PORT in p and "link" in p)


@contextmanager
def watch_files():
    """Every path opened, stat'ed, listed, resolved or read as a link while inside: a list of str."""
    seen = []
    saved = {}

    def wrap(mod, name):
        f = getattr(mod, name)
        saved[(mod, name)] = f

        def w(path, *a, **k):
            if isinstance(path, (str, bytes, os.PathLike)):
                seen.append(os.fsdecode(path))
            return f(path, *a, **k)
        setattr(mod, name, w)
    for mod, name in ((builtins, "open"), (os, "stat"), (os, "lstat"), (os, "listdir"), (os, "readlink"),
                      (os, "scandir"), (os.path, "realpath"), (os.path, "exists"), (os.path, "isfile"),
                      (os.path, "isdir")):
        wrap(mod, name)
    try:
        yield seen
    finally:
        for (mod, name), f in saved.items():
            setattr(mod, name, f)


class TestGpu1InVm(Base):
    def setUp(self):
        super().setUp()
        self.vm = self.root / "testing" / "GPU1_IN_VM"
        self.vm.parent.mkdir(parents=True, exist_ok=True)
        os.environ["O2G_GPU1_IN_VM_FILE"] = str(self.vm)

    # ---------- where the file is ----------
    def test_file_place(self):
        from o2gapp import launcher
        g = self.root / "t2/tools/guard.sh"
        os.environ.pop("O2G_GPU1_IN_VM_FILE")
        self.assertEqual(launcher.vm_file_for(str(g)), str(self.root / "t2/GPU1_IN_VM"))   # next to GPU_STOP
        self.assertEqual(launcher.vm_file_for(""), "")                                     # unknown
        os.environ["O2G_GPU_STOP_FILE"] = str(self.root / "else/GPU_STOP")
        self.assertEqual(launcher.vm_file_for(""), str(self.root / "else/GPU1_IN_VM"))
        os.environ["O2G_GPU1_IN_VM_FILE"] = str(self.vm)
        self.assertEqual(launcher.vm_file_for(str(g)), str(self.vm))
        self.assertEqual(launcher.gpu1_in_vm(""), "")
        self.vm.write_text("Windows VM\n")
        self.assertEqual(launcher.gpu1_in_vm(""), str(self.vm))

    def test_gpu1_vm_only_counts_the_same(self):
        """GPU1_VM_ONLY (GPU1 kept for a virtual machine for good) next to GPU1_IN_VM: the same state."""
        from o2gapp import checks, launcher, live, profiles
        only = self.vm.parent / "GPU1_VM_ONLY"
        self.assertEqual(launcher.vm_files_for(""), [str(self.vm), str(only)])
        self.assertEqual(launcher.vm_file_set(""), str(self.vm))             # neither: where GPU1_IN_VM would be
        self.assertEqual(launcher.gpu1_in_vm(""), "")
        only.write_text("x")
        self.assertEqual(launcher.vm_file_set(""), str(only))
        self.assertEqual(launcher.gpu1_in_vm(""), str(only))
        st = checks.gpu1_vm_state(profiles.Settings())
        self.assertTrue(st["set"])
        self.assertEqual(st["path"], str(only))
        p = profiles.Profile(id="n", name="N", kind="native", command="true", enabled=False)
        errs = launcher.plan(p, self.fake_build()).errors
        self.assertTrue([e for e in errs if str(only) in e], errs)
        sm = live.GpuSampler(lambda r: None, vm_file=lambda: launcher.vm_file_set(""))
        self.assertTrue(sm.vm_set())
        self.vm.write_text("x")                                               # both: GPU1_IN_VM is named first
        self.assertEqual(launcher.vm_file_set(""), str(self.vm))
        only.unlink()
        self.vm.unlink()
        self.assertFalse(sm.vm_set())
        g = self.root / "t3/tools/guard.sh"
        os.environ.pop("O2G_GPU1_IN_VM_FILE")
        self.assertEqual(launcher.vm_files_for(str(g)), [str(self.root / "t3/GPU1_IN_VM"),
                                                         str(self.root / "t3/GPU1_VM_ONLY")])
        self.assertEqual(launcher.vm_files_for(""), [])

    # ---------- launches ----------
    def test_every_launch_is_refused(self):
        from o2gapp import launcher, profiles
        s = self.fake_build()
        exe = self.root / "g/G.exe"
        exe.parent.mkdir()
        exe.write_bytes(b"")
        kinds = [profiles.Profile(id="w", name="W", kind="wine", exe=str(exe), enabled=True),
                 profiles.Profile(id="w0", name="W0", kind="wine", exe=str(exe), enabled=False),
                 profiles.Profile(id="n", name="N", kind="native", command="true", enabled=False),
                 profiles.Profile(id="t", name="T", kind="test", hidden=True)]
        for p in kinds:
            self.assertFalse([e for e in launcher.plan(p, s).errors if "GPU1_IN_VM" in e], p.kind)
        self.vm.write_text("x")
        for p in kinds:
            with self.subTest(kind=p.kind, enabled=p.enabled):
                errs = launcher.plan(p, s).errors
                self.assertTrue([e for e in errs if "belongs to a virtual machine" in e], errs)
                d = launcher.dry_run(p, s)
                self.assertFalse(d["ok"])
                self.assertIn(str(self.vm), "\n".join(d["errors"]))

    @linux_only(LINUX_STARTS)
    def test_run_sh_refuses_when_the_file_appears_after_planning(self):
        from o2gapp import launcher, profiles
        g = self.root / "testing/tools/guard.sh"
        g.parent.mkdir(parents=True)
        g.write_text("#!/bin/sh\nexit 0\n")
        g.chmod(0o755)
        os.environ.pop("O2G_GPU1_IN_VM_FILE")                  # the default place: next to GPU_STOP
        s = profiles.Settings(gpu_guard=str(g))
        p = profiles.Profile(id="n", name="N", kind="native", command="sh -c 'touch ran'", enabled=False)
        pl = launcher.plan(p, s)
        self.assertEqual(pl.errors, [])
        self.assertIn("GPU1_IN_VM", pl.script)
        self.assertIn("GPU1_VM_ONLY", pl.script)
        for f in (self.vm, self.vm.parent / "GPU1_VM_ONLY"):
            with self.subTest(f.name):
                pl = launcher.plan(p, s)
                self.assertEqual(pl.errors, [])
                f.write_text("x")
                r = launcher.Runner()
                rec = r.start(pl, p)
                for _ in range(100):
                    if not r.active():
                        break
                    time.sleep(0.05)
                rec = launcher.read_record(rec["dir"])
                self.assertEqual(rec["state"], "refused")
                self.assertIn(f.name, rec["refused"])
                self.assertFalse((Path(rec["dir"]) / "ran").exists())
                f.unlink()
                time.sleep(1.1)                                 # the next run gets its own folder (one per second)

    # ---------- GPU readings ----------
    def test_sampler_never_asks_about_gpu1(self):
        from o2gapp import live
        log, made = [], []

        class Fake:
            """Lists GPU1 even when asked for GPU0 alone: the sampler itself must not ask about it."""

            def __init__(self, **kw):
                made.append(kw)

            def count(self):
                return 2

            def _rec(self, what, i):
                log.append((len(made), what, i))

            def mem(self, i):
                self._rec("mem", i)
                return {"total_mib": 16000}

            def link_max(self, i):
                self._rec("link_max", i)
                return 4, 16

            def name(self, i):
                self._rec("name", i)
                return f"GPU{i}"

            def pci(self, i):
                self._rec("pci", i)
                return ["0000:01:00.0", GPU1][i]

            def sample(self, i):
                self._rec("sample", i)
                return {"util_pct": 10, "mem_used_mib": 100}

        rows = []
        got = threading.Event()

        def on_sample(r):
            rows.append(r)
            got.set()

        def wait_for(cond, timeout=10):
            end = time.monotonic() + timeout
            while time.monotonic() < end:
                if cond():
                    return True
                time.sleep(0.02)
            return False

        self.vm.write_text("x")
        sm = live.GpuSampler(on_sample, interval=0.05, nvml_factory=Fake, vm_file=lambda: str(self.vm))
        sm.start()
        try:
            self.assertTrue(wait_for(lambda: len([x for x in log if x[1] == "sample"]) >= 3))
            self.assertEqual(made, [{"gpu0_only": True}])
            self.assertFalse([x for x in log if x[2] != 0], log)
            self.assertEqual(sm.health()[0], "vm")
            self.assertEqual({r["index"] for batch in rows for r in batch}, {0})
            # the file goes: both GPUs again
            self.vm.unlink()
            self.assertTrue(wait_for(lambda: any(x[1] == "sample" and x[2] == 1 for x in log)))
            self.assertEqual(made[1], {})
            self.assertEqual(sm.health()[0], "ok")
            # it comes back mid-session: GPU0 alone from the next round on
            self.vm.write_text("x")
            self.assertTrue(wait_for(lambda: len(made) == 3))
            n = len(log)
            self.assertTrue(wait_for(lambda: len([x for x in log[n:] if x[1] == "sample"]) >= 3))
            self.assertEqual(made[2], {"gpu0_only": True})
            self.assertFalse([x for x in log if x[0] == 3 and x[2] != 0])
        finally:
            sm.stop()

    def test_no_false_alert_when_the_file_goes(self):
        from o2gapp import live
        sm = live.GpuSampler(lambda r: None, nvml_factory=lambda **kw: None, vm_file=lambda: str(self.vm))
        sm.static = [{"index": 0, "nvml": True}]               # what the thread listed while the file was there
        sm._vm = True
        self.vm.write_text("x")
        self.assertEqual(sm.health()[0], "vm")
        self.vm.unlink()                                       # gone; the thread has not opened both again yet
        self.assertEqual(sm.health()[0], "ok")
        sm._vm = False                                         # opened again and still only one GPU: a real alert
        self.assertEqual(sm.health()[0], "down")

    def test_health_states(self):
        from o2gapp.live import gpu_health
        self.assertEqual(gpu_health(False, None, "", 1, set(), gpu1_in_vm=True)[0], "vm")       # 1 of 2 is fine
        self.assertEqual(gpu_health(False, None, "no NVML", 0, set(), gpu1_in_vm=True)[0], "vm")
        self.assertEqual(gpu_health(True, None, "", 1, set(), gpu1_in_vm=True)[0], "stop")
        self.assertEqual(gpu_health(False, None, "", 1, {0}, gpu1_in_vm=True)[0], "down")
        self.assertEqual(gpu_health(False, 99.0, "", 1, set(), busy_gpu=0, gpu1_in_vm=True)[0], "down")
        self.assertEqual(gpu_health(False, None, "", 1, set())[0], "down")                      # without the file
        self.assertIn("virtual machine", gpu_health(False, None, "", 1, set(), gpu1_in_vm=True)[1])

    # ---------- files of GPU1 ----------
    def reads(self, fn):
        with watch_files() as seen:
            fn()
        return [p for p in seen if touches_gpu1(p)]

    def everything(self):
        from o2gapp import checks, doctor, guide, profiles
        s = profiles.Settings(gpu1_pci=GPU1)
        doctor.run(s)
        guide.steps(s)
        checks.check_settings(s)
        sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "bench"))
        from o2gbench import sysfs
        g = sysfs.SysfsGpus(first_only=self.vm.exists())
        for i in range(g.count()):
            g.link_max(i), g.sample(i), g.pci(i)

    def test_no_file_of_gpu1_is_read(self):
        control = self.reads(self.everything)                     # without the file: the code does read them
        self.assertTrue([p for p in control if GPU1 in p], control)
        self.assertTrue([p for p in control if GPU1_PORT in p and "link" in p], control)
        self.vm.write_text("x")
        self.assertEqual(self.reads(self.everything), [])

    def test_what_the_window_text_says(self):
        from o2gapp import doctor, guide, profiles
        self.vm.write_text("x")
        s = profiles.Settings()
        g = guide.steps(s)
        self.assertTrue(g["gpu1_in_vm"])
        self.assertEqual(g["state"], "paused")
        step = next(x for x in g["steps"] if x["id"] == "gpus")
        self.assertIn("virtual machine", step["text"])
        self.assertIn("0000:01:00.0", step["text"])
        self.assertNotIn(GPU1, step["text"])
        rows = {r["id"]: r for r in doctor.run(s)}
        self.assertEqual(rows["gpu1_vm"]["state"], "warn")
        self.assertIn(str(self.vm), rows["gpu1_vm"]["text"])
        self.assertEqual(doctor.display_gpus(gpu0_only=True), [{"pci": "0000:01:00.0", "vendor": "NVIDIA", "device": "0x1234", "model": "",
                                                                 "driver": "nvidia"}])
        self.vm.unlink()
        rows = {r["id"]: r for r in doctor.run(s)}
        self.assertEqual(rows["gpu1_vm"]["state"], "ok")
        self.assertEqual(len(doctor.display_gpus()), 2)

    def test_diagnostics_say_it(self):
        import zipfile
        from o2gapp import diagnostics

        def text():
            z = diagnostics.make(self.root / "out", zip_it=True, home=str(self.root / "home"), user="", host="",
                                 free_bytes=50 << 30)
            with zipfile.ZipFile(z) as zf:
                return [zf.read(n).decode() for n in zf.namelist() if n.endswith("gpu1-in-vm.txt")][0]
        self.assertEqual(text(), "GPU1_IN_VM: not set\n")
        self.vm.write_text("x")
        self.assertIn("GPU1_IN_VM: set (GPU1_IN_VM)", text())


if __name__ == "__main__":
    unittest.main()
