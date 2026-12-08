#!/usr/bin/env bash
# Open2GPU: tick (default) vs ema pacer on two GPUs, through the bench runner.
#   check   correctness first: GPU1 alone and AFR 2:3 with tick, 12 ms scene, every frame
#           hashed; the same frame numbers must hash the same
#   repeat  AFR 2:3, 2 frames in flight, 6 / 12 / 24 ms, tick and ema, 5 runs each, interleaved; the
#           arm that runs first alternates by repeat (odd: tick first, even: ema first; PREREG-1)
#   burn    12 ms with a 4 s load on GPU0 (6 ms frames at 60 fps), tick and ema, 1 run each
#   options (not in the default PARTS) 6 / 12 ms, tick with --tick-div 2, --unshown 2, --latest-ready,
#           1 run each, for the record (no rule)
# Then `p1b_report.py pacer OUTDIR` prints PASS / FAIL per rule (see GPU-PLAN.md) and exits
# 0 pass, 1 fail, 2 runs missing; `p1b_report.py claim-pacer OUTDIR` then states which of the
# pre-registered claims (docs/acceptance-criteria.md) the series supports (claims.txt).
# Every GPU run goes through run_p1b_common.sh: guard before and after, stop file, >= 10 s
# idle gap, load ramp. The pacer is named on every afrtest command line (--pacer).
# Usage: tools/afrtest/run_pacer_compare.sh OUTDIR
# Env:   O2G_GUARD, O2G_STOP_FILE (required), O2G_PRERUN, O2G_BENCH, GPU_SAMPLING, RAMP_S,
#        IDLE_GAP, TICK_HZ (165: the display's refresh rate as the user sets it, never a GPU-measured
#        number), PARTS ("check repeat burn"), REPEATS (5; the claims need 5 valid pairs), FIRST (1;
#        FIRST=6 REPEATS=7 PARTS=repeat runs only the replacement pairs, docs/acceptance-criteria.md)
# SPDX-License-Identifier: MIT
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
unset PACER  # each run names its pacer
source "$HERE/run_p1b_common.sh"
OUT=$(realpath -m "${1:?usage: $0 OUTDIR}")
PARTS=${PARTS:-"check repeat burn"}
REPEATS=${REPEATS:-5}
FIRST=${FIRST:-1}
TICK_HZ=${TICK_HZ:-165}
mkdir -p "$OUT"
want() { case " $PARTS " in *" $1 "*) return 0 ;; esac; return 1; }
want repeat && claim_pins_or_refuse "$TICK_HZ"    # PREREG-1 amendment 2 pins (RAMP_S 1.5, TICK_HZ 165, O2G_PACER_DIV 1): refuse, never spend the series
pargs() { [ "$1" = tick ] && echo "--pacer tick --tick-hz $TICK_HZ" || echo "--pacer $1"; }

if want check; then
  O=$OUT/check
  mkdir -p "$O"
  OUT=$O run "check-gpu1" single --gpu gpu1 --pacer off --steps 584 --frames 300 --warmup 30 --hash-every 1
  # shellcheck disable=SC2046
  OUT=$O run "check-afr-2-3-tick" afr --gpus gpu0,gpu1 --split 2:3 $(pargs tick) --inflight 2 \
      --steps 584 --frames 300 --warmup 30 --hash-every 1
fi

if want repeat; then
  O=$OUT/repeat
  mkdir -p "$O"
  for r in $(seq "$FIRST" "$REPEATS"); do
    for c in "6ms:291:900" "12ms:584:600" "24ms:1169:300"; do
      IFS=: read -r name steps frames <<<"$c"
      order="tick ema"; [ $((r % 2)) -eq 0 ] && order="ema tick"   # alternate which arm runs first
      for p in $order; do
        # shellcheck disable=SC2046
        OUT=$O run "$name-afr-2-3-$p-r$r" afr --gpus gpu0,gpu1 --split 2:3 $(pargs $p) --inflight 2 \
            --steps "$steps" --frames "$frames" --warmup 30
      done
    done
  done
fi

if want options; then
  O=$OUT/options
  mkdir -p "$O"
  for c in "6ms:291:900" "12ms:584:600"; do
    IFS=: read -r name steps frames <<<"$c"
    for opt in "div2:--tick-div 2" "unshown2:--unshown 2" "latest:--latest-ready"; do
      # shellcheck disable=SC2046,SC2086
      OUT=$O run "$name-afr-2-3-tick-${opt%%:*}" afr --gpus gpu0,gpu1 --split 2:3 $(pargs tick) ${opt#*:} \
          --inflight 2 --steps "$steps" --frames "$frames" --warmup 30
    done
  done
fi

if want burn; then
  O=$OUT/burn
  mkdir -p "$O"
  for p in tick ema; do
    label="burn-12ms-afr-2-3-$p"
    BG_CMD="sleep $(awk -v r="$RAMP_S" 'BEGIN{print r + 8}'); exec \"\$B\" --gpu gpu0 --steps 291 --frames 240 --warmup 0 --max-fps 60 --pacer off --ramp-s $RAMP_S \
        --out \"$O/$label-burner\" > \"$O/$label-burner.log\" 2>&1"
    # shellcheck disable=SC2046
    OUT=$O BG_CMD=$BG_CMD run "$label" afr --gpus gpu0,gpu1 --split 2:3 $(pargs $p) --inflight 2 \
        --steps 584 --frames 1500 --warmup 30
  done
fi

set +e
python3 "$HERE/p1b_report.py" pacer "$OUT" | tee "$OUT/pacer-report.txt"
rc=${PIPESTATUS[0]}
set -e
python3 "$HERE/p1b_report.py" claim-pacer "$OUT" > "$OUT/claims.txt" 2>&1 || true
python3 "$HERE/p1b_report.py" --verdict "$OUT" > "$OUT/verdict.txt" 2>&1 || true  # the one PREREG-1 verdict line
grep -h "guard rc=" "$OUT"/*/*/guard.rc 2>/dev/null | sort | uniq -c | sed 's/^/guard: /' | tee -a "$OUT/pacer-report.txt"
exit "$rc"
