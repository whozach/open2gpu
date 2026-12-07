#!/usr/bin/env bash
# Open2GPU: which call holds the submit stall (GPU-PLAN.md step 3; docs/p1b-runt-and-stall.md).
# Three runs with --trace-submit, through the bench runner and the guard like every GPU run:
#   A  GPU1 alone, 1.5 ms frames (73 steps), 5,200 frames: stalls near every ~1,020th submission
#   B  AFR 2:3, 12 ms (584 steps), 2,070 frames: the same call, or the copy-out path
#   C  as B with --submit-thread: the stall moves to the submit thread, shown intervals unchanged
# Then `frame_log_analysis.py trace` on each run's app/submit-trace.csv into OUTDIR/<run>.trace.txt.
# For the record: no pass/fail. Exit: 0 done (or the first non-zero analysis exit, e.g. 7 for
# simulated input), 1 a run failed, 3 stopped by the guard or the stop file.
# Usage: tools/afrtest/run_submit_trace.sh OUTDIR
# Env:   O2G_GUARD, O2G_STOP_FILE (required), O2G_PRERUN, O2G_BENCH, GPU_SAMPLING, RAMP_S, IDLE_GAP,
#        RUNS ("A B C": a subset reruns those)
# SPDX-License-Identifier: MIT
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
source "$HERE/run_p1b_common.sh"
OUT=$(realpath -m "${1:?usage: $0 OUTDIR}")
RUNS=${RUNS:-"A B C"}
mkdir -p "$OUT"
B_HELP=$("$B" --help 2>&1 || true)  # read whole: a grep -q pipe can end the writer early (SIGPIPE under pipefail)
grep -q -- --trace-submit <<<"$B_HELP" || { echo "FAILED: $B has no --trace-submit (rebuild afrtest) - not starting"; exit 1; }
want() { case " $RUNS " in *" $1 "*) return 0 ;; esac; return 1; }
labels=()
if want A; then run "trace-a-gpu1-1.5ms" single --gpu gpu1 --steps 73 --frames 5200 --warmup 30 --trace-submit; labels+=(trace-a-gpu1-1.5ms); fi
if want B; then run "trace-b-afr-2-3-12ms" afr --gpus gpu0,gpu1 --split 2:3 --steps 584 --frames 2070 --warmup 30 --trace-submit; labels+=(trace-b-afr-2-3-12ms); fi
if want C; then run "trace-c-afr-2-3-12ms-st" afr --gpus gpu0,gpu1 --split 2:3 --submit-thread --steps 584 --frames 2070 --warmup 30 --trace-submit; labels+=(trace-c-afr-2-3-12ms-st); fi
rc=0
for l in "${labels[@]}"; do
  arc=0
  python3 "$HERE/frame_log_analysis.py" trace "$OUT/$l/app/submit-trace.csv" > "$OUT/$l.trace.txt" 2>&1 || arc=$?
  echo "trace $l: exit $arc (see $OUT/$l.trace.txt)"; head -3 "$OUT/$l.trace.txt"
  [ "$rc" -ne 0 ] || rc=$arc
done
grep -h "guard rc=" "$OUT"/*/guard.rc 2>/dev/null | sort | uniq -c | sed 's/^/guard: /'
exit "$rc"
