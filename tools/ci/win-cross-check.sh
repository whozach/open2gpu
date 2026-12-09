#!/usr/bin/env bash
# Open2GPU: portability check of the core for Windows (CPU only, nothing installed).
#
# Cross-builds the parts of core/ that need no Vulkan (pacers, split, router,
# frame limits, metrics, frame log, frame ring, submit trace, platform layer)
# the CPU test programs and o2g_simrun with a mingw-w64 clang; syntax-checks the Vulkan
# parts and afrtest when the Vulkan headers are installed; and, when a Wine
# binary is given, runs the tests headless with every graphics DLL disabled
# (console programs: no window, no GPU): the C++ tests, the Python ring reader
# against rings the Windows writer made, and the wait jitter table (Wine on
# this CPU, not Windows). See docs/portability.md.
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
SRC=(afr/pacer.cpp afr/show_pacer.cpp afr/tick_pacer.cpp afr/latest_ready.cpp afr/split.cpp afr/logical_owners.cpp
     metrics/dist.cpp metrics/frame_log.cpp metrics/frame_ring.cpp metrics/submit_trace.cpp
     platform/clock.cpp platform/dynlib.cpp platform/file_map.cpp platform/host_memory.cpp
     profile/title_profile.cpp)
TESTS=(edge_tests soak split_property_tests submit_trace_tests frame_ring_tests platform_tests profile_tests logical_owner_tests tick_study)
TOOLS=(frame_ring_tool wait_jitter)  # built, run below (not pass/fail tests)
# Vulkan parts: syntax check only (no Vulkan loader in the cross build).
VKSRC=(core/vk/check.cpp core/vk/instance.cpp core/vk/device.cpp core/vk/resources.cpp
       core/afr/cpu_transport.cpp core/link/keep_alive.cpp core/link/frame_link.cpp core/link/host_relay.cpp core/link/paired_alloc.cpp
       core/link/link_device.cpp core/link/present.cpp core/link/teardown.cpp tools/afrtest/src/main.cpp)
# The link's GPU monitor and health sources need no Vulkan: built and tested
# against a fake NVML DLL (core/link/tests/fake_nvml.cpp), never a real one.
LINKSRC=(link/gpu_monitor.cpp link/link_health.cpp)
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
for t in "${TESTS[@]}" "${TOOLS[@]}"; do
  if ! log=$(nice -n 19 "$CXX" "${FLAGS[@]}" -static -pthread "$R/core/tests/$t.cpp" "${objs[@]}" -o "$OUT/o2g_$t.exe" 2>&1); then
    echo "FAIL build $t"; echo "$log" | grep -E "error" | head -5; fail=1; continue
  fi
  w=$(echo "$log" | grep -c "warning:"); warn=$((warn + w))
  [ "$w" -gt 0 ] && echo "$log" | grep "warning:" | head -3
  echo "ok   build o2g_$t.exe"
done
# The title profile tool (docs/title-profiles.md).
if log=$(nice -n 19 "$CXX" "${FLAGS[@]}" -static "$R/core/profile/o2g_profile.cpp" "${objs[@]}" -o "$OUT/o2g_profile.exe" 2>&1); then
  w=$(echo "$log" | grep -c "warning:"); warn=$((warn + w))
  [ "$w" -gt 0 ] && echo "$log" | grep "warning:" | head -3
  echo "ok   build o2g_profile.exe"
else
  echo "FAIL build o2g_profile.exe"; echo "$log" | grep -E "error" | head -5; fail=1
fi
# o2g_simrun needs no Vulkan: afrtest's command line (args.cpp) on simulated timings (docs/rehearsal.md).
if log=$(nice -n 19 "$CXX" "${FLAGS[@]}" -I"$R/tools/afrtest/src" -static -pthread "$R/tools/afrtest/src/simrun.cpp" \
         "$R/tools/afrtest/src/args.cpp" "${objs[@]}" -o "$OUT/o2g_simrun.exe" 2>&1); then
  w=$(echo "$log" | grep -c "warning:"); warn=$((warn + w))
  [ "$w" -gt 0 ] && echo "$log" | grep "warning:" | head -3
  echo "ok   build o2g_simrun.exe"
