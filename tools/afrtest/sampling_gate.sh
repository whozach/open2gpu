# Open2GPU: the GPU1 NVML sampling gate of the runner scripts (sourced; docs/nvml-policy.md).
# Used by run_p1b_common.sh (and so every run_*.sh here) and tools/bench/run-afr-compare.sh.
#
# sampling_gate MODE STOP_FILE
#   MODE       the runner's GPU_SAMPLING value (the runner has checked it is one of its words)
#   STOP_FILE  the GPU stop file the runner knows ('' when it knows none); its folder is the
#              testing folder
# Sets SAMPLING_CLEARED (5|2|1) and SAMPLING_CLEARED_FILE. Exits 2, before any NVML call, when
#   - MODE is a number of seconds below the cleared one. The cleared rate is the one word (5, 2 or 1:
#     the shortest GPU1 NVML interval in seconds the after-reboot sequence's step 3 has cleared) in
#     GPU_SAMPLING_CLEARED in the testing folder ($O2G_SAMPLING_CLEARED overrides the path).
#     A missing, empty or unreadable file, or any other content, means 5.
#   - MODE is anything but none while the stop file exists: no NVML call at all while it exists.
# SPDX-License-Identifier: MIT
sampling_gate() {
  local mode=$1 stop=${2:-} dir=
  [ -z "$stop" ] || dir=$(dirname "$stop")
  SAMPLING_CLEARED_FILE=${O2G_SAMPLING_CLEARED:-${dir:+$dir/GPU_SAMPLING_CLEARED}}
  SAMPLING_CLEARED=
  if [ -n "$SAMPLING_CLEARED_FILE" ]; then
    SAMPLING_CLEARED=$(head -c 64 "$SAMPLING_CLEARED_FILE" 2>/dev/null | tr -d ' \t\r\n' | head -c 8 || true)
  fi                                  # (|| true: a missing file must not end a runner under set -e -o pipefail)
  case $SAMPLING_CLEARED in 5|2|1) ;; *) SAMPLING_CLEARED=5 ;; esac
  if [ "$mode" != none ] && [ -n "$stop" ] && [ -e "$stop" ]; then
    echo "GPU_SAMPLING=$mode refused: $stop exists, no NVML call while it does (GPU_SAMPLING=none makes none)" >&2
    exit 2
  fi
  case $mode in
    5|2|1)
      if [ "$mode" -lt "$SAMPLING_CLEARED" ]; then
        echo "GPU_SAMPLING=$mode refused: GPU1 NVML sampling is cleared only down to ${SAMPLING_CLEARED} s" \
             "(${SAMPLING_CLEARED_FILE:-no testing folder known}); use GPU_SAMPLING=$SAMPLING_CLEARED or none" >&2
        exit 2
      fi ;;
  esac
  return 0
}
