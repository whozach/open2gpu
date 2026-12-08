#!/usr/bin/env bash
# d3d11smoke through the DXVK fork: 1 GPU vs AFR, measured with tools/bench
# (frame CSV from the fork, METRICS.md summary; GPU samples only as GPU_SAMPLING allows).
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
# GPU_SAMPLING (docs/nvml-policy.md: no NVML call to GPU1 unless asked; same words as
# tools/bench/run-afr-compare.sh): none (default) = the bench gets --no-nvml (sysfs link/AER only);
# gpu0 = NVML for GPU0 only; 5|2|1 = GPU1 NVML every N s, 2 and 1 only when GPU_SAMPLING_CLEARED next
# to the stop file says so (tools/afrtest/sampling_gate.sh; anything but none is refused while the stop
# file exists). nvidia-smi is never called (it asks every GPU). GPU1_VM_ONLY: only none.
# GPU_STOP / GPU1_IN_VM (gpu1-vm.sh): nothing starts while either exists (exit 6), checked again
# before each run. GPU1_IN_VM appearing during a run: the bench and run-wine.sh
# stop it, it is marked INVALID and the series ends (exit 6); so does a guard STOP (bench exit 3).
# GPU1_VM_ONLY: only gpu0 and cpu-off runs (others need GPU1: exit 2 before anything starts).
# Headless gamescope presents immediately (no vsync), so frame pacing here is
# the renderer's own, not a display's.
# SPDX-License-Identifier: MIT
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
bench="$here/../bench/o2g-bench"
: "${WINE:?}" "${WINEPREFIX:?}" "${DXVK_DLLS:?}" "${LOOPS:?set LOOPS}"
source "$here/gpu1-vm.sh"
o2g_refuse_if_stopped
size="${SIZE:-2560x1440}"; frames="${FRAMES:-1500}"; out="${OUT_DIR:-/tmp/o2g-bench}"
runs=("$@"); [[ ${#runs[@]} -eq 0 ]] && runs=(gpu0 gpu1 afr)
if o2g_one_gpu; then             # one GPU: only runs on GPU0 without O2G, before anything starts
  for r in "${runs[@]}"; do [[ $r == gpu0 || $r == cpu-off ]] || o2g_refuse_two_gpu "bench-afr run '$r'"; done
fi
GPU_SAMPLING=${GPU_SAMPLING:-none}
case $GPU_SAMPLING in
  none)  SAMPLING_ARGS=(--no-nvml) ;;
  gpu0)  SAMPLING_ARGS=() ;;
  5|2|1) SAMPLING_ARGS=(--gpu1-interval-ms "$((GPU_SAMPLING * 1000))" --nvml-min-ms "$((GPU_SAMPLING * 1000))") ;;
  *) echo "GPU_SAMPLING must be none|gpu0|5|2|1 (got '$GPU_SAMPLING'); nothing started" >&2; exit 2 ;;
esac
if o2g_one_gpu && [[ $GPU_SAMPLING != none ]]; then
  echo "REFUSED: GPU_SAMPLING=$GPU_SAMPLING; GPU1_VM_ONLY is set: no NVML query in one-GPU runs. Nothing started." >&2; exit 2
fi
source "$here/../afrtest/sampling_gate.sh"
sampling_gate "$GPU_SAMPLING" "${O2G_STOPF:-}"   # exit 2 before anything starts: rate not cleared, or NVML while stopped
mkdir -p "$out"

one() {  # label gpu-pin mode loops [env...]
  local label=$1 pin=$2 mode=$3 loops=$4 brc=0; shift 4
  o2g_refuse_if_stopped            # exit 6: before the run starts
  rm -rf "${out:?}/$label"
  # No pre-launch nvidia-smi query any more (it asks every GPU, GPU1 included: docs/nvml-policy.md).
  echo "not measured: no nvidia-smi query (it asks every GPU); GPU_SAMPLING=$GPU_SAMPLING" > "$out/$label.pre.csv"
  env "$@" "$bench" run "${SAMPLING_ARGS[@]}" --label "$label" --gpu "$pin" --mode "$mode" --scene "d3d11smoke-loops$loops" \
    --resolution "$size" --frames o2g --skip-seconds 2 --timeout 400 --out "$out/$label" -- \
    env RUN_DIR="{APPDIR}" GS_SIZE="$size" RUN_TIMEOUT=380 \
    "$here/run-wine.sh" --swapchain --size "$size" --frames "$frames" --loops "$loops" ${RAMP:+--ramp "$RAMP"} \
    > "$out/$label.log" 2>&1 || brc=$?
  if o2g_vm_set || [[ -e $out/$label/app/GPU1_IN_VM.stopped ]]; then
    mkdir -p "$out/$label"
    echo "INVALID: GPU1_IN_VM appeared during $label ($O2G_VMF)" | tee "$out/$label/INVALID" >&2
    echo "== $label: run stopped and INVALID; series ended" >&2; exit 6
  fi
  if (( ${brc:-0} == 3 )); then echo "== $label: bench says STOP (guard); series ended" >&2; exit 6; fi
  echo "== $label: pre-launch GPU0 util not measured (GPU_SAMPLING=$GPU_SAMPLING, no nvidia-smi)"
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
if [[ ${#done_runs[@]} -ge 2 ]]; then "$bench" compare "${done_runs[@]}" | tee "$out/compare.txt"; fi   # (one run: exit 0, not 1)
