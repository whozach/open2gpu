# SPDX-License-Identifier: MIT
"""The day the second card comes back, step by step, on a made-up sysfs and testing folder (no GPU, no real file):
marker kept -> marker removed, two cards on the NVIDIA driver -> first GPU1 check missing, of an earlier boot,
of this boot. At every step: what the Setup guide, the Health check and the launch say, and that no page claims
a measurement the app has not got."""
import os
import re
import sys
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.dont_write_bytecode = True
from test_app import Base, linux_only          # noqa: E402

BOOT = "11111111-2222-3333-4444-555555555555"
# words that would claim a number the app measured itself; none may show on the guide or the Health check
CLAIM = re.compile(r"\d+(\.\d+)?\s*(fps|x faster|GB/s|MB/s|ms/frame)|faster than one GPU|\d+(\.\d+)?x\b", re.I)


@linux_only("the launch plan is a POSIX shell script")
class TestUnlockDay(Base):
    def setUp(self):
        super().setUp()
        from o2gapp import profiles
        self.t = self.root / "testing"                     # the testing folder: GPU_STOP, the markers, the tools
        (self.t / "tools").mkdir(parents=True)
        self.guard = self.t / "tools" / "guard.sh"         # the folder above the guard's folder is the testing folder
        self.guard.write_text("#!/bin/sh\nexit 0\n")
        self.guard.chmod(0o755)
        (self.t / "tools" / "pair-refuse.sh").write_text("#!/bin/sh\n# stand-in: its presence marks the gates\n")
        self.boot = self.root / "boot_id"
        self.boot.write_text(BOOT + "\n")
        self._saved = {k: os.environ.get(k) for k in ("O2G_BOOT_ID_FILE",)}
        os.environ["O2G_BOOT_ID_FILE"] = str(self.boot)
        self.s = self.fake_build()
        self.s.gpu_guard = str(self.guard)
        self.on = profiles.Profile(id="on", name="On", kind="native", command="true", enabled=True)
        self.off = profiles.Profile(id="off", name="Off", kind="native", command="true", enabled=False)

    def tearDown(self):
        for k, v in self._saved.items():
            os.environ.pop(k, None) if v is None else os.environ.__setitem__(k, v)
        super().tearDown()

    def pages(self):
        from o2gapp import doctor, guide
        g = guide.steps(self.s)
        return g, {x["id"]: x for x in g["steps"]}, {r["id"]: r for r in doctor.run(self.s)}

    def errors(self, p):
        from o2gapp import launcher
        return launcher.plan(p, self.s, now=time.time()).errors

    def no_claims(self, g, rows):
        texts = [x["text"] for x in g["steps"]] + [x["fix"] for x in g["steps"]] + [r["text"] for r in rows.values()]
        texts = [x.replace(str(self.root), "<tmp>") for x in texts]     # a random temp folder name ("tmp3r7x") is no claim
        self.assertEqual([x for x in texts if CLAIM.search(x)], [])
        self.assertIn("unknown", {x["id"] for x in g["steps"]})            # "Not measured here" stays
        self.assertIn("not measured", {x["id"]: x for x in g["steps"]}["unknown"]["text"])

    def test_the_day_in_order(self):
        # 0. the card is still kept for a virtual machine: everything refused, GPU1 not looked at
        (self.t / "GPU1_VM_ONLY").write_text("kept\n")
        g, st, rows = self.pages()
        self.assertEqual(st["gpus"]["state"], "paused")
        self.assertNotIn("gpu1_touch", rows)                                # not asked while a marker exists
        self.assertTrue(any("GPU1_VM_ONLY" in e for e in self.errors(self.on)))
        self.assertTrue(any("GPU1_VM_ONLY" in e for e in self.errors(self.off)))

        # 1. marker removed, both cards on the NVIDIA driver, no first check yet
        (self.t / "GPU1_VM_ONLY").unlink()
        g, st, rows = self.pages()
        self.assertEqual(st["gpus"]["state"], "ok")
        self.assertIn("2 cards", st["gpus"]["text"])
        self.assertEqual(rows["gpu1_vm"]["state"], "ok")
        self.assertEqual(rows["gpu1_touch"]["state"], "info")
        self.assertIn("Not passed in this boot (no record yet", rows["gpu1_touch"]["text"])
        self.no_claims(g, rows)
        e = self.errors(self.on)
        self.assertEqual(len(e), 1, e)
        self.assertIn("waits for the first check of the second card", e[0])
        self.assertIn(str(self.t / "GPU1_TOUCH_OK"), e[0])
        self.assertEqual(self.errors(self.off), [])                         # Open2GPU off: allowed

        # 2. a record of an earlier boot, or one that only mentions this boot inside a longer line: not passed
        for text, why in (("boot_id=OTHER\n", "from an earlier boot"), (f"boot_id={BOOT} later\n", "from an earlier boot"),
                          (f"# boot_id={BOOT}\n", "from an earlier boot"), ("", "from an earlier boot")):
            (self.t / "GPU1_TOUCH_OK").write_text(text)
            g, st, rows = self.pages()
            self.assertEqual(rows["gpu1_touch"]["state"], "info", text)
            self.assertIn(why, rows["gpu1_touch"]["text"], text)
            self.assertTrue(any(why in x for x in self.errors(self.on)), text)

        # 3. this boot's boot id cannot be read: not passed (fail closed), whatever the record says
        (self.t / "GPU1_TOUCH_OK").write_text(f"boot_id={BOOT}\n")
        self.boot.write_text("")
        self.assertTrue(any("this boot's id cannot be read" in x for x in self.errors(self.on)))
        self.boot.unlink()
        self.assertTrue(any("this boot's id cannot be read" in x for x in self.errors(self.on)))
        self.boot.write_text(BOOT + "\n")

        # 4. the first check passed in this boot: two-GPU launches plan; the pages still claim no measurement
        (self.t / "GPU1_TOUCH_OK").write_text(f"kind=enumerate\nboot_id={BOOT}\nresult=PASS\n")
        g, st, rows = self.pages()
        self.assertEqual(self.errors(self.on), [])
        self.assertEqual(rows["gpu1_touch"]["state"], "ok")
        self.assertIn("not a measurement", rows["gpu1_touch"]["text"])
        self.no_claims(g, rows)

        # 5. a new boot: the record is of the earlier boot again
        self.boot.write_text("99999999-0000-0000-0000-000000000000\n")
        self.assertTrue(any("from an earlier boot" in x for x in self.errors(self.on)))

        # the marker coming back later still wins over a passed check
        self.boot.write_text(BOOT + "\n")
        (self.t / "GPU1_IN_VM").write_text("vm\n")
        self.assertTrue(any("GPU1_IN_VM" in e for e in self.errors(self.on)))
        self.assertNotIn("gpu1_touch", self.pages()[2])

    def test_one_gpu_mode_and_other_machines_are_unchanged(self):
        from o2gapp import launcher, profiles
        # one-GPU mode: the first check is not asked (no two-GPU launch can start anyway)
        self.s.gpu_mode = "one"
        self.assertNotIn("gpu1_touch", self.pages()[2])
        self.assertEqual(self.errors(self.off), [])
        self.s.gpu_mode = "two"
        # a machine without the test scripts' gates (a user's own guard): nothing new is asked
        (self.t / "tools" / "pair-refuse.sh").unlink()
        self.assertEqual(launcher.touch_state(str(self.guard))["state"], "off")
        self.assertEqual(self.errors(self.on), [])
        self.assertNotIn("gpu1_touch", self.pages()[2])
        # no guard at all: no testing folder, nothing asked
        self.s.gpu_guard = ""
        self.assertEqual(launcher.touch_state("")["state"], "off")
        self.assertEqual(launcher.plan(self.on, profiles.Settings(**{**self.s.__dict__, "gpu_guard": ""}),
                                       now=time.time()).errors, [])

    def test_runs_keep_what_they_measured(self):
        """A run recorded before the unlock keeps its own time and frame results; the unlock adds nothing to it."""
        from o2gapp import launcher, paths
        d = paths.runs_dir() / "20261206-120000-smoke"
        d.mkdir(parents=True)
        csv = d / "frames.csv"                        # the run's own frames: 30 frames, alternating GPUs, 16 ms apart
        csv.write_text("frame,present_ns,gpu\n" + "".join(f"{i},{1_000_000_000 + i * 16_000_000},{i % 2}\n"
                                                           for i in range(30)))
        rec = {"id": d.name, "dir": str(d), "profile_id": "smoke", "profile_name": "Smoke", "kind": "test",
               "enabled": True, "split": "1:1", "state": "done", "started": 1765000000.0, "ended": 1765000060.0,
               "exit_code": 0, "frames_csv": str(csv), "guard_pre_rc": 0, "guard_rc": 0}
        launcher.write_record(rec)
        before = launcher.list_runs()[0]
        (self.t / "GPU1_TOUCH_OK").write_text(f"boot_id={BOOT}\n")
        after = launcher.list_runs()[0]
        self.assertEqual(after, before)
        self.assertEqual(after["started"], 1765000000.0)
        self.assertEqual(after["frame_summary"]["frames"], 30)            # from its own frame log, nothing else


if __name__ == "__main__":
    unittest.main()
