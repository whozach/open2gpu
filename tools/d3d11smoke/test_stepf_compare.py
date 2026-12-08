#!/usr/bin/env python3
"""CPU tests of stepf-compare.py (run: python3 -I tools/d3d11smoke/test_stepf_compare.py [--mutate]).
Synthetic run folders built from the log lines of a real logical-owner run (lavapipe, 2026-12-07).
--mutate: every mutant of stepf-compare.py must make these tests fail.
SPDX-License-Identifier: MIT
"""
import importlib.util
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.environ.get("STEPF_COMPARE_DIR", HERE)
spec = importlib.util.spec_from_file_location("stepf_compare", os.path.join(SRC, "stepf-compare.py"))
sc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sc)

CROSS = ("warn:  O2G: step F: GPU0 reads texture2d 1280x720 x1 format 28 mips 1 samples 1, bind 0x8 (3600 KiB) "
         "via PS SRV in frame 2; last written on GPU1 in frame 1: AFR reads stale data here")
SUMMARY = ("info:  O2G: step F detection summary: 1 resources read on a GPU without their current contents; "
           "{fw} of 120 frames had such reads; per frame avg {avg} reads (max 1), 3.6875 MiB")
WORK = "info:  O2G: step F work per frame: draws 1.000 (indirect 0.000), dispatches 0.000 (indirect 0.000); 120 frames"
POS = "info:  O2G: step F first cross position: 118 frames, min 0.000, median 0.000, p90 0.000"
HEADER = "frame,owner,hash_gpu0,hash_gpu1,hash_owner,match,cross_count,cross_bytes,draws,draws_indirect,dispatches,dispatches_indirect,first_cross_at"


def rows(n=120, change=None):
    out = []
    for f in range(n):
        owner = 0 if f == 0 else (1 if f % 2 else 0)
        cross = 1 if f >= 2 else 0
        r = {"frame": str(f), "owner": str(owner), "cross_count": str(cross), "cross_bytes": str(3686400 * cross),
             "draws": "1", "draws_indirect": "0", "dispatches": "0", "dispatches_indirect": "0",
             "first_cross_at": "0.000" if cross else ""}
        if change and f == change[0]:
            r[change[1]] = change[2]
        out.append(r)
    return out


def make(d, name, lines=None, rws=None, header=HEADER, log=True):
    run = os.path.join(d, name, "afr" if name.startswith("a") else "logical")
    os.makedirs(os.path.join(run, "run"))
    if log:
        with open(os.path.join(run, "run", "d3d11smoke_d3d11.log"), "w") as f:
            f.write("\n".join(lines if lines is not None else [CROSS, SUMMARY.format(fw=118, avg="0.983333"), WORK, POS]) + "\n")
    with open(os.path.join(run, "verify.csv"), "w") as f:
        f.write(header + "\n")
        cols = header.split(",")
        for r in (rws if rws is not None else rows()):
            full = dict(r, hash_gpu0="aa", hash_gpu1="00", hash_owner="aa", match="1")
            f.write(",".join(full.get(c, "") for c in cols) + "\n")
    return os.path.join(d, name)


def run(a, b, *extra):
    buf = io.StringIO()
    with redirect_stdout(buf):
        rc = sc.main(["stepf-compare.py", *extra, a, b])
    return rc, buf.getvalue()


