#!/usr/bin/env bash
# One-command correctness check of the DXVK fork with d3d11smoke (swap chain,
# headless gamescope, both GPUs visible). Writes everything into OUT_DIR and
# prints the smoke result plus check-hashes.py's verdict.
#
#   WINE=<proton>/files/bin/wine WINEPREFIX=<private prefix> \
#   DXVK_DLLS=<fork>/out/win64/bin OUT_DIR=/tmp/o2g-check \
#   ./afr-check.sh <broadcast|afr|logical|off> [frames] [loops] [WxH] [-- extra env, e.g. O2G_SPLIT=2:3]
#
# broadcast: every frame on both GPUs; GPU0 hash = GPU1 hash = expected.
# afr:       each frame only on its owner; the owner's hash = expected
#            (set CHECK_COLUMN=gpu0 to require GPU0's presented image instead).
# logical:   O2G_AFR=logical, the fork's logical owner mode: owners as in afr, every frame rendered
#            and presented by GPU0 (one GPU, no second device); the owner's hash = expected.
#            With O2G_DETECT=1 it logs the reads AFR would make of the other GPU's data.
# SMOKE_ARGS: extra d3d11smoke arguments, e.g. "--history" (with O2G_DETECT=1
# for the step F detection log; the summary line is printed at the end).
# GPU_STOP / GPU1_IN_VM (gpu1-vm.sh): exit 6, nothing started; GPU1_IN_VM appearing during the
# run: stopped, INVALID, exit 6 (no hash verdict). GPU1_VM_ONLY: only mode off runs (afr and
# broadcast need GPU1: exit 2, nothing started); off and logical run on one GPU.
# SPDX-License-Identifier: MIT
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
source "$here/gpu1-vm.sh"
mode="${1:?mode: broadcast|afr|logical|off}"; shift
case $mode in broadcast|afr|logical|off) ;; *) echo "mode must be broadcast|afr|logical|off (got '$mode')" >&2; exit 2 ;; esac
frames="${1:-300}"; loops="${2:-64}"; size="${3:-1280x720}"
shift $(( $# < 3 ? $# : 3 ))
[[ "${1:-}" == "--" ]] && shift
out="${OUT_DIR:-/tmp/o2g-check}/$mode"
o2g_refuse_if_stopped            # exit 6 before the output folder is touched
if o2g_one_gpu && [[ $mode != off && $mode != logical ]]; then o2g_refuse_two_gpu "afr-check $mode"; fi
rm -rf "$out"; mkdir -p "$out"

envs=(O2G_VERIFY_CSV="$out/verify.csv" O2G_FRAMES_CSV="$out/frames.csv")
[[ "$mode" != off ]] && envs+=(O2G_AFR="$mode")
envs+=("$@")

env "${envs[@]}" RUN_DIR="$out/run" GS_SIZE="$size" RUN_TIMEOUT="${RUN_TIMEOUT:-180}" \
  "$here/run-wine.sh" --swapchain --size "$size" --frames "$frames" --loops "$loops" \
  --hash-csv "Z:$out/expected.csv" ${SMOKE_ARGS:-} >"$out/smoke.out" 2>&1 || true
if o2g_vm_set || [[ -e $out/run/GPU1_IN_VM.stopped ]]; then
  echo "INVALID: GPU1_IN_VM appeared during the run ($O2G_VMF); run stopped, no verdict" | tee "$out/INVALID" >&2
  exit 6
fi

grep -E '^result:|d3d11smoke exit=' "$out/smoke.out" || { echo "no result, see $out/smoke.out"; exit 1; }
grep -h 'O2G:' "$out"/run/*.log 2>/dev/null | sed 's/^.*O2G:/  dxvk O2G:/' | head -6 || true
grep -h 'O2G: step F' "$out"/run/*.log 2>/dev/null | sed 's/^.*O2G:/  dxvk O2G:/' | head -8 || true
if [[ "$mode" == off ]]; then
  echo "(mode off: no verify CSV; frame CSV rows: $(($(wc -l <"$out/frames.csv") - 1)))"
else
  python3 "$here/check-hashes.py" "$out/verify.csv" "$out/expected.csv" --column "${CHECK_COLUMN:-auto}"
fi
