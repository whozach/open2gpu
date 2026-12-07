# SPDX-License-Identifier: MIT
"""Synthetic frame source for the self-test: writes a METRICS.md frame CSV with known pacing.

It uses no GPU; it only proves the runner end to end (launch, sampling, frame reading, summary, compare).
  python3 -m o2gbench.synthload --out frames.csv --fps 100 --seconds 3 --gpus 0,1
Frames are assigned to the listed GPUs round-robin (AFR-like when two are given).
"""
import argparse
import random
import time


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True)
    ap.add_argument("--fps", type=float, default=100)
    ap.add_argument("--seconds", type=float, default=3)
    ap.add_argument("--gpus", default="0")
    ap.add_argument("--jitter-ms", type=float, default=0.0, help="uniform +- jitter on each frame deadline")
    ap.add_argument("--seed", type=int, default=1)
    a = ap.parse_args(argv)
    gpus = [int(g) for g in a.gpus.split(",")]
    rnd = random.Random(a.seed)
    period = int(1e9 / a.fps)
    n = int(a.seconds * a.fps)
    t0 = time.monotonic_ns()
    rows = []
    for i in range(n):
        target = t0 + (i + 1) * period + int(rnd.uniform(-a.jitter_ms, a.jitter_ms) * 1e6)
        while True:
            d = target - time.monotonic_ns()
            if d <= 0:
                break
            time.sleep(d / 1e9 if d > 2_000_000 else 0)  # sleep, then spin the last 2 ms for precise pacing
        rows.append(f"{i},{time.monotonic_ns()},{gpus[i % len(gpus)]}\n")
    with open(a.out, "w") as f:
        f.write("frame,present_ns,gpu\n")
        f.writelines(rows)


if __name__ == "__main__":
    main()
