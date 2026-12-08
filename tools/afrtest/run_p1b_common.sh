# Open2GPU: shared helpers for the afrtest runner scripts (sourced).
# Env: O2G_GUARD (required: path to the team's GPU guard script),
#      O2G_STOP_FILE (required: the crash watcher's stop file; no run starts while it exists),
#        Second GPU: these runs use it, so while GPU1_IN_VM (the second GPU is in a virtual
#        machine) or GPU1_VM_ONLY (kept for one) exists next to the stop file, sourcing this file
#        refuses with exit 2 before anything starts (no guard, no bench, no NVML call, no run
#        folder); if one appears during a series, the next run does not start (exit 3).
#      O2G_PRERUN,
#      RAMP_S (1.5), IDLE_GAP (10), BENCH_IDLE_S (3: s the bench samples before each run), O2G_BENCH_PROCS (0 = the bench runner lists no GPU processes),
#      O2G_BENCH (bench runner to use; default tools/bench/o2g-bench),
#      O2G_AFRTEST (afrtest binary; default build/afrtest/afrtest),
#      PACER (tick | ema | off; unset = afrtest's default: tick with 2 GPUs, off with 1). Passed to
#        afrtest as O2G_PACER, so a script's own --pacer for one run still wins. Every run's
#        pacer is printed and stored (app/summary.json config.pacer).
#      GPU_SAMPLING (none | 5 | 2 | 1, default none): NVML sampling of the second GPU by the bench runner,
#        none = --no-nvml (sysfs link/AER only; util/VRAM/power not measured), N = --gpu1-interval-ms N000
#        --nvml-min-ms N000. Gated (sampling_gate.sh): 2 and 1 only when GPU_SAMPLING_CLEARED next to
#        the stop file (or $O2G_SAMPLING_CLEARED) says step 3 of the after-reboot sequence cleared that
#        rate (missing = 5), and nothing but none while the stop file exists; else exit 2 before any
#        NVML call. Needs a bench runner with those flags (tools/bench, b5c87d0 or later).
#      GUARD_NVML (passed to the guard): always 0 (no NVML query by the guard) with GPU_SAMPLING=none,
#        else default 1. The guard spaces its own queries (GUARD_NVML_GAP, default 5 s, raised here to
#        GPU_SAMPLING if that is slower). With GUARD_NVML=1 the runner also waits GPU_SAMPLING s between
#        the guard's query and the bench (both ways), so the guard's queries and the sampler's together
#        stay at or below the set rate.
# SPDX-License-Identifier: MIT
ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
B=${O2G_AFRTEST:-$ROOT/build/afrtest/afrtest}
BENCH=${O2G_BENCH:-$ROOT/tools/bench/o2g-bench}
export O2G_BENCH_PROCS=${O2G_BENCH_PROCS:-0}
# Second GPU in (or kept for) a virtual machine: same files and wording as tools/layerprobe/run-stage.sh.
gpu1_vm() {  # prints why the second GPU is not usable, or nothing
  local t
  [ -n "${O2G_STOP_FILE:-}" ] || return 0
  t=$(dirname "$O2G_STOP_FILE")
  if [ -e "$t/GPU1_IN_VM" ]; then echo "$t/GPU1_IN_VM exists (the second GPU is in a virtual machine)"; return; fi
  if [ -e "$t/GPU1_VM_ONLY" ]; then echo "$t/GPU1_VM_ONLY exists (the second GPU is kept for a virtual machine)"; fi
}
GPU1_VM_WHY=$(gpu1_vm)
[ -z "$GPU1_VM_WHY" ] || { echo "refused: these runs use the second GPU: $GPU1_VM_WHY - not starting" >&2; exit 2; }
[ -x "$B" ] || { echo "build first: cmake -S tools/afrtest -B build/afrtest -G Ninja && cmake --build build/afrtest"; exit 1; }

# GPU sampling policy (after the GPU1 hang, NVML calls to GPU1 are limited; docs/nvml-policy.md).
GPU_SAMPLING=${GPU_SAMPLING:-none}
case $GPU_SAMPLING in
  none) SAMPLING_ARGS=(--no-nvml) ;;
  5|2|1) SAMPLING_ARGS=(--gpu1-interval-ms "$((GPU_SAMPLING * 1000))" --nvml-min-ms "$((GPU_SAMPLING * 1000))") ;;
  *) echo "GPU_SAMPLING must be none|5|2|1 (got '$GPU_SAMPLING')" >&2; exit 2 ;;
esac
source "$ROOT/tools/afrtest/sampling_gate.sh"
sampling_gate "$GPU_SAMPLING" "${O2G_STOP_FILE:-}"   # exits 2: rate not cleared, or NVML while stopped
# Guard NVML queries follow the sampling rate (see GUARD_NVML above).
if [ "$GPU_SAMPLING" = none ]; then
  [ "${GUARD_NVML:-0}" = 0 ] || echo "note: GUARD_NVML=$GUARD_NVML ignored: GPU_SAMPLING=none makes no NVML query"
  GUARD_NVML=0
else
  GUARD_NVML=${GUARD_NVML:-1}
