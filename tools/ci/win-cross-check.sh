#!/usr/bin/env bash
# Open2GPU: portability check of the core for Windows (CPU only, nothing installed).
#
# Cross-builds the parts of core/ that need no Vulkan (pacers, split, router,
# frame limits, metrics, frame log, submit trace; the frame ring as its Windows
# stub) and the CPU test programs with a mingw-w64 clang, and, when a Wine binary
# is given, runs them headless with every graphics DLL disabled (console
# programs: no window, no GPU). See docs/portability.md.
#
# Usage: tools/ci/win-cross-check.sh TOOLCHAIN_BIN [WINE] [OUT_DIR]
#   TOOLCHAIN_BIN = the llvm-mingw bin folder (has x86_64-w64-mingw32-clang++)
#   WINE          = a wine binary to run the tests with (optional; empty = build only)
#   OUT_DIR       = build folder (default build/win-cross)
# Exit: 0 all built (and, with WINE, all passed), 1 otherwise.
# SPDX-License-Identifier: MIT
set -u
TC=${1:?usage: $0 TOOLCHAIN_BIN [WINE] [OUT_DIR]}
WINE=${2:-}
R=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${3:-$R/build/win-cross}
CXX="$TC/x86_64-w64-mingw32-clang++"
[ -x "$CXX" ] || { echo "no $CXX"; exit 1; }
mkdir -p "$OUT/obj"
FLAGS=(-std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers -I"$R/core" -I"$R/core/tests")
SRC=(afr/pacer.cpp afr/show_pacer.cpp afr/tick_pacer.cpp afr/latest_ready.cpp afr/split.cpp
     metrics/dist.cpp metrics/frame_log.cpp metrics/frame_ring.cpp metrics/submit_trace.cpp)
TESTS=(edge_tests soak split_property_tests submit_trace_tests tick_study)
fail=0 warn=0
objs=()
for s in "${SRC[@]}"; do
  o="$OUT/obj/$(basename "$s" .cpp).o"
  if ! log=$(nice -n 19 "$CXX" "${FLAGS[@]}" -c "$R/core/$s" -o "$o" 2>&1); then
    echo "FAIL compile core/$s"; echo "$log" | grep -E "error" | head -5; fail=1; continue
  fi
  w=$(echo "$log" | grep -c "warning:"); warn=$((warn + w))
  [ "$w" -gt 0 ] && echo "$log" | grep "warning:" | head -3
  objs+=("$o")
  echo "ok   compile core/$s"
done
for t in "${TESTS[@]}"; do
  if ! log=$(nice -n 19 "$CXX" "${FLAGS[@]}" -static -pthread "$R/core/tests/$t.cpp" "${objs[@]}" -o "$OUT/o2g_$t.exe" 2>&1); then
    echo "FAIL build $t"; echo "$log" | grep -E "error" | head -5; fail=1; continue
  fi
  w=$(echo "$log" | grep -c "warning:"); warn=$((warn + w))
  [ "$w" -gt 0 ] && echo "$log" | grep "warning:" | head -3
  echo "ok   build o2g_$t.exe"
done
echo "windows cross build: ${#objs[@]}/${#SRC[@]} core sources, $warn warnings"
if [ -n "$WINE" ] && [ "$fail" -eq 0 ]; then
  pfx=$(mktemp -d /tmp/o2g-wine-XXXXXX)
  # Headless and GPU-free: no display, graphics DLLs disabled, no Vulkan driver.
  run() {
    env -u DISPLAY -u WAYLAND_DISPLAY WINEPREFIX="$pfx" WINEDEBUG=-all \
      WINEDLLOVERRIDES="winemenubuilder.exe,winevulkan,vulkan-1,d3d9,d3d10core,d3d11,d3d12,dxgi,opengl32,nvapi,nvapi64=d" \
      VK_DRIVER_FILES=/nonexistent/o2g-none.json VK_ICD_FILENAMES=/nonexistent/o2g-none.json \
      timeout 600 "$WINE" "$@"
  }
  for t in "${TESTS[@]}"; do
    args=()
    [ "$t" = soak ] && args=(--minutes 10)
    out=$(run "$OUT/o2g_$t.exe" "${args[@]}" 2>&1); rc=$?
    out=$(echo "$out" | tr -d '\r')
    # The soak's memory rule must have read a real value (the Windows working set), not 0.
    if [ "$t" = soak ]; then
      mem=$(echo "$out" | grep -oE 'RSS \+-?[0-9]+ KiB' | head -1)
      echo "     soak memory: ${mem:-not found}; first minute $(echo "$out" | grep -E '^\| 1 \|' | head -1 | awk -F'|' '{print $7}' | tr -d ' ') KiB"
      echo "$out" | grep -E '^\| 1 \|' | head -1 | awk -F'|' '{exit !($7+0 > 0)}' || { echo "FAIL soak memory probe read 0"; rc=1; }
    fi
    if [ "$rc" = 0 ]; then echo "ok   run o2g_$t.exe: $(echo "$out" | grep -v '^\s*$' | tail -1)"
    else echo "FAIL run o2g_$t.exe (rc $rc)"; echo "$out" | grep -E "FAIL|error" | head -8; fail=1; fi
  done
  env WINEPREFIX="$pfx" timeout 30 "$(dirname "$WINE")/wineserver" -k >/dev/null 2>&1
  rm -rf "$pfx"
fi
[ "$fail" -eq 0 ] && echo "windows cross check: passed" || echo "windows cross check: FAILED"
exit "$fail"
