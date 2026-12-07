#!/usr/bin/env bash
# FAKE gpu-slot.sh for CPU tests of run_single_gpu.sh (take: 0 taken, 1 held, 3 GPU_STOP, 4 a game runs).
# SPDX-License-Identifier: MIT
T=$(cd "$(dirname "$0")/.." && pwd); L=$T/.gpu-lock
echo "slot $*" >> "$T/calls.log"
case $1 in
  take) [ -e "$T/GAME" ] && { echo "BUSY: a game is running"; exit 4; }
        [ -e "$T/GPU_STOP" ] && { echo "REFUSED: GPU_STOP"; exit 3; }
        mkdir "$L" 2>/dev/null || { cat "$L/owner"; exit 1; }; echo "$2" > "$L/owner" ;;
  release) [ "$(cat "$L/owner" 2>/dev/null)" = "$2" ] && rm -rf "$L" || exit 1 ;;
esac
