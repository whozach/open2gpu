#!/usr/bin/env python3
"""Open2GPU: p1b_report.py 'pacer' mode on synthetic run folders (CPU only).

Builds run folders the way the bench runner and afrtest lay them out, with
made-up numbers, and checks the verdict and exit code:
  good data -> PASS (0); one hash differs -> C0 FAIL (1); a tick run off the
  grid -> T1 FAIL (1); tick throughput 5% under ema -> T4 FAIL (1); a cost
  group missing -> INCOMPLETE (2); one present woken 4 ms late -> T2 FAIL
  with the runt counted as after a late wake-up; the advisory line names
  refresh / N and never says it is applied.
Usage: tools/afrtest/test_report.py   SPDX-License-Identifier: MIT
"""
import json
import os
import random
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPORT = os.path.join(HERE, "p1b_report.py")


def mk(run, pacer, fps, low, cv, hz=165.0, frames=300, grid=True, hashes=False, bad_hash_at=None, seed=1,
       late_at=None):
    rng = random.Random(seed)
    os.makedirs(os.path.join(run, "app"), exist_ok=True)
    with open(os.path.join(run, "summary.json"), "w") as f:
        json.dump({"avg_fps": fps, "fps_1pct_low": low, "interval_cv": cv, "runts": 1 if late_at is not None else 0}, f)
    cfg = {"pacer": pacer, "tick_hz": str(hz) if pacer == "tick" else "null",
           "tick_div": "1" if pacer == "tick" else "null", "warmup": "30"}
    with open(os.path.join(run, "app", "summary.json"), "w") as f:
        json.dump({"config": cfg, "latency_ms_p50": 18.0, "latency_ms_p99": 20.0}, f)
    per, t = 1e9 / hz, 1e9
    with open(os.path.join(run, "app", "frames-detail.csv"), "w") as d, open(os.path.join(run, "app", "frames.csv"), "w") as c:
        d.write("frame,present_ns,gpu,hash,share0,cost_ns,sleep_late_ns\n")
        c.write("frame,present_ns,gpu\n")
        for i in range(frames):
            if pacer == "tick":
                t += per * (1 if fps >= hz * 0.98 else rng.choice([1, 1, 2]))
                if not grid:
                    t += rng.uniform(0.6e6, 2.5e6)
            else:
                t += 1e9 / fps
            h = f"{(i * 2654435761) & 0xffffffff:016x}" if hashes else "0"
            if bad_hash_at is not None and i == bad_hash_at:
                h = "deadbeefdeadbeef"
            late = 4_000_000 if late_at is not None and i == late_at else 0  # woke 4 ms after its tick
            d.write(f"{i},{int(t) + late},{i % 2},{h},0.4,6000000,{late}\n")
            c.write(f"{i},{int(t) + late},{i % 2}\n")


def build(root, *, bad_hash=False, off_grid=False, slow_tick=False, drop_24=False, late_wake=False):
    mk(f"{root}/check/check-gpu1", "off", 80, 70, 0.02, hashes=True)
    mk(f"{root}/check/check-afr-2-3-tick", "tick", 130, 82, 0.3, hashes=True, bad_hash_at=150 if bad_hash else None)
    for r in (1, 2, 3):
        for c, fe, le in (("6ms", 290, 270), ("12ms", 135, 121), ("24ms", 68, 63)):
            if drop_24 and c == "24ms":
                continue
            ft = min(165, fe) * (0.95 if slow_tick and c != "6ms" else 1.0)
            mk(f"{root}/repeat/{c}-afr-2-3-tick-r{r}", "tick", ft, min(165, le) * 0.7, 0.3,
               grid=not (off_grid and c == "12ms" and r == 1), seed=r,
               late_at=200 if late_wake and c == "6ms" and r == 2 else None)
            mk(f"{root}/repeat/{c}-afr-2-3-ema-r{r}", "ema", fe, le, 0.024)


def report(root):
    p = subprocess.run([sys.executable, REPORT, "pacer", root], capture_output=True, text=True)
    return p.returncode, p.stdout


cases = [
    ("good data", {}, 0, ["| C0 |", "PASS", "Verdict: PASS"]),
    ("one hash differs", {"bad_hash": True}, 1, ["| C0 | AFR tick hashes = GPU1 alone | FAIL", "1 differ (first 150)"]),
    ("tick run off the grid", {"off_grid": True}, 1, ["| T1 | tick intervals on the grid | FAIL"]),
    ("tick 5% slower than ema", {"slow_tick": True}, 1, ["| T4 | 12ms tick throughput | FAIL", "-5.0%"]),
    ("24 ms runs missing", {"drop_24": True}, 2, ["MISSING", "24ms: tick 0 / ema 0", "Verdict: INCOMPLETE"]),
    ("one late wake-up in a tick run", {"late_wake": True}, 1,
     ["| T2 | tick runts | FAIL | 1 in 9 tick runs (1 right after a late wake-up of the present thread, 0 other)",
      "| T1 | tick intervals on the grid | PASS"]),
]
fails = 0
for name, kw, want_rc, needles in cases:
    root = tempfile.mkdtemp(prefix="o2g-report-")
    try:
        build(root, **kw)
        rc, out = report(root)
        missing = [n for n in needles if n not in out]
        ok = rc == want_rc and not missing
        if name == "good data":
            adv = [l for l in out.splitlines() if l.startswith("- 12ms: stream avg")]
            ok = ok and adv and "refresh / 2 = 82.5 Hz" in adv[0] and "never applied" in out
        print(f"{'ok  ' if ok else 'FAIL'} {name}: rc {rc} (want {want_rc})" + (f", missing {missing}" if missing else ""))
        fails += not ok
    finally:
        shutil.rmtree(root)
print(f"report test: {len(cases) - fails} passed, {fails} failed")
sys.exit(1 if fails else 0)
