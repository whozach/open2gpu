#!/bin/sh
# Open2GPU layer: the loader's wording that the single-GPU runbook's layer-loaded
# proof reads (tools/afrtest/single_report.py), checked on the SYSTEM Vulkan
# loader with the fake driver, in the no-GPU sandbox of run_loader_test.sh.
# SPDX-License-Identifier: MIT
#
# usage: run_loader_wording_test.sh <loader_wording_probe> <layer manifest dir> <fake driver json>
# Both arms set VK_LOADER_DEBUG=layer and VK_ADD_IMPLICIT_LAYER_PATH, as the runner does:
#   B (OPEN2GPU_AFR=1): a line with "insert" (any case) and VK_LAYER_OPEN2GPU_afr;
#   A (unset), and OPEN2GPU_AFR=1 with DISABLE_OPEN2GPU_AFR=1: VK_LAYER_OPEN2GPU_afr nowhere.
# A newer loader that words this differently fails here first, not in a real series.
# Exit 0 ok, 1 the wording changed, 77 skipped (no sandbox, no loader).
set -u
here=$(dirname "$0")
probe=$1 manifest=$2 icd=$3
LAYER=VK_LAYER_OPEN2GPU_afr
out=$(mktemp -d) || exit 1
trap 'rm -rf "$out"' EXIT
fail=0
arm() { # name, then extra NAME=VALUE words
    name=$1; shift
    env -i PATH=/usr/bin:/bin VK_LOADER_DEBUG=layer VK_ADD_IMPLICIT_LAYER_PATH="$manifest" VK_DRIVER_FILES="$icd" \
        XDG_DATA_DIRS=/nonexistent XDG_CONFIG_DIRS=/nonexistent "$@" \
        sh "$here/run_loader_test.sh" "$probe" > "$out/$name.log" 2>&1
    rc=$?
    [ "$rc" = 77 ] && { cat "$out/$name.log"; echo "skipped"; exit 77; }
    [ "$rc" = 0 ] || { echo "FAIL $name: the probe ended with $rc"; cat "$out/$name.log"; fail=1; }
}
arm A
arm B OPEN2GPU_AFR=1
arm D OPEN2GPU_AFR=1 DISABLE_OPEN2GPU_AFR=1
if grep -i insert "$out/B.log" | grep -q "$LAYER"; then
    echo "ok   B: $(grep -i insert "$out/B.log" | grep "$LAYER" | head -1 | sed 's/ (.*//')"
else
    echo "FAIL B: no line with 'insert' and $LAYER (the runbook's layer-loaded proof would mark every B run invalid)"
    cat "$out/B.log"; fail=1
fi
for a in A D; do
    if grep -q "$LAYER" "$out/$a.log"; then
        echo "FAIL $a: $LAYER named while the layer is off (every A run would be invalid)"; grep "$LAYER" "$out/$a.log"; fail=1
    elif ! grep -qi "vklayer_open2gpu_afr.json" "$out/$a.log"; then
        echo "FAIL $a: the manifest file is not listed: the loader did not search the layer path (check the test)"; fail=1
    else
        echo "ok   $a: the manifest file is listed, $LAYER is not named"
    fi
done
exit $fail
