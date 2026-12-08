# SPDX-License-Identifier: MIT
"""Results page reader (o2gapp/results.py), CPU only, on SYNTHETIC series folders made here (not measurements):
the layout (series, one stage, one run), each problem a run's own files can show, every SIMULATED marker,
the two analyser reports and whether their numbers agree, and the reading limits (links, size, control
characters, the run cap).
Run from tools/app:  python3 -m unittest test.test_results
"""
import json
import os
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
sys.dont_write_bytecode = True
from o2gapp import results          # noqa: E402

HEAD = "cost\tmetric\td1\td2\td3\td4\td5\td6\td7\td8\td9\td10\td2\td9\tn0_spread_g3\tn0_spread_g5a\tn0\tmargin\tdecision"
ROW12 = "12ms\tmedian\t" + "\t".join(["0.1"] * 10) + "\t0.304000\t0.629000\t0.25\t0.29\tpass\t1.000000\tPASS"


def run(d, stage="g3", kind="perf", exit_code=0, pre="guard rc=0", post="guard rc=0", vm="no", vm_post="no",
        frames=2000, invalid=None, meta=True, summary=True, extra_meta=None, cfg=None):
    d = Path(d)
    (d / "app").mkdir(parents=True)
    (d / "SYNTHETIC.txt").write_text("made by test_results.py; not a measurement\n")
    if meta:
        m = {"kind": kind, "stage": stage, "cost": "12ms"}
        if exit_code is not None:
            m["exit_code"] = exit_code
        m.update(extra_meta or {})
        (d / "run-meta.json").write_text(json.dumps(m))
    for name, v in (("guard.pre.rc", pre), ("guard.post.rc", post), ("guard.vm_running", vm),
                    ("guard.vm_running.post", vm_post), ("guard.invalid", invalid)):
        if v is not None:
            (d / name).write_text(v + "\n")
    if summary:
        (d / "app" / "summary.json").write_text(json.dumps({"frames": frames, "avg_fps": 79.5, "p50_ms": 12.57,
                                                            "p99_ms": 12.94, "fps_1pct_low": 77.2,
                                                            "config": cfg or {"mode": "single"}}))
    return d


def series(root, costs=("12ms", "24ms"), g3=3, g5=2):
    root = Path(root)
    for c in costs:
        for i in range(1, g3 + 1):
            run(root / c / "g3" / f"r{i:02d}")
        for i in range(1, g5 + 1):
            for arm in "ab":
                run(root / c / "g5" / f"r{i:02d}-{arm}", stage="g5")
        run(root / c / "c0" / "r01-a", stage="c0", kind="correctness")
    return root


def write_reports(d, runner_row=ROW12, check_row=ROW12, verdict="Verdict: PASS (single GPU)"):
    d.mkdir(parents=True, exist_ok=True)
    (d / "check-single-report.md").write_text("## SINGLE-1\n\n" + verdict + "\n")
    (d / "check-numbers.tsv").write_text(HEAD + "\tscene\n" + check_row + "\tverdict\n")
    (d / "run-report.txt").write_text(verdict + "\n12ms C0' r01: PASS (299 common frames, 0 differ)\n"
                                       "12ms C0': PASS\n12ms: PASS\n24ms: NO VERDICT (9 valid pairs)\n")
    (d / "numbers.tsv").write_text(HEAD + "\n" + runner_row + "\n")


