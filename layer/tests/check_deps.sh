#!/bin/sh
# Open2GPU layer: dependency and export check. SPDX-License-Identifier: MIT
# usage: check_deps.sh <layer.so> <test binary>...
# Fails if any file needs the Vulkan loader or a GPU driver library, or if the
# layer exports a symbol other than its entry points.
set -u
layer=$1
fail=0
for f in "$@"; do
    deps=$(ldd "$f" 2>&1) || { echo "ldd failed on $f"; fail=1; continue; }
    if printf '%s\n' "$deps" | grep -E -i 'libvulkan|nvidia|libcuda|libdrm|libGL|libEGL' >/dev/null; then
        echo "FAIL $f depends on a Vulkan/GPU library:"
        printf '%s\n' "$deps" | grep -E -i 'libvulkan|nvidia|libcuda|libdrm|libGL|libEGL'
        fail=1
    else
        echo "ok   $f: $(printf '%s\n' "$deps" | awk '{print $1}' | tr '\n' ' ')"
    fi
done
exports=$(nm -D --defined-only "$layer" | awk '$2 ~ /^[TDBVW]$/ {print $3}' | sort)
expected=$(printf '%s\n' o2gAfrLayerContentInfo o2gAfrLayerCounters o2gAfrLayerDeviceInfo o2gAfrLayerDumpJson o2gAfrLayerFrameInfo o2gAfrLayerInstanceInfo o2gAfrLayerRouteHistory vkNegotiateLoaderLayerInterfaceVersion)
if [ "$exports" != "$expected" ]; then
    echo "FAIL layer exports:"; printf '%s\n' "$exports"; fail=1
else
    echo "ok   layer exports: $(printf '%s ' $exports)"
fi
undef_vk=$(nm -D --undefined-only "$layer" | awk '{print $2}' | grep '^vk' || true)
if [ -n "$undef_vk" ]; then
    echo "FAIL layer imports Vulkan symbols: $undef_vk"; fail=1
else
    echo "ok   layer imports no vk* symbols"
fi
exit $fail
