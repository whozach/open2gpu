#!/usr/bin/env bash
# The app's CPU tests in Windows Python, under Wine, in a sandbox that cannot reach a GPU or a display.
#
#   WINE=/path/to/bin/wine PYEMBED=/path/to/python-3.13-embed-amd64 tools/ci/app-tests-wine.sh
#
# PYEMBED: the unpacked "Windows embeddable package (64-bit)" from python.org (check its hash first).
# No Qt: the window tests need PySide6's Windows wheels and a Qt window, which this script never starts.
# What runs: test_app, test_titles and the qsTr / pseudo-locale checks of test_i18n (o2gapp's Python code).
# Linux-only tests skip there (starting games: Windows refuses every start until a Windows process backend
# exists, docs/app-windows.md); known Windows gaps are expected failures, so a fix shows as an unexpected pass.
#
# The sandbox (bubblewrap, required): a /dev without GPU nodes (no /dev/nvidia*, no /dev/dri), no X11 or
# Wayland sockets, an empty /sys/bus/pci, /sys/class/drm and /proc/driver, its own PID namespace (no Wine
# process outlives the run), and Wine's display, OpenGL, Vulkan, Direct3D, CUDA, NVAPI and NVML DLLs turned
# off. A temporary Wine prefix and home; the Python ANSI code page is kept (no UTF-8 mode), so a text file
# opened without encoding= fails here as it would on Windows.
# Exit 1 if a test fails or errors, or an expected failure passes (then remove its windows_gap mark).
# SPDX-License-Identifier: MIT
set -u
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
: "${WINE:?set WINE to a wine binary}"
: "${PYEMBED:?set PYEMBED to the unpacked Windows embeddable Python}"
[ -x "$WINE" ] || { echo "app-tests-wine: $WINE is not executable"; exit 2; }
[ -f "$PYEMBED/python.exe" ] || { echo "app-tests-wine: no python.exe in $PYEMBED"; exit 2; }
command -v bwrap >/dev/null || { echo "app-tests-wine: bubblewrap (bwrap) is required: it keeps GPUs out of reach"; exit 2; }
TMP=$(mktemp -d "${TMPDIR:-/tmp}/o2g-wine-tests.XXXXXX")
trap 'rm -rf "$TMP"' EXIT
mkdir -p "$TMP/home" "$TMP/prefix"
winpath() { printf 'Z:%s' "$1" | tr '/' '\\'; }
OFF="winex11.drv=d;winewayland.drv=d;winevulkan=d;vulkan-1=d;opengl32=d;wined3d=d;dxgi=d;d3d9=d;d3d10core=d"
OFF="$OFF;d3d11=d;d3d12=d;nvcuda=d;nvapi=d;nvapi64=d;nvml=d;nvencodeapi64=d;winebus.sys=d;mscoree=d;mshtml=d"
OFF="$OFF;winemenubuilder.exe=d"
timeout 900 bwrap --dev-bind / / --dev /dev --tmpfs /tmp/.X11-unix --tmpfs /run/user \
    --tmpfs /sys/bus/pci --tmpfs /sys/class/drm --tmpfs /proc/driver --die-with-parent --unshare-pid \
    env -i PATH=/usr/bin:/bin HOME="$TMP/home" WINEPREFIX="$TMP/prefix" WINEDEBUG=-all WINEARCH=win64 LANG=C.UTF-8 \
    VK_ICD_FILENAMES=/nonexistent VK_DRIVER_FILES=/nonexistent VK_LOADER_LAYERS_DISABLE='~all~' \
    __EGL_VENDOR_LIBRARY_FILENAMES=/nonexistent __GLX_VENDOR_LIBRARY_NAME=none WINEDLLOVERRIDES="$OFF" \
    PYTHONDONTWRITEBYTECODE=1 O2G_REQUIRE_QT=0 \
    "$WINE" "$PYEMBED/python.exe" "$(winpath "$ROOT/tools/ci/wine_tests.py")" "$(winpath "$ROOT/tools/app")" \
    test.test_app test.test_titles test.test_i18n.TestQsTr test.test_i18n.TestPseudo 2>&1 \
    | grep -v '^wineserver: ' | tee "$TMP/out.txt"
grep -q '^RESULT PASS' "$TMP/out.txt"
