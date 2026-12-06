#!/usr/bin/env bash
# Open2GPU P1b-3: latency from frame submit (CPU) to shown, 1 GPU vs AFR,
# 2 vs 3 frames in flight, pacer on/off.
# Usage: tools/afrtest/run_p1b_latency.sh [OUTDIR]  (Env: O2G_PRERUN, COSTS, SPLIT)
# SPDX-License-Identifier: MIT
set -euo pipefail
source "$(dirname "$0")/run_p1b_common.sh"
OUT=$(realpath -m "${1:-$ROOT/build/p1b-latency}")
mkdir -p "$OUT"
COSTS=${COSTS:-"6ms:291:900 12ms:584:600 24ms:1169:300"}
SPLIT=${SPLIT:-2:3}
for c in $COSTS; do
  IFS=: read -r name steps frames <<<"$c"
  for q in 2 3; do
    run "$name-gpu1-q$q" single --gpu gpu1 --steps "$steps" --frames "$frames" --warmup 30 --inflight "$q"
    run "$name-afr-q$q" afr --gpus gpu0,gpu1 --split "$SPLIT" --steps "$steps" --frames "$frames" --warmup 30 --inflight "$q"
  done
  run "$name-afr-q2-pacer-off" afr --gpus gpu0,gpu1 --split "$SPLIT" --steps "$steps" --frames "$frames" --warmup 30 --inflight 2 --pacer off
done
python3 "$ROOT/tools/afrtest/p1b_report.py" latency "$OUT" | tee "$OUT/report.txt"
