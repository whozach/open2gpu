#!/usr/bin/env bash
# FAKE idle-flag.sh for CPU tests of run_single_gpu.sh: check exits 2 when T/IDLE_REFUSE exists, check-pair
# when T/IDLE_PAIR_REFUSE exists; else 0.
# SPDX-License-Identifier: MIT
T=$(cd "$(dirname "$0")/.." && pwd)
echo "idle $*" >> "$T/calls.log"
case $1 in
  check) [ -e "$T/IDLE_REFUSE" ] && { echo "IDLE FLAG REFUSED: no flag (fake)"; exit 2; } ;;
  check-pair) [ -e "$T/IDLE_PAIR_REFUSE" ] && { echo "IDLE FLAG REFUSED: no pair flag (fake)"; exit 2; } ;;
  *) echo "fake idle-flag.sh: only check, check-pair"; exit 64 ;;
esac
exit 0