class StepFCompare(unittest.TestCase):
    def setUp(self):
        self.d = tempfile.mkdtemp(prefix="o2g-stepf-cmp-")

    def tearDown(self):
        shutil.rmtree(self.d, ignore_errors=True)

    def test_same_is_pass(self):
        rc, out = run(make(self.d, "a1"), make(self.d, "l1"))
        self.assertEqual(rc, 0, out)
        self.assertIn("stepf-compare: PASS (120 frames", out)
        self.assertIn("1 resource(s) crossing in 118 of 120 frames", out)

    def test_each_column_is_compared(self):
        for i, (col, val) in enumerate((("owner", "0"), ("cross_count", "2"), ("cross_bytes", "1"), ("draws", "2"),
                                        ("draws_indirect", "1"), ("dispatches", "1"), ("dispatches_indirect", "1"),
                                        ("first_cross_at", "0.500"))):
            rc, out = run(make(self.d, f"a{i}c"), make(self.d, f"l{i}c", rws=rows(change=(5, col, val))))
            self.assertEqual(rc, 1, f"{col}: {out}")
            self.assertIn(f"{col}: 1 frame(s) differ, first 5", out)

    def test_empty_vs_value_first_cross(self):
        rc, out = run(make(self.d, "ae"), make(self.d, "le", rws=rows(change=(0, "first_cross_at", "0.000"))))
        self.assertEqual(rc, 1)
        self.assertIn("first_cross_at: 1 frame(s) differ, first 0", out)

    def test_frame_count_and_alignment(self):
        rc, out = run(make(self.d, "af"), make(self.d, "lf", rws=rows(n=119)))
        self.assertEqual(rc, 1)
        self.assertIn("frames: AFR 120, logical 119", out)
        rc, out = run(make(self.d, "ag"), make(self.d, "lg", rws=rows(change=(3, "frame", "30"))))
        self.assertEqual(rc, 1)
        self.assertIn("not aligned", out)

    def test_summary(self):
        rc, out = run(make(self.d, "as"), make(self.d, "ls", lines=[CROSS, SUMMARY.format(fw=117, avg="0.983333"), WORK, POS]))
        self.assertEqual(rc, 1)
        self.assertIn("summary frames_with: AFR 118, logical 117", out)
        rc, out = run(make(self.d, "at"), make(self.d, "lt", lines=[CROSS, SUMMARY.format(fw=118, avg="0.9833330001"), WORK, POS]))
        self.assertEqual(rc, 0, out)   # printing noise only
        rc, out = run(make(self.d, "au"), make(self.d, "lu", lines=[CROSS, SUMMARY.format(fw=118, avg="0.984"), WORK, POS]))
        self.assertEqual(rc, 1)
        self.assertIn("summary avg_reads", out)
        two = SUMMARY.format(fw=118, avg="0.983333").replace("summary: 1 resources", "summary: 2 resources")
        rc, out = run(make(self.d, "av"), make(self.d, "lv", lines=[CROSS, two, WORK, POS]))
        self.assertEqual(rc, 1)
        self.assertIn("summary resources: AFR 1, logical 2", out)

    def test_crossing_resources(self):
        for i, other in enumerate((CROSS.replace("GPU0 reads", "GPU1 reads"), CROSS.replace("in frame 2;", "in frame 3;"),
                                   CROSS.replace("format 28", "format 29"), CROSS.replace("PS SRV", "CS SRV"),
                                   CROSS.replace("(3600 KiB)", "(3601 KiB)"), CROSS.replace("on GPU1 in frame 1", "on GPU1 in frame 0"),
                                   CROSS.replace("on GPU1 in", "on GPU0 in"))):
            rc, out = run(make(self.d, f"ac{i}"), make(self.d, f"lc{i}", lines=[other, SUMMARY.format(fw=118, avg="0.983333"), WORK, POS]))
            self.assertEqual(rc, 1, other)
            self.assertIn("crossing resources differ", out)
        rc, out = run(make(self.d, "ad"), make(self.d, "ld", lines=[CROSS, CROSS, SUMMARY.format(fw=118, avg="0.983333"), WORK, POS]))
        self.assertEqual(rc, 1)

    def test_work_and_position_lines(self):
        rc, out = run(make(self.d, "aw"), make(self.d, "lw", lines=[CROSS, SUMMARY.format(fw=118, avg="0.983333"), WORK.replace("draws 1.000", "draws 2.000"), POS]))
        self.assertEqual(rc, 1)
        self.assertIn("work line", out)
        rc, out = run(make(self.d, "ap"), make(self.d, "lp", lines=[CROSS, SUMMARY.format(fw=118, avg="0.983333"), WORK, POS.replace("p90 0.000", "p90 0.500")]))
        self.assertEqual(rc, 1)
        self.assertIn("position line", out)
        # the last line counts (an earlier device's line, e.g. a probe, is not the run's)
        rc, out = run(make(self.d, "aq"), make(self.d, "lq", lines=[WORK.replace("draws 1.000", "draws 9.000"), POS.replace("p90 0.000", "p90 0.900"),
                                                                    CROSS, SUMMARY.format(fw=118, avg="0.983333"), WORK, POS]))
        self.assertEqual(rc, 0, out)

    def test_no_data(self):
        old = "frame,owner,hash_gpu0,hash_gpu1,hash_owner,match,cross_count,cross_bytes"
        rc, out = run(make(self.d, "an1"), make(self.d, "ln1", header=old))
        self.assertEqual(rc, 2)
        self.assertIn("logical: verify.csv lacks draws, draws_indirect, dispatches, dispatches_indirect, first_cross_at", out)
        rc, out = run(make(self.d, "an2", log=False), make(self.d, "ln2"))
        self.assertEqual(rc, 2)
        self.assertIn("AFR: no *_d3d11.log", out)
        for i, lines in enumerate(([CROSS, WORK, POS], [CROSS, SUMMARY.format(fw=118, avg="0.983333"), POS],
                                   [CROSS, SUMMARY.format(fw=118, avg="0.983333"), WORK])):
            rc, out = run(make(self.d, f"an3{i}"), make(self.d, f"ln3{i}", lines=lines))
            self.assertEqual(rc, 2, out)
        os.remove(os.path.join(self.d, "ln30", "logical", "verify.csv"))
        rc, out = run(make(self.d, "an4"), os.path.join(self.d, "ln30"))
        self.assertIn("logical: no verify.csv", out)
        rc, out = run(make(self.d, "an5"), make(self.d, "ln5", rws=[]))
        self.assertEqual(rc, 2)
        self.assertIn("verify.csv has no rows", out)

    def test_json_and_usage(self):
        rc, out = run(make(self.d, "aj"), make(self.d, "lj"), "--json")
        j = json.loads(out)
        self.assertEqual((rc, j["verdict"], j["frames"], j["diffs"]), (0, "PASS", 120, []))
        rc, out = run(make(self.d, "ak"), make(self.d, "lk", rws=rows(change=(7, "owner", "0"))), "--json")
        self.assertEqual((rc, json.loads(out)["verdict"]), (1, "FAIL"))
        buf = io.StringIO()
        with redirect_stdout(buf):
            self.assertEqual(sc.main(["stepf-compare.py", "only-one"]), 2)

    def test_real_logical_runs(self):
        base = os.environ.get("STEPF_REAL_RUNS", "")   # a folder with logical/ and logical-23/ run folders
        if not os.path.isdir(os.path.join(base, "logical")):
            self.skipTest("STEPF_REAL_RUNS not set")
        rc, out = run(os.path.join(base, "logical"), os.path.join(base, "logical"))
        self.assertEqual(rc, 0, out)
        rc, out = run(os.path.join(base, "logical"), os.path.join(base, "logical-23"))
        self.assertEqual(rc, 1, out)
        self.assertIn("owner:", out)


