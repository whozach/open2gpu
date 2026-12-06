#!/usr/bin/env bash
# Open2GPU P1b-4: F5 configurations repeated (interleaved), for mean and spread.
# Usage: tools/afrtest/run_p1b_repeat.sh [OUTDIR]  (Env: O2G_PRERUN, REPEATS, COSTS, SINGLES, AFR_SPLITS, PAUSE;
#        SINGLES="" skips the one-GPU runs)
# SPDX-License-Identifier: MIT
set -euo pipefail
source "$(dirname "$0")/run_p1b_common.sh"
OUT=$(realpath -m "${1:-$ROOT/build/p1b-repeat}")
mkdir -p "$OUT"
REPEATS=${REPEATS:-3}
COSTS=${COSTS:-"6ms:291:900 12ms:584:600 24ms:1169:300"}
SINGLES=${SINGLES-"gpu0 gpu1"}
AFR_SPLITS=${AFR_SPLITS:-"2:3 auto auto+st"}
PAUSE=${PAUSE:-5}
for r in $(seq 1 "$REPEATS"); do
  for c in $COSTS; do
    IFS=: read -r name steps frames <<<"$c"
    for g in $SINGLES; do
      run "$name-$g-r$r" single --gpu "$g" --steps "$steps" --frames "$frames" --warmup 30; sleep "$PAUSE"
    done
    for sp in $AFR_SPLITS; do
      # shellcheck disable=SC2046
      run "$name-afr-$(split_label "$sp")-r$r" afr --gpus gpu0,gpu1 $(split_args "$sp") --steps "$steps" --frames "$frames" --warmup 30
      sleep "$PAUSE"
    done
  done
done
python3 "$ROOT/tools/afrtest/p1b_report.py" repeat "$OUT" | tee "$OUT/report.txt"
