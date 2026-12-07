#!/usr/bin/env bash
# Open2GPU P1/F5: 1 GPU vs 2-GPU AFR on the synthetic scene, through the
# bench runner (tools/bench). Headless; each run is a few seconds.
# Usage: tools/afrtest/run_f5.sh [OUTDIR]   (from the repo root, after building afrtest)
# Env:   O2G_GUARD, O2G_STOP_FILE (required), O2G_PRERUN, RAMP_S, IDLE_GAP or GAP (10 s idle
#        between runs), GPU_SAMPLING (none|5|2|1, default none; 2|1 only if cleared), O2G_BENCH (see run_p1b_common.sh)
# SPDX-License-Identifier: MIT
set -euo pipefail
# GPU safety: run() from run_p1b_common.sh (guard around every run, idle gap, ramp).
# Sourcing it comes first: while GPU1_IN_VM or GPU1_VM_ONLY exists next to the stop file it
# refuses with exit 2 before this script makes its folder or starts anything.
source "$(dirname "$0")/run_p1b_common.sh"
OUT=$(realpath -m "${1:-$ROOT/build/f5}")
mkdir -p "$OUT"

# cost label : steps (calibrated on GPU1: 0.0205 ms per step at 2560x1440) : measured frames
COSTS="6ms:291:900 12ms:584:600 24ms:1169:300"
SPLITS=${SPLITS:-"1:1 2:3 4:5"}

for c in $COSTS; do
  IFS=: read -r name steps frames <<<"$c"
  run "$name-gpu0" single --gpu gpu0 --steps "$steps" --frames "$frames" --warmup 30
  run "$name-gpu1" single --gpu gpu1 --steps "$steps" --frames "$frames" --warmup 30
  for sp in $SPLITS; do
    run "$name-afr-${sp/:/-}" afr --gpus gpu0,gpu1 --split "$sp" --steps "$steps" --frames "$frames" --warmup 30
  done
done

# Speedups vs each single-GPU baseline.
for c in $COSTS; do
  IFS=: read -r name _ _ <<<"$c"
  others=()
  for sp in $SPLITS; do others+=("$OUT/$name-afr-${sp/:/-}"); done
  echo "=== $name vs GPU1 alone" | tee -a "$OUT/compare.txt"
  "$BENCH" compare "$OUT/$name-gpu1" "${others[@]}" | tee -a "$OUT/compare.txt"
  echo "=== $name vs GPU0 (with desktop)" | tee -a "$OUT/compare.txt"
  "$BENCH" compare "$OUT/$name-gpu0" "${others[@]}" | tee -a "$OUT/compare.txt"
done
