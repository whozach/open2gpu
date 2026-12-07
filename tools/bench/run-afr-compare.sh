#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Run the synthetic AFR scene (afrtest) on GPU0 alone, GPU1 alone and on both GPUs (AFR),
# each through `o2g-bench run`, then print and save one results table.
#
# All runs use the SAME scene cost: afrtest is calibrated once (on GPU1, the GPU without the
# desktop) and every run then gets that fixed --steps value. Without this, each run would
# calibrate itself to the same frame time and the comparison would mean nothing.
#
# usage: tools/bench/run-afr-compare.sh [options]
#   --afrtest PATH     afrtest binary (default: <repo>/build/afrtest/afrtest)
#   --size WxH         render size (default 2560x1440)
#   --frames N         measured frames per run (default 600)
#   --warmup N         unmeasured frames per run (default 60)
#   --target-ms X      calibration target per frame on one GPU (default 12)
#   --steps N          skip calibration and use this cost
#   --runs LIST        which runs, in order (default "gpu1 gpu0 afr"; first one is the reference)
#   --afr-args "..."   afrtest options for the two-GPU run (default "--gpus gpu0,gpu1"; add e.g. --split 4:5)
#   --out DIR          results folder (default ./bench-runs/afr-compare-<time>)
#   --force            run even if another GPU test seems to be running
#   --guard PATH       GPU guard, called as `PATH pre|post <run folder>` around EVERY GPU run, the
#                      calibration included (default $O2G_GPU_GUARD); post rc >= 3 stops the series
#   --no-guard         run without a guard (must be explicit)
#   Stop file: while $O2G_GPU_STOP_FILE (default: GPU_STOP in the folder above the guard's folder)
#   exists, nothing starts, and the series ends before its next GPU run. The same for GPU1_IN_VM
#   ($O2G_GPU1_IN_VM_FILE, else next to GPU_STOP: GPU1 is handed to a virtual machine) and GPU1_VM_ONLY next to it.
#   --gap-seconds N    idle time between GPU runs (default 10)
# Env:   GPU_SAMPLING (docs/nvml-policy.md: no NVML call to GPU1 unless asked)
#          none   no NVML at all: `--no-nvml` (sysfs link/AER only; util/VRAM/power not measured) (default)
#          gpu0   NVML for GPU0 only; GPU1 from sysfs (link from the port above, AER)
#          5|2|1  seconds between NVML samples of GPU1: `--gpu1-interval-ms N000 --nvml-min-ms N000`.
#                 2 and 1 only when GPU_SAMPLING_CLEARED next to the stop file ($O2G_SAMPLING_CLEARED
#                 overrides the path) says the after-reboot sequence cleared that rate (missing = 5);
#                 anything but none refused while the stop file exists. Refusals exit 2, before any NVML call.
#        GUARD_NVML (passed to the guard): always 0 with none and gpu0 (the guard's nvidia-smi query asks
#          both GPUs); default 1 with 5|2|1, with GUARD_NVML_GAP raised to GPU_SAMPLING and GPU_SAMPLING s
#          kept between the guard's query and the bench's sampler, both ways.
#        O2G_BENCH (bench runner; default o2g-bench next to this script)
# The guard runs from this script around each bench run (the bench gets --no-guard).
# Exit: 0 done, 2 usage or sampling refused, 3 another GPU test running, 4 calibration failed,
#       5 a run failed, 6 stop file or guard said stop/refused.
# Output: DIR/<run>/ (o2g-bench run folders), DIR/results.md (table + settings), stdout.
set -euo pipefail
HERE=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
BENCH=${O2G_BENCH:-$HERE/o2g-bench}

AFRTEST="$ROOT/build/afrtest/afrtest"; SIZE=2560x1440; FRAMES=600; WARMUP=60; TARGET=12; STEPS=""
RUNS="gpu1 gpu0 afr"; AFR_ARGS="--gpus gpu0,gpu1"; OUT=""; FORCE=0; GUARD=${O2G_GPU_GUARD:-}; GAP=10
while [[ $# -gt 0 ]]; do
    case $1 in
        --afrtest) AFRTEST=$2; shift 2 ;;
        --size) SIZE=$2; shift 2 ;;
        --frames) FRAMES=$2; shift 2 ;;
        --warmup) WARMUP=$2; shift 2 ;;
        --target-ms) TARGET=$2; shift 2 ;;
        --steps) STEPS=$2; shift 2 ;;
        --runs) RUNS=$2; shift 2 ;;
        --afr-args) AFR_ARGS=$2; shift 2 ;;
        --out) OUT=$2; shift 2 ;;
        --force) FORCE=1; shift ;;
        --guard) GUARD=$2; shift 2 ;;
        --no-guard) GUARD=none; shift ;;
        --gap-seconds) GAP=$2; shift 2 ;;
        -h|--help) sed -n '2,40p' "$0"; exit 0 ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
