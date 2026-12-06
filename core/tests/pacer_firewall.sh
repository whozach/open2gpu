#!/usr/bin/env bash
# Open2GPU: source check that the tick/off pacing code reads nothing from the
# split controller's per-GPU times (they may set the work split only).
# Usage: core/tests/pacer_firewall.sh [REPO_ROOT]   SPDX-License-Identifier: MIT
set -u
R=${1:-$(cd "$(dirname "$0")/../.." && pwd)}
fail=0
check() {  # file, forbidden regex, why  (code only: // comments are ignored)
  local hits
  hits=$(sed 's#//.*##' "$R/$1" | grep -nE "$2")
  if [ -n "$hits" ]; then
    echo "FAIL $1: $3"; echo "$hits" | sed 's/^/     /'; fail=1
  else echo "ok   $1: $3"; fi
}
for f in core/afr/tick_pacer.h core/afr/tick_pacer.cpp core/afr/show_pacer.h core/afr/show_pacer.cpp \
         core/afr/latest_ready.h core/afr/latest_ready.cpp core/afr/frame_limits.h; do
  check "$f" 'afr/split\.h|SplitController|costNs|observe\(|gpuFrameTime|frameTimeNs' "no per-GPU frame time or split input"
done
for f in core/afr/tick_pacer.cpp core/afr/latest_ready.h core/afr/latest_ready.cpp core/afr/frame_limits.h; do
  check "$f" 'gpu|Gpu|GPU' "never sees which GPU rendered a frame"
done
# afrtest: the show time comes only from the pacer (or the latest-ready grid) and the user's frame-rate cap.
show=$(grep -nE '^\s*(int64_t )?show = |show = std::max\(show' "$R/tools/afrtest/src/main.cpp")
echo "$show" | grep -qE 'split|cost' && { echo "FAIL afrtest show time uses split/cost: $show"; fail=1; } \
  || echo "ok   afrtest show time: pacer->schedule or the latest-ready grid, and the --max-fps cap only"
[ "$fail" -eq 0 ] && echo "pacer firewall source check: passed" || echo "pacer firewall source check: FAILED"
exit "$fail"
