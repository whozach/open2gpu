#!/usr/bin/env bash
# FAKE single-gpu-refuse.sh for CPU tests of run_single_gpu.sh (same contract as the team's tool: exit 2 = refused).
# Refuses: a game (T/GAME), a perf run while T/GPU1_IN_VM exists, OPEN2GPU_AFR_TEST_HOOKS=1, gpu1 or a split in the words.
# SPDX-License-Identifier: MIT
T=$(cd "$(dirname "$0")/.." && pwd)
echo "refuse AFR=${OPEN2GPU_AFR:-} KIND=${RUN_KIND:-} $*" >> "$T/calls.log"
[ -e "$T/GAME" ] && { echo "REFUSED: a game is running"; exit 2; }
[ "${RUN_KIND:-perf}" = perf ] && [ -e "$T/GPU1_IN_VM" ] && { echo "REFUSED: performance run while GPU1_IN_VM exists"; exit 2; }
[ "${OPEN2GPU_AFR_TEST_HOOKS:-0}" = 1 ] && { echo "REFUSED: test hooks"; exit 2; }
case " $* " in *gpu1*|*--split*|*--gpus*) echo "REFUSED: names a second GPU"; exit 2 ;; esac
exit 0
