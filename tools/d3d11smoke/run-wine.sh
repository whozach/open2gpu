#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Run d3d11smoke.exe (or its D3D10 variant d3d10smoke.exe) under Wine (e.g. Proton's wine) with a given DXVK build,
# hidden from the user's screens: Wine runs inside `gamescope --backend headless`
# (its own invisible Xwayland), and the real session's DISPLAY/WAYLAND_DISPLAY
# are removed first. The default (offscreen) test creates no window; with
# --swapchain its window exists only inside that invisible gamescope.
#
#   WINE=<path to wine binary>      e.g. ".../Proton - Experimental/files/bin/wine"
#   WINEPREFIX=<private prefix>     created with `wineboot -i` beforehand
#   DXVK_DLLS=<folder with d3d11.dll dxgi.dll>  (our build's out/win64/bin; SMOKE_API=d3d10 also d3d10core.dll)
#   SMOKE_API=d3d11 (default) | d3d10 | d3d12
#                                   d3d10: bin/d3d10smoke(32).exe with d3d10core.dll, d3d11.dll and dxgi.dll
#                                   (DXVK's D3D10 creates its device through its D3D11; Wine's own
#                                   d3d10.dll calls d3d10core), logs to d3d10smoke_d3d11.log
#                                   d3d12: bin/d3d12smoke(32).exe with VKD3D-Proton's d3d12.dll and
#                                   d3d12core.dll (VKD3D_DLLS) and DXVK's dxgi.dll (D3D12 games present
#                                   through DXVK's DXGI, as under Proton); VKD3D_CONFIG gets
#                                   no_descriptor_heap, VKD3D_DEBUG=info, the log goes to $RUN_DIR/vkd3d.log
#                                   (../d3d12run/vkd3d-env.sh), and after the run $RUN_DIR/vkd3d-info.txt
#                                   says which vkd3d-proton ran on which descriptor path
#   VKD3D_DLLS=<folder>             SMOKE_API=d3d12 only: d3d12.dll and d3d12core.dll in it, or in its
#                                   d3d12/ and d3d12core/ subfolders (the fork's build.win64/libs)
#   RUN_DRY=1                       dry run: the gates below are applied as for a real run (same exit
#                                   codes), then the plan is printed (exe, DLLs with sha256, overrides,
#                                   DXVK and O2G_* variables, the command): nothing is created, copied
#                                   or started. Exit 0, or 1 when the exe or a DLL is missing.
#   GPU_PCI=pci-<domain>_<bus>_<dev>_<fn>  optional: show only this GPU to Vulkan
#                                   (Mesa device-select layer, see testing harness)
#   GS_SIZE=WxH                     gamescope's (invisible) output size, default 640x360
#   O2G_*                           passed through to the DXVK fork (O2G_AFR,
#                                   O2G_VERIFY_CSV, O2G_FRAMES_CSV, ...); paths are
#                                   unix paths (Wine reaches them through drive Z:)
#   ./run-wine.sh [d3d11smoke args...]
# DXVK's logs go to $RUN_DIR (default: ./bin/run-wine).
# GPU_STOP / GPU1_IN_VM (gpu1-vm.sh): while either exists nothing starts (exit 6). If GPU1_IN_VM
# appears during the run, the run is stopped (TERM, then timeout's KILL after 5 s, then this prefix's
# wineserver -k) and $RUN_DIR/GPU1_IN_VM.stopped is written: the run is INVALID.
# GPU1_VM_ONLY (gpu1-vm.sh): O2G_AFR set (not 0, not exactly logical) is refused with exit 2, nothing
# started; the fork gets O2G_GPU1_VM_ONLY_FILE and runs in plain one-GPU mode. O2G_AFR=logical (the
# fork's logical owner mode: frame owners and step F bookkeeping on GPU0 only, GPU1 never enumerated)
# is allowed.
# DXVK_CONFIG: default "dxvk.enableDescriptorHeap = False" (heaps off in every run); set it (also to
# "") to override. After the run: $RUN_DIR/dxvk-info.txt (dxvk-info.sh: DXVK version, descriptor
# heap/buffer, binding model, DXVK_CONFIG).
# Why gamescope: with no display at all, Wine (Proton 11) stalls during DXVK's
# Vulkan/DXGI start-up, even with Wine's null graphics driver.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
: "${WINE:?set WINE}" "${WINEPREFIX:?set WINEPREFIX}" "${DXVK_DLLS:?set DXVK_DLLS}"
source "$here/gpu1-vm.sh"
o2g_refuse_if_stopped            # exit 6, nothing started
if o2g_one_gpu && [[ -n ${O2G_AFR:-} && ${O2G_AFR} != 0 && ${O2G_AFR} != logical ]]; then o2g_refuse_two_gpu "O2G_AFR=$O2G_AFR"; fi
run="${RUN_DIR:-$here/bin/run-wine}"
case "${SMOKE_API:-d3d11}" in
  d3d11) SMOKE_PROG=d3d11smoke; dlls=(d3d11.dll dxgi.dll) ;;
  d3d10) SMOKE_PROG=d3d10smoke; dlls=(d3d10core.dll d3d11.dll dxgi.dll) ;;
  d3d12) SMOKE_PROG=d3d12smoke; dlls=(dxgi.dll) ;;
  *) echo "REFUSED: SMOKE_API=$SMOKE_API is not d3d11, d3d10 or d3d12. Nothing started." >&2; exit 2 ;;