MUTANTS = [
    ('COLUMNS = ("owner", "cross_count",', 'COLUMNS = ("cross_count",'),
    ('"dispatches_indirect", "first_cross_at")', '"dispatches_indirect")'),
    ('        if x["frame"] != y["frame"]:', '        if False:'),
    ('    if len(ra) != len(rb):', '    if False:'),
    ('    if a["crosses"] != b["crosses"]:', '    if len(a["crosses"]) != len(b["crosses"]):'),
    ('CROSS_KEYS = ("gpu", "writer", "frame", "written_frame", "desc", "via", "kib")', 'CROSS_KEYS = ("gpu", "frame", "desc")'),
    ('    for k in ("work", "position"):', '    for k in ("work",):'),
    ('    for k in ("work", "position"):', '    for k in ("position",):'),
    ('abs(va - vb) <= 1e-6 * max(1.0, abs(va))', 'abs(va - vb) <= 1e-2'),
    ('abs(va - vb) <= 1e-6 * max(1.0, abs(va))', 'va == vb'),
    ('SUMMARY_KEYS = ("resources", "frames_with",', 'SUMMARY_KEYS = ("frames_with",'),
    ('    if not pos:\n        missing.append', '    if False:\n        missing.append'),
    ('            if gone:\n', '            if False:\n'),
    ('    diffs = [] if missing else compare(a, b)', '    diffs = compare(a, b) if not missing else []\n    missing = []'),
    ('    return {"PASS": 0, "FAIL": 1, "NO DATA": 2}[verdict]', '    return {"PASS": 0, "FAIL": 1, "NO DATA": 0}[verdict]'),
    ('"work": work[-1] if work else None', '"work": work[0] if work else None'),
    ('"position": pos[-1] if pos else None', '"position": pos[0] if pos else None'),
]


def mutate():
    caught = 0
    for old, new in MUTANTS:
        tmp = tempfile.mkdtemp(prefix="o2g-stepf-cmp-mut-")
        try:
            for f in ("stepf-compare.py", "stepf-report.py"):
                shutil.copy2(os.path.join(HERE, f), tmp)
            p = os.path.join(tmp, "stepf-compare.py")
            s = open(p).read()
            if s.count(old) != 1:
                print(f"MUTANT NOT APPLIED: {old[:60]!r}")
                return 1
            open(p, "w").write(s.replace(old, new))
            r = subprocess.run([sys.executable, "-I", os.path.abspath(__file__)], env=dict(os.environ, STEPF_COMPARE_DIR=tmp),
                               stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            ok = r.returncode != 0
            caught += ok
            print(("caught   " if ok else "SURVIVED ") + old.strip()[:80])
        finally:
            shutil.rmtree(tmp, ignore_errors=True)
    print(f"mutants: {caught}/{len(MUTANTS)} caught")
    return 0 if caught == len(MUTANTS) else 1


if __name__ == "__main__":
    if "--mutate" in sys.argv:
        sys.exit(mutate())
    unittest.main()
