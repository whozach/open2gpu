#!/usr/bin/env bash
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
# Output: DIR/<run>/ (o2g-bench run folders), DIR/results.md (table + settings), stdout.
set -euo pipefail
HERE=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
BENCH="$HERE/o2g-bench"

AFRTEST="$ROOT/build/afrtest/afrtest"; SIZE=2560x1440; FRAMES=600; WARMUP=60; TARGET=12; STEPS=""
RUNS="gpu1 gpu0 afr"; AFR_ARGS="--gpus gpu0,gpu1"; OUT=""; FORCE=0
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
        -h|--help) sed -n '2,21p' "$0"; exit 0 ;;
        *) echo "unknown option $1" >&2; exit 2 ;;
    esac
done
[[ -x $AFRTEST ]] || { echo "afrtest not found at $AFRTEST (build it: see tools/afrtest/README.md)" >&2; exit 2; }
OUT=${OUT:-bench-runs/afr-compare-$(date +%Y%m%d-%H%M%S)}
mkdir -p "$OUT"

# 1. never measure on top of someone else's GPU test
busy=$(pgrep -a -f '(^|/)(afrtest|o2g_link_test|linktest|gpuload|d3d11smoke|GravityMark[^ ]*|heaven|valley)( |$)|gamescope .*--backend headless' \
       | grep -v -e run-afr-compare -e pgrep || true)
if [[ -n $busy && $FORCE -eq 0 ]]; then
    echo "another GPU test seems to be running; not starting (use --force to override):" >&2
    echo "$busy" | cut -c1-120 >&2
    exit 3
fi

# 2. AFR mode available in this afrtest build?
has_afr=0
"$AFRTEST" --help 2>&1 | grep -qiE -- '--afr|\bafr\b|two-gpu|both gpus' && has_afr=1

# 3. calibrate once on GPU1
if [[ -z $STEPS ]]; then
    echo "== calibrating scene cost on GPU1 (target ${TARGET} ms/frame at $SIZE)"
    cal=$(mktemp -d)
    "$AFRTEST" --gpu gpu1 --size "$SIZE" --target-ms "$TARGET" --frames 30 --warmup 10 --out "$cal" > "$cal/log" 2>&1 \
        || { cat "$cal/log" >&2; rm -rf "$cal"; exit 4; }
    STEPS=$(sed -n 's/^calibrate: using steps \([0-9]*\).*/\1/p' "$cal/log" | tail -1)
    rm -rf "$cal"
    [[ -n $STEPS ]] || { echo "could not read the calibrated steps from afrtest" >&2; exit 4; }
fi
echo "== scene cost: --steps $STEPS at $SIZE, $FRAMES frames (+$WARMUP warm-up) per run"

common=(--size "$SIZE" --steps "$STEPS" --frames "$FRAMES" --warmup "$WARMUP" --out "{APPDIR}")
done_runs=()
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
    echo "== run $r: afrtest ${args[*]} ${common[*]}"
    "$BENCH" run --label "$r" --out "$OUT/$r" --mode "$mode" --scene "afrtest-steps$STEPS" --resolution "$SIZE" \
        --idle-seconds 1 -- "$AFRTEST" "${args[@]}" "${common[@]}" | sed -n '/^frames /,/^$/p'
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
