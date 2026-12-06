#!/usr/bin/env bash
# Open2GPU P1b: where does the periodic submit stall land? (seen every 850
# frames with AFR 2:3). Per total frames -> 851, 1701; per frame of the second
# GPU -> ~1021 with 1:1. No hash readback (keeps pacing clean).
# Usage: tools/afrtest/run_p1b_stall.sh [OUTDIR]  (Env: O2G_PRERUN)
# SPDX-License-Identifier: MIT
set -euo pipefail
source "$(dirname "$0")/run_p1b_common.sh"
OUT=$(realpath -m "${1:-$ROOT/build/p1b-stall}")
mkdir -p "$OUT"
run "stall-afr-2-3" afr --gpus gpu0,gpu1 --split 2:3 --steps 584 --frames 2070 --warmup 30
run "stall-afr-1-1" afr --gpus gpu0,gpu1 --split 1:1 --steps 584 --frames 2070 --warmup 30
run "stall-gpu1"    single --gpu gpu1 --steps 584 --frames 2070 --warmup 30
python3 - "$OUT" <<'PY'
import csv, os, statistics, sys
out = sys.argv[1]
for run in ("stall-afr-2-3", "stall-afr-1-1", "stall-gpu1"):
    p = os.path.join(out, run, "app", "frames-detail.csv")
    rows = list(csv.DictReader(open(p)))
    sub = {int(r["frame"]): int(r["submit_ns"]) for r in rows}
    gpu = {int(r["frame"]): r["gpu"] for r in rows}
    # Gap between consecutive submits, compared with the same position in the
    # routing pattern (AFR) or with the median (single GPU).
    gaps = {f: (sub[f] - sub[f - 1]) / 1e6 for f in sub if f - 1 in sub}
    period = 5 if "2-3" in run else (2 if "1-1" in run else 1)
    byPos = {}
    for f, g in gaps.items():
        byPos.setdefault(f % period, []).append(g)
    med = {k: statistics.median(v) for k, v in byPos.items()}
    stalls = [(f, round(g - med[f % period], 2)) for f, g in sorted(gaps.items()) if g - med[f % period] > 1.0]
    n1, idx = 0, {}
    for f in sorted(gpu):
        if gpu[f] == "1":
            idx[f] = n1
            n1 += 1
    print(f"{run}: stalls (frame, extra ms) {stalls[:12]}")
    print(f"   GPU1 frame index of frame-1: {[idx.get(f - 1) for f, _ in stalls[:12]]}")
PY
