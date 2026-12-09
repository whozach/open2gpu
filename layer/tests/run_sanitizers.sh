#!/bin/sh
# Open2GPU layer: build and run the GPU-free tests under ThreadSanitizer and
# AddressSanitizer + UndefinedBehaviorSanitizer. SPDX-License-Identifier: MIT
#
# usage: run_sanitizers.sh <source dir of layer/> <build root> [runs]
# Each sanitizer gets its own build folder under <build root>. The sandboxed
# loader test, the probe test and the copy-in test also run under ASan/UBSan
# (the system loader is not instrumented, so they are left out of the TSan
# run).
set -u
src=$1
root=$2
runs=${3:-3}
fail=0
for san in thread address,undefined; do
    dir="$root/layer-san-$(echo "$san" | tr ',' '-')"
    cmake -S "$src" -B "$dir" -G Ninja -DCMAKE_BUILD_TYPE=Debug \
        -DCMAKE_CXX_FLAGS="-fsanitize=$san -fno-omit-frame-pointer" \
        -DCMAKE_EXE_LINKER_FLAGS="-fsanitize=$san" -DCMAKE_SHARED_LINKER_FLAGS="-fsanitize=$san" >/dev/null || exit 1
    cmake --build "$dir" >/dev/null || { echo "build failed: $san"; exit 1; }
    for t in layer_unit layer_logic_test layer_steps_test layer_steps_realtwin_test layer_steps_win32_handoff_test layer_steps_host_relay_test handoff_test_sync_fd handoff_test_win32 handoff_test_host_relay submit_plan_test probe_logic_test; do
        i=0
        while [ "$i" -lt "$runs" ]; do
            out=$(TSAN_OPTIONS=halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
                  ASAN_OPTIONS=detect_leaks=1 "$dir/$t" 2>&1)
            rc=$?
            if [ $rc -ne 0 ]; then echo "$san $t run $i: FAIL"; printf '%s\n' "$out" | tail -20; fail=1; fi
            i=$((i + 1))
        done
        echo "$san $t x$runs: $(printf '%s\n' "$out" | tail -1)"
    done
    if [ "$san" != thread ]; then
        out=$(ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 \
              sh "$src/tests/run_loader_test.sh" "$dir/loader_load_test" 2>&1)
        rc=$?
        [ $rc -ne 0 ] && { echo "$san loader_load_test: FAIL ($rc)"; printf '%s\n' "$out" | tail -20; fail=1; }
        echo "$san loader_load_test: $(printf '%s\n' "$out" | tail -1)"
        # the bring-up probe on the same loader and fake driver (tools/layerprobe)
        out=$(ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 \
              sh "$src/tests/run_loader_test.sh" "$dir/layer_probe_test" 2>&1)
        rc=$?
        [ $rc -ne 0 ] && { echo "$san layer_probe_test: FAIL ($rc)"; printf '%s\n' "$out" | tail -20; fail=1; }
        echo "$san layer_probe_test: $(printf '%s\n' "$out" | tail -1)"
        # the link test's host -> GPU1 copy-in on the same loader and fake driver (tools/linktest)
        out=$(ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 \
              sh "$src/tests/run_loader_test.sh" "$dir/linktest_copyin_test" 2>&1)
        rc=$?
        [ $rc -ne 0 ] && { echo "$san linktest_copyin_test: FAIL ($rc)"; printf '%s\n' "$out" | tail -20; fail=1; }
        echo "$san linktest_copyin_test: $(printf '%s\n' "$out" | tail -1)"
    fi
done
exit $fail
