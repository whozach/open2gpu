# SPDX-License-Identifier: MIT
"""One-GPU mode (Settings → GPUs: One GPU, gpu_mode = "one"), CPU only, with a made-up sysfs and fake NVML:
  - the setting: default two, an unknown value is an error in the Settings check;
  - launches: Open2GPU on (two-GPU rendering) is refused with the reason; Open2GPU off and the smoke test
    with Open2GPU off still plan; two-GPU mode is unchanged;
  - GPU readings: the sampler opens for GPU0 alone and one GPU is all it expects (no "only 1 of 2" alert);
    switching the mode both ways;
  - the health check and the setup guide: GPU0 is enough, and no file of GPU1 or its port's link is read;
    on a machine with one card and two-GPU mode, the guide points at the setting.
Run from tools/app:  python3 -m unittest test.test_one_gpu
"""
import os
import sys
import threading
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.dont_write_bytecode = True
from test_app import Base                                    # noqa: E402
from test_gpu1_vm import GPU1, touches_gpu1, watch_files     # noqa: E402


class TestOneGpu(Base):
    def one(self, s=None):
        from o2gapp import profiles
        s = s or self.fake_build()
        s.gpu_mode = "one"
        return s

    def test_setting(self):
        from o2gapp import checks, profiles
        s = profiles.Settings()
        self.assertEqual(s.gpu_mode, "two")
        self.assertFalse(profiles.one_gpu(s))
        self.assertEqual(checks.check_settings(s)["gpu_mode"]["state"], "ok")
        s.gpu_mode = "one"
        self.assertTrue(profiles.one_gpu(s))
        self.assertIn("GPU0 only", checks.check_settings(s)["gpu_mode"]["text"])
        s.gpu_mode = "three"
        self.assertFalse(profiles.one_gpu(s))
        c = checks.check_settings(s)["gpu_mode"]
        self.assertEqual(c["state"], "error")
        self.assertIn("three", c["text"])
        # saved and read back (TOML)
        profiles.save_settings(self.one(profiles.Settings()))
        self.assertTrue(profiles.one_gpu(profiles.load_settings()))

    def test_launches(self):
        from o2gapp import launcher, profiles
        exe = self.root / "g/G.exe"
        exe.parent.mkdir()
        exe.write_bytes(b"")
        on = [profiles.Profile(id="w", name="W", kind="wine", exe=str(exe), enabled=True),
              profiles.Profile(id="n", name="N", kind="native", command="true", enabled=True),
              profiles.Profile(id="t", name="T", kind="test", hidden=True, enabled=True)]
        off = [profiles.Profile(id="w0", name="W0", kind="wine", exe=str(exe), enabled=False),
               profiles.Profile(id="n0", name="N0", kind="native", command="true", enabled=False),
               profiles.Profile(id="t0", name="T0", kind="test", hidden=True, enabled=False)]
        two = self.fake_build()
        for p in on + off:
            self.assertFalse([e for e in launcher.plan(p, two).errors if "One-GPU mode" in e], p.id)
        one = self.one(two)
        for p in on:
            with self.subTest(p.id):
                errs = launcher.plan(p, one).errors
                self.assertTrue([e for e in errs if "One-GPU mode" in e], errs)
                self.assertFalse(launcher.dry_run(p, one)["ok"])
        for p in off:
            with self.subTest(p.id):
                pl = launcher.plan(p, one)
                self.assertEqual([e for e in pl.errors if "One-GPU mode" in e], [])
                self.assertNotIn("O2G_AFR", pl.shown_env)
                self.assertNotIn("O2G_GPU1", pl.shown_env)

    def test_sampler(self):
        from o2gapp import live
        made, log = [], []
        mode = {"one": True}

        class Fake:
            def __init__(self, **kw):
                made.append(kw)
                self.n = 1 if kw.get("gpu0_only") else 2

            def count(self):
                return self.n

            def mem(self, i):
                return {"total_mib": 16000}

            def link_max(self, i):
                return 4, 16

            def name(self, i):
                return f"GPU{i}"

            def pci(self, i):
                return ["0000:01:00.0", GPU1][i]

            def sample(self, i):
                log.append(i)
                return {"util_pct": 5}

        def wait_for(cond, timeout=10):
            end = time.monotonic() + timeout
            while time.monotonic() < end:
                if cond():
                    return True
                time.sleep(0.02)
            return False

        sm = live.GpuSampler(lambda r: None, interval=0.05, nvml_factory=Fake, one_gpu=lambda: mode["one"])
        sm.start()
        try:
            self.assertTrue(wait_for(lambda: len(log) >= 3))
            self.assertEqual(made, [{"gpu0_only": True}])
            self.assertEqual(set(log), {0})
            self.assertEqual(sm.health()[0], "ok")                     # one GPU is all it expects
            mode["one"] = False                                        # two-GPU mode: both again
            self.assertTrue(wait_for(lambda: 1 in log))
            self.assertEqual(made[1], {})
            self.assertEqual(sm.health()[0], "ok")
        finally:
            sm.stop()
        # two-GPU mode with one GPU seen: the alert stays
        sm2 = live.GpuSampler(lambda r: None, nvml_factory=Fake)
        sm2.static = [{"index": 0}]
        self.assertEqual(sm2.health()[0], "down")
        sm2.one_gpu = lambda: True
        sm2._vm = True
        self.assertEqual(sm2.health()[0], "ok")

    def test_health_and_guide_read_nothing_of_gpu1(self):
        from o2gapp import checks, doctor, guide, profiles

        def everything(s):
            doctor.run(s)
            guide.steps(s)
            checks.check_settings(s)

        s = profiles.Settings(gpu1_pci=GPU1)
        with watch_files() as seen:
            everything(s)
        self.assertTrue([p for p in seen if touches_gpu1(p)])           # the control: two-GPU mode reads them
        s.gpu_mode = "one"
        with watch_files() as seen:
            everything(s)
        self.assertEqual([p for p in seen if touches_gpu1(p)], [])
        rows = {r["id"]: r for r in doctor.run(s)}
        self.assertEqual(rows["gpus"]["state"], "ok")
        self.assertIn("0000:01:00.0", rows["gpus"]["text"])
        self.assertNotIn(GPU1, rows["gpus"]["text"])
        self.assertEqual(rows["gpu1_pci"]["state"], "info")
        self.assertEqual(rows["gpu_mode"]["state"], "ok")
        g = guide.steps(s)
        self.assertTrue(g["one_gpu"])
        step = {x["id"]: x for x in g["steps"]}["gpus"]
        self.assertEqual(step["state"], "ok")
        self.assertIn("One-GPU mode", step["text"])
        self.assertNotIn(GPU1, " ".join(x["text"] for x in g["steps"]))

    def test_guide_on_a_one_card_machine(self):
        from fakegpu import make_sysfs
        from o2gapp import guide, profiles
        pci, mod = make_sysfs(self.root / "one", gpus=1)
        st = {x["id"]: x for x in guide.steps(profiles.Settings(), sys_pci=pci, sys_module=mod)["steps"]}
        self.assertEqual(st["gpus"]["state"], "warn")
        self.assertIn("Settings → GPUs: One GPU", st["gpus"]["fix"])
        self.assertEqual(st["fork"]["state"], "info")              # the render build is not published: not a warning
        self.assertIn("not published", st["fork"]["text"])
        self.assertIn("unknown", st)
        st = {x["id"]: x for x in guide.steps(profiles.Settings(gpu_mode="one"), sys_pci=pci, sys_module=mod)["steps"]}
        self.assertEqual(st["gpus"]["state"], "ok")
        # one-GPU mode: no two-GPU rows (render build is info, "how fast on two GPUs" is not shown)
        self.assertEqual(st["fork"]["state"], "info")
        self.assertIn("only in two-GPU mode", st["fork"]["text"])
        self.assertNotIn("unknown", st)

    def test_one_card_guide_and_health_say_what_one_card_can_do(self):
        """One card: nothing red, the optional guard is info, and the pages say what one card can and cannot do."""
        from fakegpu import make_sysfs
        from o2gapp import doctor, guide, profiles
        pci, mod = make_sysfs(self.root / "one", gpus=1)
        os.environ["O2G_SYS_PCI"], os.environ["O2G_SYS_MODULE"] = pci, mod
        g = guide.steps(profiles.Settings(gpu_mode="one"), sys_pci=pci, sys_module=mod)
        st = {x["id"]: x for x in g["steps"]}
        self.assertNotEqual(g["state"], "error")
        self.assertEqual(st["one_card"]["state"], "info")
        self.assertIn("cannot make a game faster", st["one_card"]["text"])
        self.assertIn("docs/tester-quickstart.md", st["one_card"]["text"])
        self.assertEqual(st["stop"]["state"], "info")                     # the guard is optional
        self.assertIn("Optional", st["stop"]["text"])
        self.assertIn("one-GPU mode", st["games"]["text"])
        self.assertNotIn("two GPUs", st["games"]["text"])
        self.assertEqual([x["id"] for x in g["steps"] if x["state"] in ("warn", "error")], ["wine"])
        # two-GPU mode on one card: the "not measured" step says one card cannot measure it
        st = {x["id"]: x for x in guide.steps(profiles.Settings(), sys_pci=pci, sys_module=mod)["steps"]}
        self.assertIn("cannot be measured with one card", st["unknown"]["text"])
        self.assertNotIn("one_card", st)
        # Health check, one-GPU mode: render build "used only in two-GPU mode", guard info, nothing red
        rows = {r["id"]: r for r in doctor.run(profiles.Settings(gpu_mode="one"))}
        self.assertEqual(rows["dxvk_dlls"]["state"], "info")
        self.assertIn("only in two-GPU mode", rows["dxvk_dlls"]["text"])
        self.assertEqual(rows["gpu_guard"]["state"], "info")
        self.assertEqual(rows["gpu_guard"]["fix"], "")
        self.assertEqual([r["id"] for r in rows.values() if r["state"] == "error"], [])
        rows = {r["id"]: r for r in doctor.run(profiles.Settings())}       # two-GPU mode: the build's own text
        self.assertIn("not published", rows["dxvk_dlls"]["text"])

    def test_guide_on_a_two_card_machine(self):
        """First start with two cards: the GPU step says whether they are the one setup tried so far."""
        from fakegpu import make_sysfs
        from o2gapp import guide, profiles

        def gpus(name, **kw):
            pci, mod = make_sysfs(self.root / name, **kw)
            return pci, mod, {x["id"]: x for x in guide.steps(profiles.Settings(), sys_pci=pci, sys_module=mod)["steps"]}
        *_, st = gpus("same")                                            # two identical NVIDIA cards
        self.assertEqual(st["gpus"]["state"], "ok")
        self.assertIn("2 cards: 0000:01:00.0 NVIDIA, 0000:07:00.0 NVIDIA.", st["gpus"]["text"])
        self.assertIn("the only setup Open2GPU has been tried on", st["gpus"]["text"])
        self.assertNotIn("untested", st["gpus"]["text"])
        self.assertIn("unknown", st)                                     # "not measured here" stays
        for name, devices in (("other", ("0x1234", "0x1233")), ("noid", (None, None)), ("oneid", ("0x1234", None))):
            *_, st = gpus(name, devices=devices)                         # another model, or an ID we cannot read
            self.assertEqual(st["gpus"]["state"], "ok", name)
            self.assertIn("this setup is untested", st["gpus"]["text"], name)
        pci, mod, _ = gpus("mixed")                                      # one NVIDIA, one AMD card: nothing to pair
        Path(pci, "0000:07:00.0", "vendor").write_text("0x1002\n")
        st = {x["id"]: x for x in guide.steps(profiles.Settings(), sys_pci=pci, sys_module=mod)["steps"]}
        self.assertEqual(st["gpus"]["state"], "warn")
        self.assertIn("different vendors", st["gpus"]["text"])
        self.assertIn("same vendor", st["gpus"]["fix"])
        pci, mod, _ = gpus("chip")                                       # a graphics chip on the CPU plus the pair
        chip = Path(pci, "0000:00:02.0")
        chip.mkdir()
        (chip / "class").write_text("0x030000\n")
        (chip / "vendor").write_text("0x8086\n")
        (chip / "device").write_text("0x1234\n")
        st = {x["id"]: x for x in guide.steps(profiles.Settings(), sys_pci=pci, sys_module=mod)["steps"]}
        self.assertEqual(st["gpus"]["state"], "ok")
        self.assertIn("3 cards", st["gpus"]["text"])
        self.assertIn("the only setup Open2GPU has been tried on", st["gpus"]["text"])

    def test_health_on_a_one_card_machine_is_not_red(self):
        from fakegpu import make_sysfs
        from o2gapp import doctor, profiles
        pci, mod = make_sysfs(self.root / "one", gpus=1)
        os.environ["O2G_SYS_PCI"], os.environ["O2G_SYS_MODULE"] = pci, mod
        rows = {r["id"]: r for r in doctor.run(profiles.Settings())}
        self.assertEqual(rows["gpus"]["state"], "warn")
        self.assertIn("Settings → GPUs: One GPU", rows["gpus"]["fix"])
        self.assertNotIn("bus", rows["gpus"]["fix"])
        rows = {r["id"]: r for r in doctor.run(profiles.Settings(gpu_mode="one"))}
        self.assertEqual(rows["gpus"]["state"], "ok")

    def test_card_model_from_the_pci_id_list(self):
        from unittest import mock
        from fakegpu import make_sysfs
        from o2gapp import doctor, guide, profiles
        pci, mod = make_sysfs(self.root / "one", gpus=1)
        Path(pci, "0000:01:00.0", "device").write_text("0x1234\n")
        ids = self.root / "pci.ids"
        ids.write_text("# example list\n10de  NVIDIA Corporation\n\t1233  XX100 [Other Card]\n"
                       "\t1234  XX101 [Example Card 1234]\n\t\t1043 abcd  Some board\n1022  Other vendor\n\t1234  Not this one\n")
        doctor._MODELS.clear()
        with mock.patch.dict(os.environ, {"O2G_PCI_IDS": str(ids)}):
            self.assertEqual(doctor.card_model("0x10de", "0x1234"), "NVIDIA Example Card 1234")
            self.assertEqual(doctor.card_model("0x10de", "0x9999"), "")
            st = {x["id"]: x for x in guide.steps(profiles.Settings(gpu_mode="one"), sys_pci=pci, sys_module=mod)["steps"]}
            self.assertIn("0000:01:00.0 NVIDIA Example Card 1234", st["gpus"]["text"])
        with mock.patch.dict(os.environ, {"O2G_PCI_IDS": str(self.root / "missing.ids")}):
            doctor._MODELS.clear()
            self.assertEqual(doctor.card_model("0x10de", "0x1234"), "")
            st = {x["id"]: x for x in guide.steps(profiles.Settings(gpu_mode="one"), sys_pci=pci, sys_module=mod)["steps"]}
            self.assertIn("0000:01:00.0 NVIDIA", st["gpus"]["text"])          # no list: the address and vendor


if __name__ == "__main__":
    unittest.main()