done
[[ -x $AFRTEST ]] || { echo "afrtest not found at $AFRTEST (build it: see tools/afrtest/README.md)" >&2; exit 2; }
OUT=${OUT:-bench-runs/afr-compare-$(date +%Y%m%d-%H%M%S)}
[[ -n $GUARD ]] || { echo "no GPU guard: pass --guard PATH or set O2G_GPU_GUARD (or --no-guard)" >&2; exit 2; }
[[ $GUARD == none || -x $GUARD ]] || { echo "GPU guard not executable: $GUARD" >&2; exit 2; }
# GPU sampling policy (Env above; docs/nvml-policy.md).
GPU_SAMPLING=${GPU_SAMPLING:-none}
case $GPU_SAMPLING in
    none) SAMPLING_ARGS=(--no-nvml) ;;
    gpu0) SAMPLING_ARGS=() ;;
    5|2|1) SAMPLING_ARGS=(--gpu1-interval-ms "$((GPU_SAMPLING * 1000))" --nvml-min-ms "$((GPU_SAMPLING * 1000))") ;;
    *) echo "GPU_SAMPLING must be none|gpu0|5|2|1 (got '$GPU_SAMPLING')" >&2; exit 2 ;;
esac
STOPF=${O2G_GPU_STOP_FILE:-}
[[ -z $STOPF && $GUARD != none ]] && STOPF="$(cd "$(dirname "$GUARD")/.." && pwd)/GPU_STOP"
source "$ROOT/tools/afrtest/sampling_gate.sh"
sampling_gate "$GPU_SAMPLING" "$STOPF"   # exits 2: rate not cleared, or NVML while stopped
case $GPU_SAMPLING in
    none|gpu0)
        [[ ${GUARD_NVML:-0} == 0 ]] || echo "note: GUARD_NVML=$GUARD_NVML ignored: the guard's query would ask GPU1 (GPU_SAMPLING=$GPU_SAMPLING)"
        GUARD_NVML=0 ;;
    *) GUARD_NVML=${GUARD_NVML:-1}
       (( ${GUARD_NVML_GAP:-5} >= GPU_SAMPLING )) || GUARD_NVML_GAP=$GPU_SAMPLING ;;
esac
export GUARD_NVML GUARD_NVML_GAP=${GUARD_NVML_GAP:-5}
NVML_GAP=0
[[ $GUARD_NVML == 0 || $GUARD == none || $GPU_SAMPLING == none || $GPU_SAMPLING == gpu0 ]] || NVML_GAP=$GPU_SAMPLING
echo "== gpu sampling: $GPU_SAMPLING (cleared down to ${SAMPLING_CLEARED} s); guard NVML queries: $([[ $GUARD_NVML == 0 ]] && echo off || echo "on, ${NVML_GAP} s apart from the sampler")"
# GPU1_IN_VM ($O2G_GPU1_IN_VM_FILE, else next to GPU_STOP): GPU1 is handed to a virtual machine; nothing starts
VMF=${O2G_GPU1_IN_VM_FILE:-}
[[ -z $VMF && -n $STOPF ]] && VMF="$(dirname "$STOPF")/GPU1_IN_VM"
stop_set() {
    [[ -n $STOPF && -e $STOPF ]] && { echo "GPU_STOP is set ($STOPF): no GPU run starts" >&2; return 0; }
    local v
    for v in ${VMF:+"$VMF" "$(dirname "$VMF")/GPU1_VM_ONLY"}; do
        [[ -e $v ]] && { echo "$(basename "$v") is set ($v): GPU1 is handed to a virtual machine; no GPU run starts" >&2; return 0; }
    done
    return 1
}
stop_set && exit 6
mkdir -p "$OUT"