esac
srcs=("${dlls[@]/#/$DXVK_DLLS/}")
if [[ $SMOKE_PROG == d3d12smoke ]]; then
  : "${VKD3D_DLLS:?set VKD3D_DLLS (SMOKE_API=d3d12: the folder with the VKD3D-Proton d3d12.dll and d3d12core.dll)}"
  for d in d3d12.dll d3d12core.dll; do
    if [[ -f $VKD3D_DLLS/${d%.dll}/$d && ! -f $VKD3D_DLLS/$d ]]; then srcs+=("$VKD3D_DLLS/${d%.dll}/$d"); else srcs+=("$VKD3D_DLLS/$d"); fi
    dlls+=("$d")
  done
  source "$here/../d3d12run/vkd3d-env.sh"
fi
export SMOKE_PROG
# SMOKE_ARCH=win32: the 32-bit exe (bin/<prog>32.exe) with 32-bit DLLs.
if [[ "${SMOKE_ARCH:-win64}" == win32 ]]; then exe="$here/bin/${SMOKE_PROG}32.exe"; vkarch=i386-windows
else exe="$here/bin/$SMOKE_PROG.exe"; vkarch=x86_64-windows
fi
# Wine's d3dcompiler_47 (used to compile the test's HLSL) needs vkd3d-shader.
# Proton keeps those DLLs outside the prefix (its launcher copies them in);
# plain `wine` does not, so put them next to the exe.
vkd3d="$(dirname "$WINE")/../lib/vkd3d/$vkarch"
# n = use the DLLs next to the exe (ours), not Wine's builtin wined3d ones (d3d10.dll and d3d10_1.dll stay
# Wine's builtins: they forward to d3d10core).
ovr=$(IFS=,; echo "${dlls[*]%.dll}")
gs="${GS_SIZE:-640x360}"
wineserver="${WINESERVER:-$(dirname "$WINE")/wineserver}"
if [[ ${RUN_DRY:-0} == 1 ]]; then
  miss=0
  echo "DRY RUN: nothing created, copied or started (the gates above passed)"
  echo "api=${SMOKE_API:-d3d11} arch=${SMOKE_ARCH:-win64} run_dir=$run (not created)"
  for f in "$exe" "${srcs[@]}"; do
    if [[ -f $f ]]; then echo "copy $f sha256=$(sha256sum "$f" | cut -c1-16)"; else echo "MISSING $f"; miss=1; fi
  done
  [[ -d $vkd3d ]] && echo "copy $vkd3d/libvkd3d*.dll"
  echo "WINEDLLOVERRIDES=$ovr=n;mscoree=d;mshtml=d;winemenubuilder.exe=d"
  echo "DXVK_CONFIG=${DXVK_CONFIG-dxvk.enableDescriptorHeap = False}"
  echo "DXVK_LOG_PATH=$run DXVK_LOG_LEVEL=${DXVK_LOG_LEVEL:-info}"
  if [[ $SMOKE_PROG == d3d12smoke ]]; then
    echo "VKD3D_CONFIG=$(vkd3d_config_with_no_heap "${VKD3D_CONFIG-}") VKD3D_DEBUG=${VKD3D_DEBUG:-info} VKD3D_LOG_FILE=$run/vkd3d.log"
  fi
  [[ -n ${GPU_PCI:-} ]] && echo "DRI_PRIME=$GPU_PCI MESA_VK_DEVICE_SELECT_FORCE_DEFAULT_DEVICE=1"
  env | grep -E '^O2G_' | sort || true
  [[ -n ${O2G_AFR:-} ]] || echo "O2G_AFR not set (no two-GPU mode)"
  echo "would run: timeout -k 5 ${RUN_TIMEOUT:-90} nice -n 10 gamescope --backend headless -W ${gs%x*} -H ${gs#*x} -- $WINE ./$SMOKE_PROG.exe $*"
  echo "then: $wineserver -k; dxvk-info.sh . > $run/dxvk-info.txt"
  [[ $SMOKE_PROG == d3d12smoke ]] && echo "then: vkd3d-info.sh vkd3d.log d3d12core.dll > $run/vkd3d-info.txt"
  exit "$miss"
