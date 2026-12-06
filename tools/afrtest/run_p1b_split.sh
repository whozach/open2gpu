#!/usr/bin/env bash
# Open2GPU P1b-1: automatic split vs fixed splits, through the bench runner,
# plus a load change on the display GPU (a short headless burn on GPU0 only).
# Usage: tools/afrtest/run_p1b_split.sh [OUTDIR]   (from the repo root, after building afrtest)
# Env:   O2G_PRERUN   command run before every GPU run (e.g. wait until no other test runs)
#        COSTS / SPLITS / BURN_SPLITS override the lists below (SPLITS="" or BURN_SPLITS=""
#        skips that part); BURN_REPEATS = burn runs per split (default 1, labels -rN when > 1).
# SPDX-License-Identifier: MIT
set -euo pipefail
source "$(dirname "$0")/run_p1b_common.sh"
OUT=$(realpath -m "${1:-$ROOT/build/p1b-split}")
mkdir -p "$OUT"

# cost label : steps (0.0205 ms per step on GPU1 at 2560x1440) : measured frames
COSTS=${COSTS:-"6ms:291:900 12ms:584:600 24ms:1169:300"}
SPLITS=${SPLITS-"1:1 2:3 4:5 auto auto+st"}
BURN_SPLITS=${BURN_SPLITS-"2:3 auto"}
BURN_REPEATS=${BURN_REPEATS:-1}


# 1) Auto vs fixed splits at three costs.
for c in $COSTS; do
  IFS=: read -r name steps frames <<<"$c"
  for sp in $SPLITS; do
    # shellcheck disable=SC2046
    run "$name-afr-$(split_label "$sp")" afr --gpus gpu0,gpu1 $(split_args "$sp") --steps "$steps" --frames "$frames" --warmup 30
  done
done

# 2) Load change: 12 ms scene, ~11 s run. After ~4 s of AFR a burn starts on GPU0
#    only (6 ms frames capped at 60 fps, headless, ~45 MiB VRAM) for 4 s.
for r in $(seq 1 "$BURN_REPEATS"); do
for sp in $BURN_SPLITS; do
  label="burn-12ms-afr-$(split_label "$sp")"
  [ "$BURN_REPEATS" -gt 1 ] && label="$label-r$r"
  # The load starts next to the run (inside its guard window): 3 s idle sample by the
  # runner + ~1 s start-up + the ramp-up, then ~4 s of AFR before the burn.
  BG_CMD="sleep $(awk -v r="$RAMP_S" 'BEGIN{print r + 8}'); exec \"\$B\" --gpu gpu0 --steps 291 --frames 240 --warmup 0 --max-fps 60 --pacer off --ramp-s $RAMP_S \
      --out \"$OUT/$label-burner\" > \"$OUT/$label-burner.log\" 2>&1"
  # shellcheck disable=SC2046
  BG_CMD=$BG_CMD run "$label" afr --gpus gpu0,gpu1 $(split_args "$sp") --steps 584 --frames 1500 --warmup 30
done
done

python3 "$ROOT/tools/afrtest/p1b_report.py" split "$OUT" | tee "$OUT/report.txt"
