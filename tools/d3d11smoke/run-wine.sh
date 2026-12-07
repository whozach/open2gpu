#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Run d3d11smoke.exe under Wine (e.g. Proton's wine) with a given DXVK build,
# hidden from the user's screens: Wine runs inside `gamescope --backend headless`
# (its own invisible Xwayland), and the real session's DISPLAY/WAYLAND_DISPLAY
# are removed first. The default (offscreen) test creates no window; with
# --swapchain its window exists only inside that invisible gamescope.
#
#   WINE=<path to wine binary>      e.g. ".../Proton - Experimental/files/bin/wine"
#   WINEPREFIX=<private prefix>     created with `wineboot -i` beforehand
#   DXVK_DLLS=<folder with d3d11.dll dxgi.dll>  (our build's out/win64/bin)
#   GPU_PCI=pci-<domain>_<bus>_<dev>_<fn>  optional: show only this GPU to Vulkan
#                                   (Mesa device-select layer, see testing harness)
#   GS_SIZE=WxH                     gamescope's (invisible) output size, default 640x360
#   O2G_*                           passed through to the DXVK fork (O2G_AFR,
#                                   O2G_VERIFY_CSV, O2G_FRAMES_CSV, ...); paths are
#                                   unix paths (Wine reaches them through drive Z:)
#   ./run-wine.sh [d3d11smoke args...]
# DXVK's logs go to $RUN_DIR (default: ./bin/run-wine).
# Why gamescope: with no display at all, Wine (Proton 11) stalls during DXVK's
# Vulkan/DXGI start-up, even with Wine's null graphics driver.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
: "${WINE:?set WINE}" "${WINEPREFIX:?set WINEPREFIX}" "${DXVK_DLLS:?set DXVK_DLLS}"
run="${RUN_DIR:-$here/bin/run-wine}"
mkdir -p "$run"
# SMOKE_ARCH=win32: the 32-bit exe (bin/d3d11smoke32.exe) with 32-bit DLLs.
if [[ "${SMOKE_ARCH:-win64}" == win32 ]]; then
  cp "$here/bin/d3d11smoke32.exe" "$run/d3d11smoke.exe"; vkarch=i386-windows
else
  cp "$here/bin/d3d11smoke.exe" "$run/"; vkarch=x86_64-windows
fi
cp "$DXVK_DLLS/d3d11.dll" "$DXVK_DLLS/dxgi.dll" "$run/"
# Wine's d3dcompiler_47 (used to compile the test's HLSL) needs vkd3d-shader.
# Proton keeps those DLLs outside the prefix (its launcher copies them in);
# plain `wine` does not, so put them next to the exe.
vkd3d="$(dirname "$WINE")/../lib/vkd3d/$vkarch"
if [[ -d "$vkd3d" ]]; then cp "$vkd3d"/libvkd3d*.dll "$run/"; fi

export WINEPREFIX
export WINEDEBUG="${WINEDEBUG:--all}"
# n = use the DLLs next to the exe (ours), not Wine's builtin wined3d ones.
export WINEDLLOVERRIDES="d3d11,dxgi=n;mscoree=d;mshtml=d;winemenubuilder.exe=d"
export DXVK_LOG_PATH="$run"   # Wine maps unix paths through drive Z:
export DXVK_LOG_LEVEL="${DXVK_LOG_LEVEL:-info}"
if [[ -n "${GPU_PCI:-}" ]]; then
  export DRI_PRIME="$GPU_PCI" MESA_VK_DEVICE_SELECT_FORCE_DEFAULT_DEVICE=1
fi
# Wine's QueryPerformanceCounter is CLOCK_MONOTONIC_RAW; the fork's frame CSV
# wants CLOCK_MONOTONIC, so hand it the current difference.
if [[ -n "${O2G_FRAMES_CSV:-}" && -z "${O2G_CLOCK_OFFSET_NS:-}" ]]; then
  O2G_CLOCK_OFFSET_NS="$(python3 -c 'import time;print(time.clock_gettime_ns(time.CLOCK_MONOTONIC)-time.clock_gettime_ns(time.CLOCK_MONOTONIC_RAW))')"
  export O2G_CLOCK_OFFSET_NS
fi
gs="${GS_SIZE:-640x360}"
wineserver="${WINESERVER:-$(dirname "$WINE")/wineserver}"
cd "$run"
# Inside gamescope: run the test, then stop this prefix's wineserver so its
# background services (winedevice.exe) exit and gamescope can quit too.
# The outer timeout is a hard stop in case anything hangs.
exec env -u DISPLAY -u WAYLAND_DISPLAY timeout -k 5 "${RUN_TIMEOUT:-90}" nice -n 10 \
  gamescope --backend headless -W "${gs%x*}" -H "${gs#*x}" -- \
  sh -c '"$0" ./d3d11smoke.exe "$@"; rc=$?; echo "d3d11smoke exit=$rc"; "'"$wineserver"'" -k; exit $rc' "$WINE" "$@"
# Note: gamescope 3.17 can segfault while shutting down the headless session;
# trust the "d3d11smoke exit=N" line, not the script's exit code.
