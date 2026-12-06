# Open2GPU: shared helpers for the afrtest runner scripts (sourced).
# Env: O2G_GUARD (required: path to the team's GPU guard script),
#      O2G_STOP_FILE (required: the crash watcher's stop file; no run starts while it exists),
#      O2G_PRERUN,
#      RAMP_S (1.5), IDLE_GAP (10), O2G_BENCH_PROCS (0 = the bench runner lists no GPU processes).
# SPDX-License-Identifier: MIT
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
B=$ROOT/build/afrtest/afrtest
BENCH=$ROOT/tools/bench/o2g-bench
export O2G_BENCH_PROCS=${O2G_BENCH_PROCS:-0}
[ -x "$B" ] || { echo "build first: cmake -S tools/afrtest -B build/afrtest -G Ninja && cmake --build build/afrtest"; exit 1; }

prerun() { [ -z "${O2G_PRERUN:-}" ] || eval "$O2G_PRERUN"; }

# GPU safety (team rules): every GPU run goes through the team's guard script
# (O2G_GUARD = its path), starts at least IDLE_GAP s after the previous run
# ended, and ramps its load up and down over RAMP_S s (afrtest --ramp-s).
GUARD=${O2G_GUARD:-}
RAMP_S=${RAMP_S:-1.5}
IDLE_GAP=${IDLE_GAP:-10}
LAST_END=0
idle_gap() {
  local w=$(( LAST_END + IDLE_GAP - $(date +%s) ))
  if [ "$w" -gt 0 ]; then sleep "$w"; fi
  return 0
}
STOP_FILE=${O2G_STOP_FILE:-}
guard_pre() {  # dir: refuse to start (and end the series) unless the guard says the GPUs are healthy
  [ -n "$GUARD" ] || { echo "FAILED: O2G_GUARD is not set (path to the GPU guard script) - stopping"; exit 3; }
  [ -n "$STOP_FILE" ] || { echo "FAILED: O2G_STOP_FILE is not set (crash watcher's stop file) - stopping"; exit 3; }
  [ ! -e "$STOP_FILE" ] || { echo "STOP: $STOP_FILE exists - no GPU run starts, stopping the series"; exit 3; }
  mkdir -p "$1"
  "$GUARD" pre "$1" > "$1/guard.pre.txt" 2>&1 \
    || { echo "FAILED: guard refused to start $1 - stopping: $(tr '\n' ' ' < "$1/guard.pre.txt")"; exit 3; }
}
guard_post() {  # dir: rc 2 = correctable AER only (logged), rc >= 3 = stop the whole series
  local rc=0
  "$GUARD" post "$1" > "$1/guard.post.txt" 2>&1 || rc=$?
  echo "guard rc=$rc" > "$1/guard.rc"
  LAST_END=$(date +%s)
  if [ "$rc" -ge 3 ]; then echo "STOP: guard rc=$rc after $1 - stopping the series: $(tr '\n' ' ' < "$1/guard.post.txt")"; exit 3; fi
  if [ "$rc" -eq 2 ]; then echo "note: correctable AER during $1 (guard rc=2, logged)"; fi
  return 0
}

run() {  # label, mode, afrtest args...   (needs OUT; BG_CMD = command started next to the run, e.g. a burn load)
  local label=$1 mode=$2 brc=0 bg=
  shift 2
  [ -n "${SKIP_GAP:-}" ] || idle_gap
  prerun
  guard_pre "$OUT/$label"
  if [ -n "${BG_CMD:-}" ]; then ( eval "$BG_CMD" ) & bg=$!; fi
  "$BENCH" run --label "$label" --out "$OUT/$label" --mode "$mode" --scene raymarch-v1 \
      --resolution 2560x1440 --idle-seconds 3 --timeout 120 -- "$B" "$@" --ramp-s "$RAMP_S" --out '{APPDIR}' \
      > "$OUT/$label.log" 2>&1 || brc=$?
  if [ -n "$bg" ]; then wait "$bg" || echo "background load exit $? ($label)"; fi
  guard_post "$OUT/$label"
  [ "$brc" -eq 0 ] || { echo "FAILED: $label (see $OUT/$label.log)"; return 1; }
  grep -E '^result|1% low|split ' "$OUT/$label/stdout.log" 2>/dev/null | head -3 || true
  echo "ok $label"
}

# Split tokens: "2:3", "auto", "auto~0" (snap period, 0 = continuous shares),
# "auto@0.75" (display GPU headroom), each optionally with "+st" for a separate
# submit thread ("auto+st", "auto~0@0.75+st").
split_args() {
  local t=$1 st= h= sn=
  [ "$t" != "${t%+st}" ] && { st=" --submit-thread"; t=${t%+st}; }
  [ "$t" != "${t%@*}" ] && { h=" --headroom ${t#*@}"; t=${t%@*}; }
  [ "$t" != "${t%~*}" ] && { sn=" --snap ${t#*~}"; t=${t%~*}; }
  echo "--split $t$sn$h$st"
}
split_label() { local t=${1/:/-}; t=${t/\~/-snap}; t=${t/@/-h}; echo "${t/+st/-st}"; }