fi
export GUARD_NVML
# The guard's own spacing between its queries: never faster than the sampling rate.
if [ "$GPU_SAMPLING" != none ] && [ "${GUARD_NVML_GAP:-5}" -lt "$GPU_SAMPLING" ]; then GUARD_NVML_GAP=$GPU_SAMPLING; fi
export GUARD_NVML_GAP=${GUARD_NVML_GAP:-5}
NVML_GAP=0
[ "$GUARD_NVML" = 0 ] || [ "$GPU_SAMPLING" = none ] || NVML_GAP=$GPU_SAMPLING
echo "gpu sampling: ${GPU_SAMPLING} (cleared down to ${SAMPLING_CLEARED} s); guard NVML queries: $([ "$GUARD_NVML" = 0 ] && echo off || echo "on, ${NVML_GAP} s apart from the sampler")"
BENCH_HELP=$("$BENCH" run --help 2>&1 || true)
case $BENCH_HELP in
  *--no-nvml*--gpu1-interval-ms*|*--gpu1-interval-ms*--no-nvml*) ;;
  *) echo "FAILED: $BENCH has no --no-nvml / --gpu1-interval-ms (GPU_SAMPLING policy); set O2G_BENCH to a bench runner that has them - not starting" >&2; exit 3 ;;
esac
# This file runs the guard around each whole run (bench + any background load), so a bench
# runner with its own guard is told not to run it a second time.
BENCH_GUARD_ARGS=()
case $BENCH_HELP in *--no-guard*) BENCH_GUARD_ARGS=(--no-guard) ;; esac

# Frame pacing for every run (see PACER above).
case ${PACER:-} in
  "") unset O2G_PACER ;;
  tick|ema|off) export O2G_PACER=$PACER ;;
  *) echo "PACER must be tick|ema|off or unset (got '$PACER')" >&2; exit 2 ;;
esac
echo "pacer: ${PACER:-default (tick with 2 GPUs, off with 1)}"

prerun() { [ -z "${O2G_PRERUN:-}" ] || eval "$O2G_PRERUN"; }

# GPU safety (team rules): every GPU run goes through the team's guard script
# (O2G_GUARD = its path), starts at least IDLE_GAP s after the previous run
# ended, and ramps its load up and down over RAMP_S s (afrtest --ramp-s).
GUARD=${O2G_GUARD:-}
RAMP_S=${RAMP_S:-1.5}
# PREREG-1 amendment 2 pins, for every run of a claim series: the load ramp (1.5 s), the tick rate (165 Hz, divisor 1) and, through the gpu1_nvml rule, no NVML polling of
# GPU1 (GPU_SAMPLING=none: any other value makes the bench record a non-zero gpu1_interval_ms and every run invalid). The runners refuse before their first run instead of
# spending the series. Values are compared as the exact text afrtest accepts (RAMP_S 1.5, not 1.50 or 1.5.0; TICK_HZ 165; O2G_PACER_DIV 1 or unset).
# usage: claim_pins_or_refuse TICK_HZ   (exit 2: no guard, no bench, no run folder)
claim_pins_or_refuse() {
  local bad=
  [ "$RAMP_S" = 1.5 ] || bad="$bad RAMP_S=$RAMP_S (pinned 1.5)"
  [ "${1:-165}" = 165 ] || bad="$bad TICK_HZ=${1:-165} (pinned 165)"
  [ -z "${O2G_PACER_DIV:-}" ] || [ "$O2G_PACER_DIV" = 1 ] || bad="$bad O2G_PACER_DIV=$O2G_PACER_DIV (pinned 1)"
  [ "$GPU_SAMPLING" = none ] || bad="$bad GPU_SAMPLING=$GPU_SAMPLING (pinned none: GPU1 is never polled in a claim series)"
  [ -z "$bad" ] || { echo "refused: PREREG-1 amendment 2 pins these for a claim series, any other value makes every run invalid:$bad - not starting" >&2; exit 2; }
}
BENCH_IDLE_S=${BENCH_IDLE_S:-3}  # the bench samples this long before each run starts
IDLE_GAP=${IDLE_GAP:-${GAP:-10}}  # GAP: same setting, older name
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
  GPU1_VM_WHY=$(gpu1_vm)
  [ -z "$GPU1_VM_WHY" ] || { echo "STOP: $GPU1_VM_WHY - no GPU run starts, stopping the series"; exit 3; }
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
  [ "$NVML_GAP" = 0 ] || sleep "$NVML_GAP"  # keep the guard's query and the sampler's apart
  if [ -n "${BG_CMD:-}" ]; then ( eval "$BG_CMD" ) & bg=$!; fi
  "$BENCH" run "${SAMPLING_ARGS[@]}" "${BENCH_GUARD_ARGS[@]}" --label "$label" --out "$OUT/$label" --mode "$mode" --scene raymarch-v1 \
      --resolution 2560x1440 --idle-seconds "$BENCH_IDLE_S" --timeout 120 -- "$B" "$@" --ramp-s "$RAMP_S" --out '{APPDIR}' \
      > "$OUT/$label.log" 2>&1 || brc=$?
  if [ -n "$bg" ]; then wait "$bg" || echo "background load exit $? ($label)"; fi
  [ "$NVML_GAP" = 0 ] || sleep "$NVML_GAP"
  guard_post "$OUT/$label"
  [ "$brc" -eq 0 ] || { echo "FAILED: $label (see $OUT/$label.log)"; return 1; }
  grep -E '^result|1% low|split ' "$OUT/$label/stdout.log" 2>/dev/null | head -3 || true
  grep -oE 'pacer [a-z]+( \([0-9.]+ Hz\))?' "$OUT/$label/stdout.log" 2>/dev/null | head -1 || true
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
