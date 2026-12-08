#!/bin/bash
# CPU-only check of the AFR-off layer on lavapipe (no GPU touched).
#   run.sh check            pointer identity A (no layer) / B (layer, gate off) / C (test hooks, control)
#                           / D (gate off, OPEN2GPU_LOG=1: as A) / E (gate off, OPEN2GPU_LOG=2: as A but
#                           vkQueuePresentKHR)
#   run.sh bench [N]        loader cost: no manifest / manifest present / layer loaded gate-off
# Env: LAYER_BUILD_DIR (an existing layer build with manifest/: ctest uses this, no rebuild), else LAYER_SRC
#      (default: this repo's layer folder, built out of tree); WORK (default mktemp -d); LVP_SO (lavapipe);
#      VULKAN_CORE_H (default /usr/include/vulkan/vulkan_core.h: the names compared)
# SPDX-License-Identifier: MIT
# Safety: bwrap with --unshare-all, fresh /dev (no /dev/dri, no /dev/nvidia*, no /dev/vfio),
#         Vulkan ICD/layer dirs hidden, driver pinned to lavapipe. Never touches a GPU node.
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
LAYER_SRC=${LAYER_SRC:-$(cd "$HERE/../.." && pwd)}
WORK=${WORK:-$(mktemp -d /tmp/lvp-passthrough.XXXXXX)}
LVP=${LVP_SO:-/usr/lib/libvulkan_lvp.so}
# exit 77 = SKIP for CTest (SKIP_RETURN_CODE 77) when the machine cannot run this check
[ -r "$LVP" ] || { echo "SKIP: no lavapipe at $LVP" >&2; exit 77; }
command -v bwrap >/dev/null || { echo "SKIP: bwrap missing" >&2; exit 77; }
bwrap --ro-bind / / --unshare-all true 2>/dev/null || { echo "SKIP: bwrap cannot create a sandbox here" >&2; exit 77; }
# LAYER_BUILD_DIR=<an existing layer build dir that holds manifest/> skips the cmake step (used from ctest)
mkdir -p "$WORK"
cat > "$WORK/lvp_icd.json" <<J
{"file_format_version":"1.0.1","ICD":{"library_path":"$LVP","api_version":"1.3.0"}}
J
build() {
  if [ -n "${LAYER_BUILD_DIR:-}" ]; then
    rm -rf "$WORK/build"; mkdir -p "$WORK/build"; cp -r "$LAYER_BUILD_DIR/manifest" "$WORK/build/manifest"
  else
    [ -f "$WORK/ptrcheck" ] && [ -f "$WORK/build/manifest/libVkLayer_open2gpu_afr.so" ] && return
    cmake -S "$LAYER_SRC" -B "$WORK/build" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_TESTING=OFF >/dev/null
    cmake --build "$WORK/build" >/dev/null
  fi
  # CMake writes build/manifest/{json,.so} with a "./" library_path; a bare name would not load
  [ -f "$WORK/build/manifest/VkLayer_open2gpu_afr.json" ] || { echo "manifest not generated" >&2; exit 2; }
  g++ -std=c++17 -O2 -Wall -o "$WORK/ptrcheck" "$HERE/ptrcheck.cpp" -lvulkan -ldl
  grep -oE 'VKAPI_CALL (vk[A-Za-z0-9_]+)\(' "${VULKAN_CORE_H:-/usr/include/vulkan/vulkan_core.h}" | sed 's/VKAPI_CALL //;s/(//' | sort -u > "$WORK/names.txt"
}
sb() {   # sb [--setenv K V ...] -- cmd
  local a=(--ro-bind / / --dev /dev --proc /proc --tmpfs /tmp --unshare-all --die-with-parent --setenv HOME /tmp --ro-bind "$WORK" "$WORK")
  for d in /usr/share/vulkan/icd.d /usr/share/vulkan/implicit_layer.d /usr/share/vulkan/explicit_layer.d /etc/vulkan /usr/local/share/vulkan; do [ -d "$d" ] && a+=(--tmpfs "$d"); done
  a+=(--setenv VK_DRIVER_FILES "$WORK/lvp_icd.json" --setenv O2G_LVP_LIB "$LVP")   # the direct side uses the same driver
  bwrap "${a[@]}" "$@"
}
LP="--setenv VK_ADD_IMPLICIT_LAYER_PATH $WORK/build/manifest"
armenv() { case $1 in N0|A) echo "";; M) echo "$LP";; L|B) echo "$LP --setenv OPEN2GPU_AFR 1";; C) echo "$LP --setenv OPEN2GPU_AFR 1 --setenv OPEN2GPU_AFR_TEST_HOOKS 1";;
  D) echo "$LP --setenv OPEN2GPU_AFR 1 --setenv OPEN2GPU_LOG 1";; E) echo "$LP --setenv OPEN2GPU_AFR 1 --setenv OPEN2GPU_LOG 2";; esac; }
