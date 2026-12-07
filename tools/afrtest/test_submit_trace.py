#!/usr/bin/env python3
"""Open2GPU: afrtest --trace-submit's file and its analysis, end to end on a fake queue (CPU only).

Runs the core test's fake driver (core/tests/submit_trace_tests.cpp: 2:3 AFR submit path, a 2 ms
stall at every 1,021st queue submission per device, a 1.5 ms stall at every 700th sync-fd export),
keeps its submit-trace.csv and checks that `frame_log_analysis.py trace` names every stall: the
call, the device, the submission numbers and the 1,021 gap, and the export stalls apart.
Usage: tools/afrtest/test_submit_trace.py TRACE_TESTS
  TRACE_TESTS = build/afrtest/core/o2g_submit_trace_tests
SPDX-License-Identifier: MIT
"""
import csv
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
BIN = sys.argv[1] if len(sys.argv) > 1 else "build/afrtest/core/o2g_submit_trace_tests"
fails = checks = 0


def check(ok, what):
    global fails, checks
    checks += 1
    if not ok:
        fails += 1
        print(f"FAIL {what}")


d = tempfile.mkdtemp(prefix="o2g-trace-py-")
try:
    path = os.path.join(d, "submit-trace.csv")
    p = subprocess.run([BIN, "--csv", path], capture_output=True, text=True, timeout=120)
    check(p.returncode == 0, f"fake-queue test passes: {p.stdout.strip().splitlines()[-1:]}")
    with open(path, newline="") as f:
        rows = list(csv.DictReader(f))
    check(len(rows) == 39520, f"39,520 calls in the file ({len(rows)})")
    check(all(r["frame"] != "" and r["start_ns"].isdigit() for r in rows), "every call has its frame and start")
    is_sub = [r["call"] in ("queue_submit", "link_submit_src", "link_submit_dst") for r in rows]
    check(all(r["device_submits"] and r["queue_submits"] for r, k in zip(rows, is_sub) if k), "submissions carry their counts")
    check(all(not r["device_submits"] for r, k in zip(rows, is_sub) if not k), "other calls carry none")

    a = subprocess.run([sys.executable, os.path.join(HERE, "frame_log_analysis.py"), "trace", path],
                       capture_output=True, text=True, timeout=120)
    out = a.stdout
    check(a.returncode == 0 and "Traceback" not in a.stderr, f"analysis runs: rc {a.returncode} {a.stderr[-200:]}")
    check("calls more than 1 ms over their call's median: 15" in out, "15 slow calls found")
    m0 = re.search(r"device 0: slow submissions at submission ([\d, ]+); gaps ([\d, ]+)", out)
    m1 = re.search(r"device 1: slow submissions at submission ([\d, ]+); gaps ([\d, ]+)", out)
    check(m0 and m1, "per-device lines")
    if m0 and m1:
        for m, n in ((m0, 5), (m1, 6)):
            at = [int(x) for x in m.group(1).split(",")]
            gaps = [int(x) for x in m.group(2).split(",")]
            check(at == [1021 * (i + 1) for i in range(n)] and set(gaps) == {1021}, f"stalls every 1,021: {at}")
    check("slow calls that are not queue submissions: semfd_export x4" in out, "export stalls told apart")
    first = re.search(r"^  851 \| 1 \| 0 \| queue_submit \| 1 \| 1 \| 1021 \| 511 \| 2\.000$", out, re.M)
    check(first is not None, "first stall: frame 851, GPU1's render submit, its 1,021st submission")

    # broken trace files: a message and exit 2 or a skipped-rows note, never a traceback
    for name, data in (("empty", b""), ("header only", b"frame,gpu\n"), ("binary", bytes(range(256)) * 8),
                       ("frame log instead", b"frame,present_ns,gpu\n1,2,0\n"),
                       ("bad rows", open(path, "rb").read()[:2000] + b"\nx,y,z\n,,,,,,,,nan,inf\n")):
        bp = os.path.join(d, "bad.csv")
        with open(bp, "wb") as f:
            f.write(data)
        b = subprocess.run([sys.executable, os.path.join(HERE, "frame_log_analysis.py"), "trace", bp],
                           capture_output=True, text=True, timeout=60)
        check("Traceback" not in b.stderr and b.returncode in (0, 2), f"broken trace ({name}): rc {b.returncode}")
finally:
    shutil.rmtree(d)

print(f"submit trace (python): {checks} checks, {fails} failed")
sys.exit(1 if fails else 0)
