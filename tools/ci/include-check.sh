#!/usr/bin/env bash
# Open2GPU: include hygiene of core/, tools/afrtest/src, layer/ and tools/layerprobe (CPU only).
#
# 1. include_lint.py: every standard name used has its standard header included
#    by the file (or a project header it includes); never through another
#    standard header (that differs between standard libraries and versions).
# 2. Every .cpp compiled alone (-fsyntax-only).
# 3. Every .h compiled alone (-fsyntax-only): each header includes what it needs.
# The layer (layer/src, layer/tests, and the probe in tools/layerprobe) is checked with its own include paths and
# defines, as layer/CMakeLists.txt builds it; the core/link sources the layer
# builds in are checked once more that way (O2G_LINK_NO_CORE).
#
# Usage: tools/ci/include-check.sh [CXX] [BUILD_DIR]
#   CXX       = compiler (default c++)
#   BUILD_DIR = a configured and built afrtest build folder; its generated
#               shader includes (*.inc) let the files that use them be checked
#               (without it those files are skipped and listed)
# Exit: 0 clean, 1 otherwise. Needs the Vulkan headers (as the build does).
# SPDX-License-Identifier: MIT
set -u
CXX=${1:-c++}
BUILD=${2:-}
R=$(cd "$(dirname "$0")/../.." && pwd)
fail=0

out=$(python3 "$R/tools/ci/include_lint.py" "$R"); rc=$?
echo "$out" | grep '^FAIL' ; echo "$out" | tail -1
[ "$rc" -eq 0 ] || fail=1

INC=(-I"$R/core" -I"$R/core/link" -I"$R/core/tests" -I"$R/tools/afrtest/src")
if [ -n "$BUILD" ] && [ -d "$BUILD" ]; then
  while IFS= read -r d; do INC+=(-I"$d"); done < <(find "$BUILD" -name '*.inc' -printf '%h\n' | sort -u)
fi
FLAGS=(-std=c++17 -fsyntax-only -Wall -Wextra -Wno-missing-field-initializers)

DEFS=()
tus=0 hdrs=0 skipped=() bad=0
check_one() {  # label, compiler args...
  local label=$1; shift
  local log
  if ! log=$(nice -n 19 "$CXX" "${FLAGS[@]}" "${INC[@]}" "${DEFS[@]}" "$@" 2>&1); then
    echo "FAIL $label"; echo "$log" | grep -E 'error' | head -5; bad=$((bad + 1)); fail=1
  elif echo "$log" | grep -q 'warning:'; then
    echo "FAIL $label (warnings)"; echo "$log" | grep 'warning:' | head -3; bad=$((bad + 1)); fail=1
  fi
}
needs_generated() {  # a file that includes a generated shader (.inc) we cannot find
  local f=$1 g
  for g in $(grep -oE '#include "[^"]+\.inc"' "$f" | sed -E 's/#include "(.*)"/\1/'); do
    [ -n "$BUILD" ] && [ -n "$(find "$BUILD" -name "$g" -print -quit 2>/dev/null)" ] || return 0
  done
  return 1
}

while IFS= read -r f; do
  rel=${f#"$R"/}
  if needs_generated "$f"; then skipped+=("$rel"); continue; fi
  tus=$((tus + 1))
  check_one "$rel" "$f"
done < <(find "$R/core" "$R/tools/afrtest/src" -name '*.cpp' | sort)

tmp=$(mktemp -d /tmp/o2g-inc-XXXXXX)
while IFS= read -r h; do
  rel=${h#"$R"/}
  hdrs=$((hdrs + 1))
  # The header as the only include of a translation unit, twice (include guard / pragma once).
  printf '#include "%s"\n#include "%s"\n' "$h" "$h" > "$tmp/one.cpp"
  check_one "$rel (alone)" "$tmp/one.cpp"
done < <(find "$R/core" "$R/tools/afrtest/src" -name '*.h' | sort)

# The layer: include paths and defines as in layer/CMakeLists.txt (the paths the
# tests are given at build time only need to be string literals here).
INC=(-I"$R/layer/src" -I"$R/layer/tests" -I"$R/core" -I"$R/tools/layerprobe")
DEFS=(-DO2G_LINK_NO_CORE -DO2G_LAYER_PATH='"x"' -DO2G_FAKE_ICD_JSON='"x"' -DO2G_LAYER_MANIFEST_DIR='"x"'
      -DO2G_PROBE_BIN='"x"' -DO2G_LAYER_LIB='"x"')
while IFS= read -r f; do
  rel=${f#"$R"/}
  tus=$((tus + 1))
  check_one "$rel" "$f"
done < <({ find "$R/layer/src" "$R/layer/tests" "$R/tools/layerprobe" -name '*.cpp'
           printf '%s\n' "$R/core/link/frame_link.cpp" "$R/core/link/host_relay.cpp" "$R/core/link/link_device.cpp"; } | sort)
while IFS= read -r h; do
  rel=${h#"$R"/}
  hdrs=$((hdrs + 1))
  printf '#include "%s"\n#include "%s"\n' "$h" "$h" > "$tmp/one.cpp"
  check_one "$rel (alone)" "$tmp/one.cpp"
done < <(find "$R/layer/src" "$R/layer/tests" "$R/tools/layerprobe" -name '*.h' | sort)
rm -rf "$tmp"

for s in "${skipped[@]}"; do echo "skip $s (generated shader include; give BUILD_DIR)"; done
echo "include check ($("$CXX" --version | head -1)): $tus sources and $hdrs headers compiled alone, $bad failed, ${#skipped[@]} skipped"
[ "$fail" -eq 0 ] && echo "include check: passed" || echo "include check: FAILED"
exit "$fail"
