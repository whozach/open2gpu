#!/usr/bin/env bash
# One-command correctness check of the DXVK fork with d3d11smoke (swap chain,
# headless gamescope, both GPUs visible). Writes everything into OUT_DIR and
# prints the smoke result plus check-hashes.py's verdict.
#
#   WINE=<proton>/files/bin/wine WINEPREFIX=<private prefix> \
#   DXVK_DLLS=<fork>/out/win64/bin OUT_DIR=/tmp/o2g-check \
#   ./afr-check.sh <broadcast|afr|off> [frames] [loops] [WxH] [-- extra env, e.g. O2G_SPLIT=2:3]
#
# broadcast: every frame on both GPUs; GPU0 hash = GPU1 hash = expected.
# afr:       each frame only on its owner; the owner's hash = expected
#            (set CHECK_COLUMN=gpu0 to require GPU0's presented image instead).
# SMOKE_ARGS: extra d3d11smoke arguments, e.g. "--history" (with O2G_DETECT=1
# for the step F detection log; the summary line is printed at the end).
# SPDX-License-Identifier: MIT
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
mode="${1:?mode: broadcast|afr|off}"; shift
frames="${1:-300}"; loops="${2:-64}"; size="${3:-1280x720}"
shift $(( $# < 3 ? $# : 3 ))
[[ "${1:-}" == "--" ]] && shift
out="${OUT_DIR:-/tmp/o2g-check}/$mode"
rm -rf "$out"; mkdir -p "$out"

envs=(O2G_VERIFY_CSV="$out/verify.csv" O2G_FRAMES_CSV="$out/frames.csv")
[[ "$mode" != off ]] && envs+=(O2G_AFR="$mode")
envs+=("$@")

env "${envs[@]}" RUN_DIR="$out/run" GS_SIZE="$size" RUN_TIMEOUT="${RUN_TIMEOUT:-180}" \
  "$here/run-wine.sh" --swapchain --size "$size" --frames "$frames" --loops "$loops" \
  --hash-csv "Z:$out/expected.csv" ${SMOKE_ARGS:-} >"$out/smoke.out" 2>&1 || true

grep -E '^result:|d3d11smoke exit=' "$out/smoke.out" || { echo "no result, see $out/smoke.out"; exit 1; }
grep -h 'O2G:' "$out"/run/*.log 2>/dev/null | sed 's/^.*O2G:/  dxvk O2G:/' | head -6 || true
grep -h 'O2G: step F' "$out"/run/*.log 2>/dev/null | sed 's/^.*O2G:/  dxvk O2G:/' | head -8 || true
if [[ "$mode" == off ]]; then
  echo "(mode off: no verify CSV; frame CSV rows: $(($(wc -l <"$out/frames.csv") - 1)))"
else
  python3 "$here/check-hashes.py" "$out/verify.csv" "$out/expected.csv" --column "${CHECK_COLUMN:-auto}"
fi