class TestResults(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="o2g-results-")
        self.d = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def test_series_layout(self):
        s = series(self.d / "s")
        (self.d / "s" / "notes").mkdir()                      # neither a cost nor a run: ignored
        (self.d / "s" / "12ms" / "g3" / "junk").mkdir()
        r = results.read_series(str(s))
        self.assertTrue(r["ok"], r["error"])
        self.assertEqual(r["kind"], "series")
        self.assertEqual([c["cost"] for c in r["costs"]], ["12ms", "24ms"])
        self.assertEqual([st["stage"] for st in r["costs"][0]["stages"]], ["g3", "g5", "c0"])
        self.assertEqual([x["name"] for x in r["costs"][0]["stages"][1]["runs"]], ["r01-a", "r01-b", "r02-a", "r02-b"])
        self.assertEqual(r["costs"][0]["stages"][1]["runs"][1]["arm"], "b")
        self.assertEqual((r["runs"], r["problems"]), (2 * (3 + 4 + 1), 0))
        self.assertFalse(r["simulated"])
        self.assertEqual(r["reports"], [])
        self.assertIsNone(r["agree"])
        first = r["costs"][0]["stages"][0]["runs"][0]
        self.assertEqual((first["frames"], first["avg_fps"], first["p99_ms"], first["low1_fps"]), (2000, 79.5, 12.94, 77.2))
        self.assertEqual((first["guard_pre"], first["guard_post"], first["vm"], first["state"]), (0, 0, "no", "ok"))

    def test_costs_sort_by_number(self):
        s = series(self.d / "s", costs=("24ms", "6ms", "12ms"), g3=1, g5=0)
        self.assertEqual([c["cost"] for c in results.read_series(str(s))["costs"]], ["6ms", "12ms", "24ms"])

    def test_one_stage_and_one_run(self):
        s = series(self.d / "s", costs=("12ms",))
        r = results.read_series(str(s / "12ms" / "g3"))
        self.assertEqual((r["kind"], r["runs"], r["costs"][0]["cost"]), ("stage", 3, "12ms"))
        r = results.read_series(str(s / "12ms" / "g5" / "r02-a"))
        self.assertEqual((r["kind"], r["runs"]), ("run", 1))
        self.assertEqual(r["costs"][0]["stages"][0]["stage"], "g5")

    def test_not_a_series(self):
        r = results.read_series(str(self.d / "missing"))
        self.assertFalse(r["ok"])
        self.assertIn("Not a folder", r["error"])
        (self.d / "empty").mkdir()
        r = results.read_series(str(self.d / "empty"))
        self.assertFalse(r["ok"])
        self.assertIn("No runs found", r["error"])
        self.assertFalse(results.read_series("")["ok"])

    def test_each_problem_the_files_show(self):
        cases = {
            "no meta": (dict(meta=False), "No run-meta.json"),
            "no exit": (dict(exit_code=None), "No exit code"),
            "exit 1": (dict(exit_code=1), "exit code 1"),
            "no pre": (dict(pre=None), "guard.pre.rc"),
            "pre 1": (dict(pre="guard rc=1"), "before the run returned 1"),
            "no post": (dict(post=None), "guard.post.rc"),
            "post 1": (dict(post="guard rc=1"), "returned 1 (0 or 2"),
            "post 3": (dict(post="3"), "returned 3 (0 or 2"),
            "invalid": (dict(invalid="VM_CHANGED GPU1_IN_VM appeared"), "Marked invalid: VM_CHANGED"),
            "no vm": (dict(vm=None), "No VM record"),
            "vm yes": (dict(vm="yes"), "virtual machine was running"),
            "vm changed": (dict(vm_post="yes"), "virtual machine was running"),
            "no summary": (dict(summary=False), "No app/summary.json"),
            "frames": (dict(frames=1999), "1999 frames counted"),
        }
        for name, (kw, want) in cases.items():
            with self.subTest(name):
                r = results.read_run(run(self.d / name.replace(" ", "_") / "r01", **kw), "g3")
                self.assertEqual(r["state"], "problem")
                self.assertTrue(any(want in p for p in r["problems"]), r["problems"])
        ok = results.read_run(run(self.d / "post2" / "r01", post="2"), "g3")          # 2 = correctable, logged
        self.assertEqual(ok["problems"], [])
        c0 = results.read_run(run(self.d / "c0" / "r01-a", stage="c0", kind="correctness", vm="yes", frames=300), "c0")
        self.assertEqual(c0["problems"], [])            # a VM and other frame counts are fine for correctness runs

    def test_every_simulated_marker(self):
        places = {"series": lambda s: s, "cost": lambda s: s / "12ms", "stage": lambda s: s / "12ms" / "g5",
                  "run": lambda s: s / "12ms" / "g3" / "r02", "app": lambda s: s / "24ms" / "g3" / "r01" / "app"}
        for name, where in places.items():
            with self.subTest(name):
                s = series(self.d / name)
                self.assertFalse(results.read_series(str(s))["simulated"])
                (where(s) / "SIMULATED").write_text("rehearsal with fakes; never evidence\n")
                r = results.read_series(str(s))
                self.assertTrue(r["simulated"])
                if name == "series":
                    self.assertEqual(r["simulated_why"], "rehearsal with fakes; never evidence")
        s = self.d / "flags"
        run(s / "12ms" / "g3" / "r01", extra_meta={"simulated": True})
        run(s / "24ms" / "g3" / "r01")
        self.assertTrue(results.read_series(str(s))["simulated"])
        s = self.d / "cfg"
        run(s / "12ms" / "g3" / "r01", cfg={"simulated": True})
        self.assertTrue(results.read_series(str(s))["simulated"])
        s = self.d / "strfalse"
        run(s / "12ms" / "g3" / "r01", extra_meta={"simulated": "false"})          # only JSON true marks it
        self.assertFalse(results.read_series(str(s))["simulated"])

    def write_reports(self, d, **kw):
        write_reports(d, **kw)

    def test_reports_and_agreement(self):
        s = series(self.d / "s")
        out = self.d / "out"
        self.write_reports(out)
        r = results.read_series(str(s), str(out))
        self.assertEqual([x["who"] for x in r["reports"]], ["check", "runner"])
        g, f = r["reports"]
        self.assertEqual(g["verdict"], "Verdict: PASS (single GPU)")
        self.assertEqual(g["numbers"], [{"cost": "12ms", "metric": "median", "d2": "0.304000", "d9": "0.629000",
                                         "margin": "1.000000", "n0": "pass", "decision": "PASS"}])
        self.assertEqual([(c["cost"], c["result"]) for c in f["costs"]],
                         [("12ms C0'", "PASS"), ("12ms", "PASS"), ("24ms", "NO VERDICT")])
        self.assertIs(r["agree"], True)
        self.assertNotIn("_raw", g)
        self.write_reports(out, runner_row=ROW12.replace("0.629000", "0.630000"))
        self.assertIs(results.read_series(str(s), str(out))["agree"], False)
        # no output folder picked: the runner's report next to the runs is read by itself
        (s / "run-report.txt").write_text("Verdict: FAIL\n12ms: FAIL\n")
        r = results.read_series(str(s))
        self.assertEqual([(x["who"], x["verdict"]) for x in r["reports"]], [("runner", "Verdict: FAIL")])
        self.assertIsNone(r["agree"])
        # the output folder comes first
        r = results.read_series(str(s), str(out))
        self.assertEqual(r["reports"][1]["verdict"], "Verdict: PASS (single GPU)")

    def test_words_in_one_place(self):
        from o2gapp import results
        w = results.words()
        self.assertEqual((w["g3"], w["g5"], w["c0"]), ("G3 baseline", "G5 overhead pairs", "C0' correctness"))
        self.assertTrue(w["test"] and w["runner"])

    def test_second_card_as_the_runner_recorded_it(self):
        """After the unlock a series runs with the second card present: the page says what run-meta.json records
        (never what the app reads now), one state per series; older runs say 'not recorded'."""
        from o2gapp import results
        pair = {"gpu1_present": "yes", "gpu1_state": "idle-unpolled"}
        vm = {"gpu1_present": "no", "gpu1_state": "vm-only-vfio"}
        cases = (("pair", [pair, pair], "ok", "present and idle, not read"),
                 ("vm", [vm, vm], "ok", "kept for a virtual machine"),
                 ("old", [{}, {}], "info", "not recorded"),
                 ("mixed", [pair, vm], "problem", "different states"),
                 ("half", [pair, {}], "problem", "different states"),
                 ("bool", [{"gpu1_present": True, "gpu1_state": "idle-unpolled"}] * 2, "problem", "unknown state"),
                 ("odd", [{"gpu1_present": "yes", "gpu1_state": "polled"}] * 2, "problem", "unknown state"))
        for name, metas, state, words in cases:
            root = self.d / name
            for i, m in enumerate(metas, 1):
                run(root / "12ms" / "g3" / f"r{i:02d}", extra_meta=m)
            r = results.read_series(str(root))
            self.assertEqual(r["gpu1_state"], state, name)
            self.assertIn(words, r["gpu1_text"], name)
        one = results.read_series(str(self.d / "pair" / "12ms" / "g3" / "r01"))        # one run folder
        self.assertEqual(one["gpu1"], "yes idle-unpolled")
        self.assertEqual(results.read_series(str(self.d / "nothing"))["gpu1_text"], "")

    def test_report_file_names(self):
        """The analysers name their files with a prefix of their own: <name>-single-report.md pairs with
        <name>-numbers.tsv, <name>-report.txt with numbers.tsv; a numbers file alone still counts."""
        s = series(self.d / "s")
        out = self.d / "out"
        write_reports(out)
        for a, b in (("check-single-report.md", "any-single-report.md"), ("check-numbers.tsv", "any-numbers.tsv"),
                     ("run-report.txt", "x-report.txt")):
            (out / a).rename(out / b)
        r = results.read_series(str(s), str(out))
        self.assertEqual([(x["who"], x["text_file"], x["numbers_file"]) for x in r["reports"]],
                         [("check", "any-single-report.md", "any-numbers.tsv"), ("runner", "x-report.txt", "numbers.tsv")])
        self.assertIs(r["agree"], True)
        (out / "any-single-report.md").unlink()
        (out / "x-report.txt").unlink()
        r = results.read_series(str(s), str(out))
        self.assertEqual([(x["who"], x["text_file"], x["numbers_file"]) for x in r["reports"]],
                         [("check", "", "any-numbers.tsv"), ("runner", "", "numbers.tsv")])
        self.assertIs(r["agree"], True)
        (out / "-report.txt").write_text("Verdict: FAIL\n")                           # no prefix: not a report
        self.assertEqual(results.read_series(str(s), str(out))["reports"][1]["text_file"], "")

    def test_simulated_report_marks_the_series(self):
        s = series(self.d / "s")
        out = self.d / "out"
        self.write_reports(out, verdict="Verdict: SIMULATED (rules computed: PASS; NOT a verdict)")
        r = results.read_series(str(s), str(out))
        self.assertTrue(r["simulated"])
        self.assertTrue(all(x["simulated"] for x in r["reports"]))

    def test_reading_limits(self):
        s = series(self.d / "s", costs=("12ms",), g3=1, g5=0)
        rd = s / "12ms" / "g3" / "r01"
        # a link is not read (it could point anywhere)
        (rd / "guard.pre.rc").unlink()
        (self.d / "elsewhere.rc").write_text("0\n")
        os.symlink(self.d / "elsewhere.rc", rd / "guard.pre.rc")
        r = results.read_run(rd, "g3")
        self.assertIsNone(r["guard_pre"])
        self.assertTrue(any("guard.pre.rc" in p for p in r["problems"]))
        # too large: not read
        (rd / "run-meta.json").write_text(json.dumps({"exit_code": 0, "pad": "x" * (results.MAX_BYTES + 10)}))
        self.assertTrue(any("run-meta.json" in p for p in results.read_run(rd, "g3")["problems"]))
        # control and direction characters are removed from text shown
        (rd / "guard.invalid").write_text("GAME\x1b[31m_RUNNING‮ here\n")
        self.assertIn("Marked invalid: GAME[31m_RUNNING here", " ".join(results.read_run(rd, "g3")["problems"]))

    def test_run_cap(self):
        s = self.d / "big"
        for i in range(1, 8):
            run(s / "12ms" / "g3" / f"r{i:02d}")
        saved = results.MAX_RUNS
        results.MAX_RUNS = 5
        try:
            r = results.read_series(str(s))
        finally:
            results.MAX_RUNS = saved
        self.assertEqual(r["runs"], 5)
        self.assertTrue(r["truncated"])
        results.MAX_RUNS = 7
        try:
            self.assertFalse(results.read_series(str(s))["truncated"])          # exactly the cap: all read
        finally:
            results.MAX_RUNS = saved


if __name__ == "__main__":
    unittest.main()
