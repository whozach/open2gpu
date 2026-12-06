#!/usr/bin/env bash
# Open2GPU P1b-2: where AFR stops paying off. 1 GPU vs AFR at low scene cost,
# plus variants at 3 ms (pacer off, spin before show, frames in flight) and
# every AFR run again with a separate submit thread.
# Usage: tools/afrtest/run_p1b_lowcost.sh [OUTDIR]  (Env: O2G_PRERUN, COSTS, AFR_SPLITS)
# SPDX-License-Identifier: MIT
set -euo pipefail
source "$(dirname "$0")/run_p1b_common.sh"
OUT=$(realpath -m "${1:-$ROOT/build/p1b-lowcost}")
mkdir -p "$OUT"
# label : steps (0.0205 ms/step on GPU1) : frames (~3 s)
COSTS=${COSTS:-"1.5ms:73:2000 3ms:146:1000 4.5ms:220:700 6ms:291:500"}
AFR_SPLITS=${AFR_SPLITS:-"2:3 auto"}
for c in $COSTS; do
  IFS=: read -r name steps frames <<<"$c"
  run "$name-gpu1" single --gpu gpu1 --steps "$steps" --frames "$frames" --warmup 60
  run "$name-gpu0" single --gpu gpu0 --steps "$steps" --frames "$frames" --warmup 60
  for sp in $AFR_SPLITS; do
    run "$name-afr-${sp/:/-}" afr --gpus gpu0,gpu1 --split "$sp" --steps "$steps" --frames "$frames" --warmup 60
  done
done
# Variants at 3 ms (2:3 split)
run "3ms-afr-2-3-pacer-off" afr --gpus gpu0,gpu1 --split 2:3 --steps 146 --frames 1000 --warmup 60 --pacer off
run "3ms-afr-2-3-spin300"   afr --gpus gpu0,gpu1 --split 2:3 --steps 146 --frames 1000 --warmup 60 --spin-us 300
run "3ms-afr-2-3-inflight2" afr --gpus gpu0,gpu1 --split 2:3 --steps 146 --frames 1000 --warmup 60 --inflight 2
run "3ms-afr-2-3-inflight4" afr --gpus gpu0,gpu1 --split 2:3 --steps 146 --frames 1000 --warmup 60 --inflight 4
# Submit thread: showing a finished frame never waits for a slow submit.
if "$B" --help | grep -q -- --submit-thread; then
  for c in $COSTS; do
    IFS=: read -r name steps frames <<<"$c"
    for sp in $AFR_SPLITS; do
      run "$name-afr-${sp/:/-}-subthread" afr --gpus gpu0,gpu1 --split "$sp" --steps "$steps" --frames "$frames" --warmup 60 --submit-thread
    done
  done
fi
python3 "$ROOT/tools/afrtest/p1b_report.py" lowcost "$OUT" | tee "$OUT/report.txt"
