#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Build d3d11smoke (and its Direct3D 10 and 12 variants d3d10smoke and d3d12smoke, Windows exe only).
#   Windows exe : needs a mingw-w64 C++ compiler (x86_64-w64-mingw32-g++ on PATH,
#                 e.g. llvm-mingw unpacked in a user folder). win64 / win32 build all three programs.
#   Linux native: needs a DXVK-native install; set DXVK_NATIVE_PREFIX to it
#                 (the folder that has include/dxvk and lib/).
# Output goes to ./bin (gitignored). Usage: ./build.sh [win64|win32|native|all]
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
out="$here/bin"
mkdir -p "$out"
what="${1:-all}"

if [[ "$what" == win64 || "$what" == all ]]; then
  cxx="${MINGW_CXX:-x86_64-w64-mingw32-g++}"
  if command -v "$cxx" >/dev/null; then
    "$cxx" -std=c++17 -O2 -Wall -static -o "$out/d3d11smoke.exe" "$here/d3d11smoke.cpp" \
      -ld3d11 -ldxgi -luuid
    echo "built $out/d3d11smoke.exe"
    "$cxx" -std=c++17 -O2 -Wall -static -o "$out/d3d10smoke.exe" "$here/d3d10smoke.cpp" \
      -ld3d10 -ldxgi -luuid
    echo "built $out/d3d10smoke.exe"
    "$cxx" -std=c++17 -O2 -Wall -static -o "$out/d3d12smoke.exe" "$here/d3d12smoke.cpp" \
      -ld3d12 -ldxgi -luuid
    echo "built $out/d3d12smoke.exe"
  else
    echo "skip win64: $cxx not found" >&2
  fi
fi

if [[ "$what" == win32 || "$what" == all ]]; then
  cxx32="${MINGW_CXX32:-i686-w64-mingw32-g++}"
  if command -v "$cxx32" >/dev/null; then
    "$cxx32" -std=c++17 -O2 -Wall -static -o "$out/d3d11smoke32.exe" "$here/d3d11smoke.cpp" \
      -ld3d11 -ldxgi -luuid
    echo "built $out/d3d11smoke32.exe"
    "$cxx32" -std=c++17 -O2 -Wall -static -o "$out/d3d10smoke32.exe" "$here/d3d10smoke.cpp" \
      -ld3d10 -ldxgi -luuid
    echo "built $out/d3d10smoke32.exe"
    "$cxx32" -std=c++17 -O2 -Wall -static -o "$out/d3d12smoke32.exe" "$here/d3d12smoke.cpp" \
      -ld3d12 -ldxgi -luuid
    echo "built $out/d3d12smoke32.exe"
  else
    echo "skip win32: $cxx32 not found" >&2
  fi
fi

if [[ "$what" == native || "$what" == all ]]; then
  prefix="${DXVK_NATIVE_PREFIX:-}"
  if [[ -n "$prefix" && -d "$prefix/include/dxvk" ]]; then
    # With SDL3 (pkg-config sdl3) the native build also has --swapchain (SDL3 window).
    sdl=()
    if pkg-config --exists sdl3 2>/dev/null; then
      read -ra sdl < <(pkg-config --cflags --libs sdl3); sdl=(-DSMOKE_SDL3 "${sdl[@]}")
    fi
    "${CXX:-g++}" -std=c++17 -O2 -Wall -o "$out/d3d11smoke" "$here/d3d11smoke.cpp" \
      -I"$prefix/include/dxvk" -L"$prefix/lib" -Wl,-rpath,"$prefix/lib" \
      -ldxvk_d3d11 -ldxvk_dxgi "${sdl[@]}"
    echo "built $out/d3d11smoke"
  else
    echo "skip native: set DXVK_NATIVE_PREFIX to a DXVK-native install" >&2
  fi
fi
