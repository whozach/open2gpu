#!/usr/bin/env bash
# Open2GPU P1b-1 acceptance: snapped automatic split (--split auto) vs fixed 2:3.
# One slot on an idle GPU pair, under the GPU lock, in this order:
#   repeat   3 runs each of 2:3 and auto at 6 / 12 / 24 ms, no extra load (interleaved)
#   burn     3 runs each of 2:3 and auto at 12 ms with a 4 s load on GPU0 (6 ms frames, 60 fps)
#   lowcost  2:3 and auto at 3 / 4.5 ms (for the record; not an acceptance criterion)
#   rss      resident-memory check over ~30,000 frames (the frame-log memory fix)
# Then `p1b_report.py accept` prints PASS / FAIL per criterion and a verdict
# (exit 0 pass, 1 fail -> keep 2:3 as the default, 2 runs missing).
# Every GPU run goes through run_p1b_common.sh: the GPU guard before and after,
# the stop file, a >= 10 s idle gap, and the load ramp.
# Usage: tools/afrtest/run_p1b_snap_accept.sh OUTDIR
# Env:   O2G_GUARD, O2G_STOP_FILE (both required), O2G_PRERUN, RAMP_S, IDLE_GAP,
#        PARTS ("repeat burn lowcost rss": a subset reruns parts into the same OUTDIR),
#        PACER (tick | ema | off; unset = afrtest's default, tick). Both splits run with the same pacer;
#        the report names it.
# SPDX-License-Identifier: MIT
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
source "$HERE/run_p1b_common.sh"
OUT=$(realpath -m "${1:?usage: $0 OUTDIR}")
PARTS=${PARTS:-"repeat burn lowcost rss"}
[ -n "${O2G_GUARD:-}" ] && [ -n "${O2G_STOP_FILE:-}" ] || { echo "FAILED: set O2G_GUARD and O2G_STOP_FILE - not starting"; exit 3; }
mkdir -p "$OUT"
B_HELP=$("$B" --help 2>&1 || true)  # read whole: a grep -q pipe can end the writer early (SIGPIPE under pipefail)
grep -q -- --snap <<<"$B_HELP" || { echo "FAILED: $B has no --snap (rebuild afrtest) - not starting"; exit 1; }

part() {  # name, command...: each part is its own runner; the stop file is checked before each
  local name=$1; shift
  case " $PARTS " in *" $name "*) ;; *) return 0 ;; esac
  [ ! -e "$O2G_STOP_FILE" ] || { echo "STOP: $O2G_STOP_FILE exists - stopping before $name"; exit 3; }
  echo "=== $name start $(date +%T)"
  local rc=0
  "$@" > "$OUT/$name.out" 2>&1 || rc=$?
  # rc 7: the runs ran but the part's own report refused simulated input (docs/rehearsal.md); the
  # acceptance report below refuses the whole folder the same way, so go on to the next part.
  if [ "$rc" -eq 3 ]; then echo "=== $name STOPPED (rc 3: guard, stop file or O2G_PRERUN; see $OUT/$name.out)"; tail -3 "$OUT/$name.out"; exit 3; fi
  if [ "$rc" -ne 0 ] && [ "$rc" -ne 7 ]; then echo "=== $name FAILED (rc $rc, see $OUT/$name.out)"; tail -3 "$OUT/$name.out"; exit 1; fi
  echo "=== $name end $(date +%T)$([ "$rc" -eq 7 ] && echo ' (its report refused simulated input)')"
  sleep "$IDLE_GAP"  # the next part's runner starts with no memory of this one's last run
}

part repeat env REPEATS=3 SINGLES="" AFR_SPLITS="2:3 auto" COSTS="6ms:291:900 12ms:584:600 24ms:1169:300" \
  "$HERE/run_p1b_repeat.sh" "$OUT/repeat"
part burn env SPLITS="" BURN_SPLITS="2:3 auto" BURN_REPEATS=3 "$HERE/run_p1b_split.sh" "$OUT/burn"
part lowcost env COSTS="3ms:146:1000 4.5ms:220:700" SPLITS="2:3 auto" BURN_SPLITS="" \
  "$HERE/run_p1b_split.sh" "$OUT/lowcost"
part rss "$HERE/run_rss_check.sh" "$OUT/rss" "afrtest=$B"

set +e
python3 "$HERE/p1b_report.py" accept "$OUT" | tee "$OUT/accept.txt"
rc=${PIPESTATUS[0]}
set -e
grep -h "guard rc=" "$OUT"/*/*/guard.rc 2>/dev/null | sort | uniq -c | sed 's/^/guard: /' | tee -a "$OUT/accept.txt"
exit "$rc"
