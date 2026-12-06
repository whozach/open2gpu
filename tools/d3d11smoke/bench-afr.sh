#!/usr/bin/env bash
# d3d11smoke through the DXVK fork: 1 GPU vs AFR, measured with tools/bench
# (frame CSV from the fork, NVML samples of both GPUs, METRICS.md summary).
#
#   WINE=<proton>/files/bin/wine WINEPREFIX=<private prefix> \
#   DXVK_DLLS=<fork>/out/win64/bin OUT_DIR=/tmp/o2g-bench \
#   LOOPS=<shader loops for ~12 ms per frame> [SIZE=2560x1440] [FRAMES=1500] [RAMP=<frames>] \
#   ./bench-afr.sh [runs...]
#
# runs (default: gpu0 gpu1 afr): gpu0 = fork without O2G on GPU0 (the GPU that
# presents in AFR); gpu1 = same, pinned to GPU1; afr = O2G_AFR=afr (GPU1 frames
# sent to GPU0 over the frame link, the default O2G_CROSS=link); afr-staging =
# the same with the older D3D11 staging copy (O2G_CROSS=staging, blocks the app
# thread); afr-nocross = AFR without the copy (GPU0 shows older frames, for the
# cost of the copy); cpu-off / cpu-afr-nocross / cpu-afr / cpu-afr-staging =
# LOOPS=0, to see the CPU cost of the tee per frame. Nothing is verified per frame here (no
# O2G_VERIFY_CSV), so the numbers have no readback cost; use afr-check.sh for
# correctness. Ends with `o2g-bench table` and `o2g-bench compare`.
# RAMP=N passes --ramp N to d3d11smoke: the shader cost rises over the first N
# frames and falls over the last N, so the GPUs see no sharp load edge at the
# start or end of a run. Its `result: ramp ... steady_fps` line leaves the ramp
# frames out; the tools/bench averages include them. Run one run per call when a
# GPU guard runs around each run.
# Headless gamescope presents immediately (no vsync), so frame pacing here is
# the renderer's own, not a display's.
# SPDX-License-Identifier: MIT
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
bench="$here/../bench/o2g-bench"
: "${WINE:?}" "${WINEPREFIX:?}" "${DXVK_DLLS:?}" "${LOOPS:?set LOOPS}"
size="${SIZE:-2560x1440}"; frames="${FRAMES:-1500}"; out="${OUT_DIR:-/tmp/o2g-bench}"
mkdir -p "$out"
runs=("$@"); [[ ${#runs[@]} -eq 0 ]] && runs=(gpu0 gpu1 afr)

one() {  # label gpu-pin mode loops [env...]
  local label=$1 pin=$2 mode=$3 loops=$4; shift 4
  rm -rf "${out:?}/$label"
  # GPU0 = display GPU: record its desktop load (3 samples, 1 s apart), free
  # VRAM and PCIe link of both GPUs before launch; the runner's gpu.csv has the
  # load during the run.
  for _ in 1 2 3; do
    timeout 10 nvidia-smi --query-gpu=index,utilization.gpu,memory.used,memory.free,pcie.link.gen.current,pcie.link.width.current \
      --format=csv,noheader,nounits | sed "s/^/$(date +%s), /"; sleep 1
  done > "$out/$label.pre.csv"
  env "$@" "$bench" run --label "$label" --gpu "$pin" --mode "$mode" --scene "d3d11smoke-loops$loops" \
    --resolution "$size" --frames o2g --skip-seconds 2 --timeout 400 --out "$out/$label" -- \
    env RUN_DIR="{APPDIR}" GS_SIZE="$size" RUN_TIMEOUT=380 \
    "$here/run-wine.sh" --swapchain --size "$size" --frames "$frames" --loops "$loops" ${RAMP:+--ramp "$RAMP"} \
    > "$out/$label.log" 2>&1 || true
  echo "== $label: pre-launch GPU0 util $(awk -F', ' '$2==0{s+=$3;n++} END{printf "%.0f%%", s/n}' "$out/$label.pre.csv")"
  echo "   $(grep -h -E '^result: (wall|ramp)|d3d11smoke exit=' "$out/$label/stdout.log" 2>/dev/null | tr '\n' ' ')"
  grep -h -E 'summary|frame link' "$out/$label"/app/*.log 2>/dev/null | sed 's/^.*O2G:/   O2G:/' || true
}

done_runs=()
for r in "${runs[@]}"; do
  case "$r" in
    gpu0)            one gpu0 all single "$LOOPS" ;;
    gpu1)            one gpu1 1 single "$LOOPS" ;;
    afr)             one afr all afr "$LOOPS" O2G_AFR=afr ;;
    afr-staging)     one afr-staging all afr "$LOOPS" O2G_AFR=afr O2G_CROSS=staging ;;
    afr-nocross)     one afr-nocross all afr "$LOOPS" O2G_AFR=afr O2G_CROSS=0 ;;
    cpu-off)         one cpu-off all single 0 ;;
    cpu-afr-nocross) one cpu-afr-nocross all afr 0 O2G_AFR=afr O2G_CROSS=0 ;;
    cpu-afr)         one cpu-afr all afr 0 O2G_AFR=afr ;;
    cpu-afr-staging) one cpu-afr-staging all afr 0 O2G_AFR=afr O2G_CROSS=staging ;;
    *) echo "unknown run $r"; exit 2 ;;
  esac
  done_runs+=("$out/$r")
done
"$bench" table "${done_runs[@]}" | tee "$out/table.md"
[[ ${#done_runs[@]} -ge 2 ]] && "$bench" compare "${done_runs[@]}" | tee "$out/compare.txt"