else
  echo "FAIL build o2g_simrun.exe"; echo "$log" | grep -E "error" | head -5; fail=1
fi
lobjs=()
for s in "${LINKSRC[@]}"; do
  o="$OUT/obj/$(basename "$s" .cpp).o"
  if ! log=$(nice -n 19 "$CXX" "${FLAGS[@]}" -c "$R/core/$s" -o "$o" 2>&1); then
    echo "FAIL compile core/$s"; echo "$log" | grep -E "error" | head -5; fail=1; continue
  fi
  w=$(echo "$log" | grep -c "warning:"); warn=$((warn + w))
  [ "$w" -gt 0 ] && echo "$log" | grep "warning:" | head -3
  lobjs+=("$o")
  echo "ok   compile core/$s"
done
if log=$(nice -n 19 "$CXX" "${FLAGS[@]}" -shared -static "$R/core/link/tests/fake_nvml.cpp" -o "$OUT/o2g_fake_nvml.dll" 2>&1) &&
   log2=$(nice -n 19 "$CXX" "${FLAGS[@]}" -static -pthread "$R/core/link/tests/health_unit.cpp" "${lobjs[@]}" "${objs[@]}" \
          -o "$OUT/o2g_link_health_unit.exe" 2>&1); then
  w=$(printf '%s\n%s\n' "$log" "$log2" | grep -c "warning:"); warn=$((warn + w))
  echo "ok   build o2g_fake_nvml.dll, o2g_link_health_unit.exe"
else
  echo "FAIL build the link health test"; printf '%s\n%s\n' "$log" "${log2:-}" | grep -E "error" | head -5; fail=1
fi
VKH=${VULKAN_INCLUDE:-/usr/include}
if [ -f "$VKH/vulkan/vulkan.h" ]; then
  # Only the Vulkan headers, not the rest of the host's include folder.
  mkdir -p "$OUT/vkinc"
  ln -sfn "$VKH/vulkan" "$OUT/vkinc/vulkan"
  [ -d "$VKH/vk_video" ] && ln -sfn "$VKH/vk_video" "$OUT/vkinc/vk_video"
  for s in "${VKSRC[@]}"; do
    if ! log=$(nice -n 19 "$CXX" "${FLAGS[@]}" -I"$R/core/link" -I"$R/tools/afrtest/src" -isystem "$OUT/vkinc" -fsyntax-only "$R/$s" 2>&1); then
      echo "FAIL syntax $s"; echo "$log" | grep -E "error" | head -5; fail=1; continue
    fi
    w=$(echo "$log" | grep -c "warning:"); warn=$((warn + w))
    [ "$w" -gt 0 ] && echo "$log" | grep "warning:" | head -3
    echo "ok   syntax $s (Vulkan headers)"
  done
else
  echo "skip syntax check of the Vulkan parts: no $VKH/vulkan/vulkan.h (set VULKAN_INCLUDE)"
