#!/bin/sh
# Open2GPU layer: run the loader load test in a sandbox where no GPU can be
# reached. SPDX-License-Identifier: MIT
#
# usage: run_loader_test.sh <loader_load_test binary>
#
# bubblewrap gives the test its own mount namespace:
# - /dev is a minimal device folder (no /dev/nvidia*, no /dev/dri), so even a
#   GPU driver that got loaded by mistake could not open a GPU;
# - the system driver and implicit layer manifest folders are empty;
# - HOME and /tmp are private and empty.
# Nothing outside the sandbox changes. Exit 77 = skipped (no bubblewrap, or
# it cannot make a sandbox here, e.g. user namespaces not allowed).
set -u
command -v bwrap >/dev/null 2>&1 || { echo "bwrap not found: skipped"; exit 77; }
bwrap --ro-bind / / --dev /dev --proc /proc --unshare-all --die-with-parent -- true >/dev/null 2>&1 ||
    { echo "bwrap cannot make a sandbox here: skipped"; exit 77; }
test_bin=$(realpath "$1") || { echo "test binary not found: $1"; exit 1; }
build_dir=$(dirname "$test_bin")

set -- --ro-bind / / --dev /dev --proc /proc --tmpfs /tmp \
    --unshare-all --die-with-parent --setenv HOME /tmp
# A build under /tmp would be hidden by the private /tmp: mount the build
# folder (test, fake driver, layer manifest) back in, read-only.
case "$build_dir" in
    /tmp|/tmp/*)
        echo "build folder $build_dir is under /tmp: mounting it read-only into the sandbox"
        set -- "$@" --ro-bind "$build_dir" "$build_dir" ;;
esac
for d in /usr/share/vulkan/icd.d /usr/share/vulkan/implicit_layer.d /usr/share/vulkan/explicit_layer.d \
         /etc/vulkan /usr/local/share/vulkan; do
    [ -d "$d" ] && set -- "$@" --tmpfs "$d"
done
exec bwrap "$@" -- "$test_bin"
