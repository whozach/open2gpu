#!/usr/bin/env bash
# Open2GPU: the pre-registered claim series split 2:3 vs 1:1 (docs/acceptance-criteria.md, PREREG-1).
# AFR on gpu0,gpu1 at 6 / 12 / 24 ms, 2 frames in flight, the same pacer in both arms (PACER, unset =
# afrtest's default: tick), 5 repeats; within a repeat the arm that runs first alternates (odd: 1:1
# first, even: 2:3 first). Runs land in OUTDIR/split/<cost>-afr-<1-1|2-3>-r<N>. An invalid pair may be
# replaced by repeats 6 and 7 (REPEATS=7 with FIRST=6 reruns only those; at most 2 per cost).
# Then `p1b_report.py claim-split OUTDIR` states which claims hold (exit 0 complete, 2 incomplete).
# Every GPU run goes through run_p1b_common.sh: guard, stop file, sampling gate, idle gap, ramp.
# Usage: tools/afrtest/run_split_claim.sh OUTDIR
# Env:   O2G_GUARD, O2G_STOP_FILE (required), O2G_PRERUN, O2G_BENCH, GPU_SAMPLING, RAMP_S, IDLE_GAP,
#        PACER, REPEATS (5), FIRST (1)
# SPDX-License-Identifier: MIT
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
source "$HERE/run_p1b_common.sh"
OUT=$(realpath -m "${1:?usage: $0 OUTDIR}")
REPEATS=${REPEATS:-5}
FIRST=${FIRST:-1}
O=$OUT/split
mkdir -p "$O"
for r in $(seq "$FIRST" "$REPEATS"); do
  for c in "6ms:291:900" "12ms:584:600" "24ms:1169:300"; do
    IFS=: read -r name steps frames <<<"$c"
    order="1:1 2:3"; [ $((r % 2)) -eq 0 ] && order="2:3 1:1"
    for sp in $order; do
      OUT=$O run "$name-afr-${sp/:/-}-r$r" afr --gpus gpu0,gpu1 --split "$sp" --inflight 2 \
          --steps "$steps" --frames "$frames" --warmup 30
    done
  done
done
set +e
python3 "$HERE/p1b_report.py" claim-split "$OUT" | tee "$OUT/claims.txt"
rc=${PIPESTATUS[0]}
set -e
grep -h "guard rc=" "$O"/*/guard.rc 2>/dev/null | sort | uniq -c | sed 's/^/guard: /' | tee -a "$OUT/claims.txt"
python3 "$HERE/p1b_report.py" --verdict "$OUT" > "$OUT/verdict.txt" 2>&1 || true  # the one PREREG-1 verdict line
exit "$rc"