fi
mkdir -p "$run"
rm -f "$run/GPU1_IN_VM.stopped"
cp "$exe" "$run/$SMOKE_PROG.exe"
for i in "${!srcs[@]}"; do cp "${srcs[i]}" "$run/${dlls[i]}"; done
if [[ -d "$vkd3d" ]]; then cp "$vkd3d"/libvkd3d*.dll "$run/"; fi

export WINEPREFIX
export WINEDEBUG="${WINEDEBUG:--all}"
export WINEDLLOVERRIDES="$ovr=n;mscoree=d;mshtml=d;winemenubuilder.exe=d"
export DXVK_LOG_PATH="$run"   # Wine maps unix paths through drive Z:
export DXVK_LOG_LEVEL="${DXVK_LOG_LEVEL:-info}"
# Descriptor heaps off unless the caller sets DXVK_CONFIG (also to ""): stock DXVK and the fork then
# use the same descriptor model on every GPU (team rule 2026-12-07; recorded in dxvk-info.txt).
export DXVK_CONFIG="${DXVK_CONFIG-dxvk.enableDescriptorHeap = False}"
# D3D12: VKD3D-Proton's descriptor heap path off too, info log in the run folder (vkd3d-env.sh).
if [[ $SMOKE_PROG == d3d12smoke ]]; then vkd3d_run_env "$run"; fi
if [[ -n "${GPU_PCI:-}" ]]; then
  export DRI_PRIME="$GPU_PCI" MESA_VK_DEVICE_SELECT_FORCE_DEFAULT_DEVICE=1
fi
# Wine's QueryPerformanceCounter is CLOCK_MONOTONIC_RAW; the fork's frame CSV
# wants CLOCK_MONOTONIC, so hand it the current difference.
if [[ -n "${O2G_FRAMES_CSV:-}" && -z "${O2G_CLOCK_OFFSET_NS:-}" ]]; then
  O2G_CLOCK_OFFSET_NS="$(python3 -c 'import time;print(time.clock_gettime_ns(time.CLOCK_MONOTONIC)-time.clock_gettime_ns(time.CLOCK_MONOTONIC_RAW))')"
  export O2G_CLOCK_OFFSET_NS
fi
cd "$run"
o2g_refuse_if_stopped            # again, right before the run
# GPU1_IN_VM watcher, in its own session (timeout's signals to its group do not reach it) and off
# the caller's output: stops the run below if the file appears, then ends this prefix's wineserver.
# It exits with the run ("alive" = /proc/<pid>/stat exists and is not a zombie).
if [[ -n $O2G_VMF ]]; then
  setsid bash -c '
    main=$1 vmf=$2 run=$3 ws=$4
    alive() { local s; s=$(< "/proc/$main/stat") 2>/dev/null || return 1; s=${s##*) }; [[ ${s%% *} != Z ]]; }
    while alive; do
      if [[ -e $vmf ]]; then
        echo "STOPPED: GPU1_IN_VM appeared ($vmf): run stopped, INVALID" > "$run/GPU1_IN_VM.stopped"
        kill -TERM "$main" 2>/dev/null
        for _ in $(seq 40); do alive || break; sleep 0.25; done
        kill -KILL "$main" 2>/dev/null
        "$ws" -k 2>/dev/null
        exit 0
      fi
      sleep 0.25
    done' o2g-vm-watch "$$" "$O2G_VMF" "$run" "$wineserver" </dev/null >/dev/null 2>&1 &
fi
# Inside gamescope: run the test, then stop this prefix's wineserver so its
# background services (winedevice.exe) exit and gamescope can quit too.
# The outer timeout is a hard stop in case anything hangs.
exec env -u DISPLAY -u WAYLAND_DISPLAY timeout -k 5 "${RUN_TIMEOUT:-90}" nice -n 10 \
  gamescope --backend headless -W "${gs%x*}" -H "${gs#*x}" -- \
  sh -c '"$0" "./$SMOKE_PROG.exe" "$@"; rc=$?; echo "$SMOKE_PROG exit=$rc"; "'"$wineserver"'" -k
    bash "'"$here"'/dxvk-info.sh" . > dxvk-info.txt 2>&1
    if [ "$SMOKE_PROG" = d3d12smoke ]; then bash "'"$here"'/../d3d12run/vkd3d-info.sh" vkd3d.log d3d12core.dll > vkd3d-info.txt 2>&1; fi
    exit $rc' "$WINE" "$@"
# Note: gamescope 3.17 can segfault while shutting down the headless session;
# trust the "d3d11smoke exit=N" (d3d10smoke / d3d12smoke exit=N) line, not the script's exit code.