# 1. never measure on top of someone else's GPU test. Names come from /proc/<pid>/stat only: reading
#    other processes' cmdline/environ (pgrep -f, ps) can block forever behind a process stuck in the driver.
busy=""
for f in /proc/[0-9]*/stat; do
    IFS= read -r line < "$f" 2>/dev/null || continue
    comm=${line#*(}; comm=${comm%)*}
    case $comm in
        afrtest|o2g_link_test|linktest|gpuload|d3d11smoke*|GravityMark*|heaven*|valley*|gamescope*)
            pid=${f#/proc/}; busy+="${pid%/stat} $comm"$'\n' ;;
    esac
done
if [[ -n $busy && $FORCE -eq 0 ]]; then
    echo "another GPU test seems to be running; not starting (use --force to override):" >&2
    echo "$busy" | cut -c1-120 >&2
    exit 3
fi

# 2. AFR mode available in this afrtest build?
has_afr=0
AFRTEST_HELP=$("$AFRTEST" --help 2>&1 || true)  # read whole: grep -q can end the writer early (SIGPIPE)
grep -qiE -- '--afr|\bafr\b|two-gpu|both gpus' <<<"$AFRTEST_HELP" && has_afr=1

# 3. calibrate once on GPU1
if [[ -z $STEPS ]]; then
    echo "== calibrating scene cost on GPU1 (target ${TARGET} ms/frame at $SIZE)"
    cal="$OUT/calibrate"; mkdir -p "$cal"     # kept: holds the guard files of this GPU run
    stop_set && exit 6
    if [[ $GUARD != none ]]; then "$GUARD" pre "$cal" || { echo "GPU guard refused the calibration run" >&2; exit 6; }; fi
    calrc=0
    "$AFRTEST" --gpu gpu1 --size "$SIZE" --target-ms "$TARGET" --frames 30 --warmup 10 --out "$cal" > "$cal/log" 2>&1 || calrc=$?
    if [[ $GUARD != none ]]; then
        grc=0; "$GUARD" post "$cal" || grc=$?; echo "guard rc=$grc" > "$cal/guard.rc"
        if (( grc >= 3 )); then echo "GPU guard says STOP after calibration (rc=$grc): series ended, report it" >&2; exit 6; fi
    fi
    (( calrc == 0 )) || { cat "$cal/log" >&2; exit 4; }
    STEPS=$(sed -n 's/^calibrate: using steps \([0-9]*\).*/\1/p' "$cal/log" | tail -1)
    [[ -n $STEPS ]] || { echo "could not read the calibrated steps from afrtest" >&2; exit 4; }
    did_gpu_run=1
fi
echo "== scene cost: --steps $STEPS at $SIZE, $FRAMES frames (+$WARMUP warm-up) per run"

common=(--size "$SIZE" --steps "$STEPS" --frames "$FRAMES" --warmup "$WARMUP" --out "{APPDIR}")
done_runs=()
did_gpu_run=${did_gpu_run:-0}
for r in $RUNS; do
    case $r in
        gpu0|gpu1) args=(--gpu "$r") mode=single ;;
        afr)
            if [[ $has_afr -eq 0 ]]; then
                echo "== skipping afr: this afrtest has no two-GPU mode yet (F4)"; continue
            fi
            read -r -a args <<< "$AFR_ARGS"; mode=afr ;;
        *) echo "unknown run '$r' (use gpu0, gpu1, afr)" >&2; exit 2 ;;
    esac
    if (( did_gpu_run )); then echo "== idle ${GAP} s before the next GPU run"; sleep "$GAP"; fi
    stop_set && exit 6
    echo "== run $r: afrtest ${args[*]} ${common[*]}"
    if [[ $GUARD != none ]]; then
        mkdir -p "$OUT/$r"
        "$GUARD" pre "$OUT/$r" > "$OUT/$r/guard.pre.txt" 2>&1 || { cat "$OUT/$r/guard.pre.txt" >&2; echo "GPU guard refused run $r" >&2; exit 6; }
    fi
    (( NVML_GAP == 0 )) || sleep "$NVML_GAP"   # keep the guard's query and the sampler's apart
    set +e
    "$BENCH" run --no-guard "${SAMPLING_ARGS[@]}" --label "$r" --out "$OUT/$r" --mode "$mode" --scene "afrtest-steps$STEPS" --resolution "$SIZE" \
        --idle-seconds 1 -- "$AFRTEST" "${args[@]}" "${common[@]}" > "$OUT/$r.out" 2>&1
    brc=$?
    set -e
    (( NVML_GAP == 0 )) || sleep "$NVML_GAP"
    did_gpu_run=1
    sed -n '/^frames /,/^$/p' "$OUT/$r.out"
    if [[ $GUARD != none ]]; then
        grc=0; "$GUARD" post "$OUT/$r" > "$OUT/$r/guard.post.txt" 2>&1 || grc=$?; echo "guard rc=$grc" | tee "$OUT/$r/guard.rc"
        if (( grc >= 3 )); then cat "$OUT/$r/guard.post.txt" >&2; echo "GPU guard says STOP after run $r (rc=$grc): series ended, report it" >&2; exit 6; fi
    fi
    if [[ ! -f $OUT/$r/summary.json ]]; then tail -5 "$OUT/$r.out" >&2; echo "run $r did not start (guard or setup), see $OUT/$r.out" >&2; exit 5; fi
    if ! python3 -c "import json,sys; s=json.load(open(sys.argv[1])); sys.exit(0 if s.get('avg_fps') and s['run']['exit_code']==0 else 1)" "$OUT/$r/summary.json"; then
        echo "run $r failed; see $OUT/$r/stdout.log" >&2; exit 5
    fi
    done_runs+=("$OUT/$r")
done

{
    echo "# afrtest: 1 GPU vs 2 GPUs"
    echo
    echo "Scene: afrtest --steps $STEPS (calibrated to ${TARGET} ms/frame on GPU1), $SIZE, $FRAMES frames per run after $WARMUP warm-up."
    echo "Driver: $(python3 -c "import json,sys; print(json.load(open(sys.argv[1])).get('driver'))" "${done_runs[0]}/summary.json")."
    echo "Reference for speedup: the first run. GPU0 also drives the desktop; its 'idle before' column shows that load."
    echo
    "$BENCH" table "${done_runs[@]}"
} > "$OUT/results.md"
echo
cat "$OUT/results.md"
echo
echo "wrote $OUT/results.md and one o2g-bench run folder per run"