fi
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
    [ "$t" = profile_tests ] && args=("Z:$R/core/profile/cases")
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
  # The link health test against the fake NVML DLL, named by a path (a bare
  # name would be searched in the system folder only).
  out=$(run "$OUT/o2g_link_health_unit.exe" "Z:$OUT/o2g_fake_nvml.dll" 2>&1); rc=$?
  out=$(echo "$out" | tr -d '\r')
  if [ "$rc" = 0 ]; then echo "ok   run o2g_link_health_unit.exe: $(echo "$out" | grep -v '^\s*$' | tail -1)"
  else echo "FAIL run o2g_link_health_unit.exe (rc $rc)"; echo "$out" | grep -E "FAIL|error" | head -8; fail=1; fi
  # o2g_simrun under Wine: its settings, then a short simulated run whose summary says simulated.
  out=$(run "$OUT/o2g_simrun.exe" --gpus gpu0,gpu1 --steps 584 --print-config 2>&1 | tr -d '\r')
  sd="$pfx/simrun-out"
  run "$OUT/o2g_simrun.exe" --gpus gpu0,gpu1 --split 2:3 --steps 584 --frames 200 --warmup 10 --out "Z:$sd" >/dev/null 2>&1; rc=$?
  if [ "$rc" = 0 ] && [[ $out == *"simulated 1"* ]] && grep -q '"simulated": true' "$sd/summary.json" 2>/dev/null && [ -e "$sd/SIMULATED" ]; then
    echo "ok   run o2g_simrun.exe: $out; a 200-frame run marked simulated"
  else echo "FAIL run o2g_simrun.exe (rc $rc): $out"; fail=1; fi
  # The Python ring reader (run here, on the host) against rings the Windows writer makes under Wine.
  if command -v python3 >/dev/null; then
    tool="$OUT/ring-tool-wine.sh"
    printf '#!/usr/bin/env bash\nexec env -u DISPLAY -u WAYLAND_DISPLAY WINEPREFIX=%q WINEDEBUG=-all WINEDLLOVERRIDES=%q VK_DRIVER_FILES=/nonexistent/o2g-none.json VK_ICD_FILENAMES=/nonexistent/o2g-none.json timeout 120 %q %q "$@"\n' \
      "$pfx" "winemenubuilder.exe,winevulkan,vulkan-1,d3d9,d3d10core,d3d11,d3d12,dxgi,opengl32,nvapi,nvapi64=d" \
      "$WINE" "$OUT/o2g_frame_ring_tool.exe" > "$tool"
    chmod +x "$tool"
    if out=$(python3 "$R/tools/framefeed/test_frame_ring.py" "$tool" 2>&1); then
      echo "ok   python ring reader on rings from the Windows writer: $(echo "$out" | tail -1)"
    else echo "FAIL python ring reader on rings from the Windows writer"; echo "$out" | grep -E "FAIL|rror" | head -8; fail=1; fi
  fi
  # The title profile tool's tests (run here, on the host) against the Windows build under Wine.
  if command -v python3 >/dev/null; then
    tool="$OUT/profile-tool-wine.sh"
    printf '#!/usr/bin/env bash\nexec env -u DISPLAY -u WAYLAND_DISPLAY WINEPREFIX=%q WINEDEBUG=-all WINEDLLOVERRIDES=%q VK_DRIVER_FILES=/nonexistent/o2g-none.json VK_ICD_FILENAMES=/nonexistent/o2g-none.json timeout 120 %q %q "$@"\n' \
      "$pfx" "winemenubuilder.exe,winevulkan,vulkan-1,d3d9,d3d10core,d3d11,d3d12,dxgi,opengl32,nvapi,nvapi64=d" \
      "$WINE" "$OUT/o2g_profile.exe" > "$tool"
    chmod +x "$tool"
    if out=$(python3 "$R/core/tests/test_profile_cli.py" "$tool" 2>&1); then
      echo "ok   profile tool tests on the Windows build: $(echo "$out" | tail -1)"
    else echo "FAIL profile tool tests on the Windows build"; echo "$out" | grep -E "FAIL|rror" | head -8; fail=1; fi
  fi
  # Wake-up jitter of the pacer's wait under Wine (CPU only; not a Windows measurement).
  echo "     wait jitter under Wine (this CPU, not Windows):"
  run "$OUT/o2g_wait_jitter.exe" --frames 2000 2>/dev/null | tr -d '\r' | sed 's/^/     /'
  env WINEPREFIX="$pfx" timeout 30 "$(dirname "$WINE")/wineserver" -k >/dev/null 2>&1
  rm -rf "$pfx"
fi
[ "$fail" -eq 0 ] && echo "windows cross check: passed" || echo "windows cross check: FAILED"
exit "$fail"