case "${1:-}" in
check)
  build
  # guard: the layer must really be inserted in B and C, and absent in A (else A==B is meaningless)
  for arm in A B C D E; do
    n=$(sb $(armenv $arm) --setenv VK_LOADER_DEBUG layer -- "$WORK/ptrcheck" create 2>&1 | grep -c 'Insert instance layer "VK_LAYER_OPEN2GPU_afr"' || true)
    case $arm in A) [ "$n" = 0 ] || { echo "FAIL guard: layer inserted in A"; exit 1; };; *) [ "$n" -ge 1 ] || { echo "FAIL guard: layer NOT inserted in $arm"; exit 1; };; esac
  done; echo "guard ok: layer absent in A, inserted in B to E"
  # guard: the log arms really log (start and end lines on stderr), the others write no O2G: line
  for arm in A B C D E; do
    sb $(armenv $arm) -- "$WORK/ptrcheck" ptrs "$WORK/names.txt" > "$WORK/$arm.txt" 2> "$WORK/$arm.err" ||
      { echo "FAIL ptrcheck in arm $arm:"; cat "$WORK/$arm.err"; exit 1; }
    s=$(grep -c '^O2G: start ' "$WORK/$arm.err" || true); e=$(grep -c '^O2G: end ' "$WORK/$arm.err" || true)
    a=$(grep -c '^O2G:' "$WORK/$arm.err" || true)
    case $arm in D|E) { [ "$s" -ge 1 ] && [ "$e" -ge 1 ]; } || { echo "FAIL guard: no O2G: start/end line in $arm"; exit 1; };;
                 *) [ "$a" = 0 ] || { echo "FAIL guard: O2G: lines in $arm without OPEN2GPU_LOG"; exit 1; };; esac
  done; echo "guard ok: O2G: start and end lines in D and E, none in A to C"
  echo "counts (eq/ne/none):"; for arm in A B C D E; do echo "  $arm: $(awk '{print $2}' "$WORK/$arm.txt" | sort | uniq -c | tr '\n' ' ')"; done
  rc=0
  if diff -q "$WORK/A.txt" "$WORK/B.txt" >/dev/null; then echo "PASS  A==B: layer loaded with gate off changes no entry point"; else echo "FAIL  A!=B:"; diff "$WORK/A.txt" "$WORK/B.txt"; rc=1; fi
  n=$(diff "$WORK/A.txt" "$WORK/C.txt" | grep -c '^>' || true)
  if [ "$n" -gt 0 ]; then echo "PASS  control: test-hooks arm differs from A at $n entry points (check is sensitive)"; else echo "FAIL  control shows no difference: check is blind"; rc=1; fi
  if diff -q "$WORK/A.txt" "$WORK/D.txt" >/dev/null; then echo "PASS  A==D: OPEN2GPU_LOG=1 changes no entry point"; else echo "FAIL  A!=D:"; diff "$WORK/A.txt" "$WORK/D.txt"; rc=1; fi
  # E: entry points whose line differs from A (name in either file); only vkQueuePresentKHR may
  other=$(diff <(sort "$WORK/A.txt") <(sort "$WORK/E.txt") | sed -n 's/^[<>] //p' | cut -d' ' -f1 | sort -u | grep -vx vkQueuePresentKHR || true)
  pres=$(cmp -s <(grep '^vkQueuePresentKHR ' "$WORK/A.txt") <(grep '^vkQueuePresentKHR ' "$WORK/E.txt") && echo "same as A" || echo "differs from A")
  if [ -z "$other" ]; then echo "PASS  A~E: OPEN2GPU_LOG=2 changes no entry point but vkQueuePresentKHR (which $pres)"
  else echo "FAIL  A~E: OPEN2GPU_LOG=2 changes more than vkQueuePresentKHR: $(echo $other)"; rc=1; fi
  for f in vkQueueSubmit vkQueuePresentKHR vkQueueSubmit2 vkCmdDraw vkBeginCommandBuffer; do
    echo "  A:$(grep "^$f " "$WORK/A.txt" | cut -d' ' -f2) B:$(grep "^$f " "$WORK/B.txt" | cut -d' ' -f2) C:$(grep "^$f " "$WORK/C.txt" | cut -d' ' -f2) D:$(grep "^$f " "$WORK/D.txt" | cut -d' ' -f2) E:$(grep "^$f " "$WORK/E.txt" | cut -d' ' -f2)  $f"
  done
  echo "work dir: $WORK"; exit $rc ;;
bench)
  build; N=${2:-20}
  n=$(sb $(armenv L) --setenv VK_LOADER_DEBUG layer -- "$WORK/ptrcheck" create 2>&1 | grep -c 'Insert instance layer "VK_LAYER_OPEN2GPU_afr"' || true)
  [ "$n" -ge 1 ] || { echo "FAIL guard: layer not inserted in arm L" >&2; exit 1; }; rm -f "$WORK/create.log" "$WORK/calls.log"
  for i in $(seq 1 "$N"); do for arm in N0 M L L M N0; do   # ABBA-style, both orders per round
    sb $(armenv $arm) -- "$WORK/ptrcheck" create 2>/dev/null | sed "s/^/$arm /" >> "$WORK/create.log"
    sb $(armenv $arm) -- "$WORK/ptrcheck" calls 200000 2>/dev/null | sed "s/^/$arm /" >> "$WORK/calls.log"
  done; done
  python3 -I "$HERE/summarize.py" "$WORK/create.log" "$WORK/calls.log"; echo "work dir: $WORK" ;;
*) sed -n '2,8p' "$0"; exit 1 ;;
esac
