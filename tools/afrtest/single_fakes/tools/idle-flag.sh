#!/usr/bin/env bash
# FAKE idle-flag.sh for CPU tests of run_single_gpu.sh: check exits 2 when T/IDLE_REFUSE exists, else 0.
# SPDX-License-Identifier: MIT
T=$(cd "$(dirname "$0")/.." && pwd)
echo "idle $*" >> "$T/calls.log"
[ "$1" = check ] || { echo "fake idle-flag.sh: only check"; exit 64; }
[ -e "$T/IDLE_REFUSE" ] && { echo "IDLE FLAG REFUSED: no flag (fake)"; exit 2; }
exit 0
