#!/usr/bin/env bash
# Open2GPU P1b-3: latency from frame submit (CPU) to shown, 1 GPU vs AFR,
# 2 vs 3 frames in flight, pacer on/off.
# Usage: tools/afrtest/run_p1b_latency.sh [OUTDIR]  (Env: O2G_PRERUN, COSTS, SPLITS)
# SPDX-License-Identifier: MIT
set -euo pipefail
source "$(dirname "$0")/run_p1b_common.sh"
OUT=$(realpath -m "${1:-$ROOT/build/p1b-latency}")
mkdir -p "$OUT"
COSTS=${COSTS:-"6ms:291:900 12ms:584:600 24ms:1169:300"}
SPLITS=${SPLITS:-"2:3 2:3+st"}
for c in $COSTS; do
  IFS=: read -r name steps frames <<<"$c"
  for q in 2 3; do
    run "$name-gpu1-q$q" single --gpu gpu1 --steps "$steps" --frames "$frames" --warmup 30 --inflight "$q"
    for sp in $SPLITS; do
      # shellcheck disable=SC2046
      run "$name-afr-$(split_label "$sp")-q$q" afr --gpus gpu0,gpu1 $(split_args "$sp") --steps "$steps" --frames "$frames" --warmup 30 --inflight "$q"
    done
  done
  run "$name-afr-2-3-q2-pacer-off" afr --gpus gpu0,gpu1 --split 2:3 --steps "$steps" --frames "$frames" --warmup 30 --inflight 2 --pacer off
done
python3 "$ROOT/tools/afrtest/p1b_report.py" latency "$OUT" | tee "$OUT/report.txt"
