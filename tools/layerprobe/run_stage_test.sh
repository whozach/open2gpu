#!/usr/bin/env bash
# Open2GPU: tests for run-stage.sh with stand-ins for gamescope, the probe
# and the GPU guard (no GPU, no Vulkan, no real gamescope).
# SPDX-License-Identifier: MIT
#
# usage: run_stage_test.sh <run-stage.sh>
# Checks: the dry run prints every variable and the command, runs and writes
# nothing, and never puts a layer variable in gamescope's environment; a run
# with the stand-ins gives gamescope none of them and the probe its switches;
# the refusals (inherited variables, GPU_STOP, no IDLE_PAIR_READY, no OK file
# for S2/S3, an installed implicit manifest); timeout sends one TERM and a
# probe that ignores it is reported, not signalled again.
set -u
script=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
[ -x "$script" ] || { echo "usage: $0 <run-stage.sh>"; exit 2; }
W=$(mktemp -d /tmp/o2g-stage-test-XXXXXX)
trap 'rm -rf "$W"' EXIT
checks=0 failed=0
check() {  # check <name> <command...>
    local name=$1; shift
    checks=$((checks + 1))
    if ! "$@"; then failed=$((failed + 1)); echo "FAIL $name"; fi
}
has() { grep -q -- "$2" "$1"; }
lacks() { ! grep -q -E -- "$2" "$1"; }

# a testing folder with the guard stand-in
T=$W/testing
mkdir -p "$T/tools" "$W/bin" "$W/implicit"
touch "$T/IDLE_PAIR_READY"
cat >"$T/tools/gpu-guard.sh" <<'EOF'
#!/bin/sh
echo "$1 $2" >>"$(dirname "$0")/../guard.log"
exit 0
EOF
# gamescope stand-in: records its environment and arguments, then runs what follows "--"
cat >"$W/bin/gamescope" <<'EOF'
#!/bin/sh
[ "${1-}" = --version ] && { echo "gamescope stand-in"; exit 0; }
env >"$STUB_OUT/gamescope.env"
printf '%s\n' "$@" >"$STUB_OUT/gamescope.args"
while [ $# -gt 0 ] && [ "$1" != -- ]; do shift; done
shift
exec "$@"
EOF
# probe stand-in: records its environment and arguments; STUB_HANG=1 ignores TERM for a while
cat >"$W/bin/probe" <<'EOF'
#!/bin/bash
env >"$STUB_OUT/probe.env"
printf '%s\n' "$@" >"$STUB_OUT/probe.args"
if [ "${STUB_HANG-}" = 1 ]; then
    trap 'echo TERM >>"$STUB_OUT/signals"' TERM
    end=$((SECONDS + 16))   # past the timeout (10 s) and the grace (2 s)
    while [ $SECONDS -lt $end ]; do sleep 1 & wait $!; done
    echo "ended by itself" >>"$STUB_OUT/signals"
fi
exit 0
EOF
chmod +x "$T/tools/gpu-guard.sh" "$W/bin/gamescope" "$W/bin/probe"
export O2G_IMPLICIT_LAYER_DIRS=$W/implicit

clean_env=(env -u OPEN2GPU_AFR -u OPEN2GPU_AFR_TEST_HOOKS -u VK_ADD_IMPLICIT_LAYER_PATH -u O2G_PROBE_REAL
           -u O2G_PROBE_STOP_FILE -u O2G_LAYER_REAL_OK_FILE -u O2G_LAYER_STOP_FILE -u VK_LOADER_LAYERS_ENABLE
           -u VK_LOADER_LAYERS_DISABLE -u VK_LOADER_LAYERS_ALLOW -u DISABLE_OPEN2GPU_AFR -u VK_INSTANCE_LAYERS
           -u VK_IMPLICIT_LAYER_PATH)
common=(--testing-dir="$T" --probe="$W/bin/probe" --layer-dir=/opt/o2g/manifest --gamescope="$W/bin/gamescope")
BAD='OPEN2GPU|VK_ADD_IMPLICIT_LAYER_PATH|VK_IMPLICIT_LAYER_PATH|VK_LOADER_LAYERS|VK_INSTANCE_LAYERS|O2G_PROBE_|O2G_LAYER_'

# ---- dry runs: every stage
for s in S0 S1 S2 S3; do
    out=$W/dry-$s
    "${clean_env[@]}" "$script" --stage=$s "${common[@]}" --out="$out" --dry-run >"$W/dry-$s.txt" 2>&1
    check "dry $s rc" test $? = 0
    f=$W/dry-$s.txt
    check "dry $s writes nothing" test ! -e "$out"
    check "dry $s starts nothing" test ! -e "$T/guard.log"
    check "dry $s gamescope adds nothing" has "$f" "gamescope env added: (none)"
    check "dry $s removes the layer variables" has "$f" "gamescope env removed: -u OPEN2GPU_AFR -u OPEN2GPU_AFR_TEST_HOOKS"
    check "dry $s TERM only" has "$f" "command: timeout --signal=TERM 120 env "
    check "dry $s no kill-after" lacks "$f" ' -k |--kill-after|KILL'
    # the part of the command up to gamescope's "--" sets nothing of the layer's
    sed -n 's/^command: \(.*\) -- env .*/\1/p' "$f" >"$W/gs-part"
    check "dry $s gamescope part found" test -s "$W/gs-part"
    check "dry $s gamescope part has no assignment" lacks "$W/gs-part" "($BAD)[A-Za-z_]*="
    check "dry $s headless gamescope" has "$W/gs-part" "--backend headless -w 1280 -h 720 -r 60"
    sed -n 's/^command: .* -- env \(.*\)/\1/p' "$f" >"$W/probe-part"
    check "dry $s probe real switch" has "$W/probe-part" "O2G_PROBE_REAL=1 O2G_PROBE_STOP_FILE=$T/GPU_STOP"
    check "dry $s probe out" has "$W/probe-part" "--out=$out"
done
check "S0 no layer" has "$W/dry-S0.txt" "--afr=off --frames=600"
grep "^command:" "$W/dry-S0.txt" >"$W/s0-cmd"
check "S0 no layer dir" lacks "$W/s0-cmd" "--layer-dir"
check "S1 pass" has "$W/dry-S1.txt" "--afr=pass --layer-dir=/opt/o2g/manifest"
check "S2 hooks no timeline" has "$W/dry-S2.txt" "--afr=hooks --no-timeline --layer-dir="
check "S3 hooks" has "$W/dry-S3.txt" "--afr=hooks --layer-dir="
check "S0 no real-twin switch" lacks "$W/dry-S0.txt" "O2G_LAYER_REAL_OK_FILE="
check "S1 no real-twin switch" lacks "$W/dry-S1.txt" "O2G_LAYER_REAL_OK_FILE="
check "S3 real-twin switch for the probe" has "$W/probe-part" "O2G_LAYER_REAL_OK_FILE=$T/LAYER_REAL_OK O2G_LAYER_STOP_FILE=$T/GPU_STOP"

# ---- refused: a layer variable in the caller's environment (dry run too)
for v in OPEN2GPU_AFR=1 OPEN2GPU_AFR_TEST_HOOKS=1 VK_ADD_IMPLICIT_LAYER_PATH=/x VK_LOADER_LAYERS_ENABLE=x \
         O2G_PROBE_REAL=1 O2G_LAYER_REAL_OK_FILE=/x DISABLE_OPEN2GPU_AFR=1 OPEN2GPU_OTHER=1; do
    "${clean_env[@]}" "$v" "$script" --stage=S1 "${common[@]}" --out="$W/x" --dry-run >"$W/refused.txt" 2>&1
    rc=$?
    check "refused inherited $v rc" test $rc = 2
    check "refused inherited $v says so" has "$W/refused.txt" "refused: the caller's environment has ${v%%=*}"
done
# bad arguments
for a in --stage=S4 --pci=1:2 --timeout=5 --frames=x --out=relative; do
    "${clean_env[@]}" "$script" --stage=S1 "${common[@]}" --out="$W/x" "$a" --dry-run >/dev/null 2>&1
    check "bad argument $a" test $? = 2
done
"${clean_env[@]}" O2G_STAGE_GRACE_S=0 "$script" --stage=S1 "${common[@]}" --out="$W/x" --dry-run >/dev/null 2>&1
check "grace 0 refused" test $? = 2

# ---- runs with the stand-ins
export STUB_OUT=$W/stub
mkdir -p "$STUB_OUT"
run() { "${clean_env[@]}" PATH="$W/bin:$PATH" O2G_TEST_MARK=kept "$script" "$@" >"$W/run.txt" 2>&1; }

touch "$T/LAYER_REAL_OK"
run --stage=S3 "${common[@]}" --out="$W/s3" --timeout=10 --commit=abc123
check "S3 run rc" test $? = 0
check "S3 gamescope ran" test -s "$STUB_OUT/gamescope.env"
check "S3 gamescope env has no layer variable" lacks "$STUB_OUT/gamescope.env" "^($BAD)"
check "S3 gamescope env keeps the rest" has "$STUB_OUT/gamescope.env" "^O2G_TEST_MARK=kept"
check "S3 probe env real switch" has "$STUB_OUT/probe.env" "^O2G_PROBE_REAL=1$"
check "S3 probe env stop file" has "$STUB_OUT/probe.env" "^O2G_PROBE_STOP_FILE=$T/GPU_STOP$"
check "S3 probe env OK file" has "$STUB_OUT/probe.env" "^O2G_LAYER_REAL_OK_FILE=$T/LAYER_REAL_OK$"
check "S3 probe env layer stop file" has "$STUB_OUT/probe.env" "^O2G_LAYER_STOP_FILE=$T/GPU_STOP$"
check "S3 probe env has no layer gate (the probe sets it itself)" lacks "$STUB_OUT/probe.env" "^OPEN2GPU_|^VK_ADD_IMPLICIT"
check "S3 probe args" test "$(tr '\n' ' ' <"$STUB_OUT/probe.args")" = \
    "--afr=hooks --layer-dir=/opt/o2g/manifest --frames=600 --width=1280 --height=720 --pci=0000:01:00.0 --out=$W/s3 "
check "S3 gamescope args" test "$(head -n 10 "$STUB_OUT/gamescope.args" | tr '\n' ' ')" = "--backend headless -w 1280 -h 720 -r 60 -- env "
check "S3 run.log" has "$W/s3/run.log" "^rc=0$"
check "S3 run.log guard" has "$W/s3/run.log" "^guard=0$"
check "S3 run.log commit" has "$W/s3/run.log" "^commit=abc123$"
check "S3 run.log gamescope version" has "$W/s3/run.log" "^gamescope_version=gamescope stand-in$"
check "S3 guard pre then post" test "$(cat "$T/guard.log")" = "pre $W/s3
post $W/s3"
check "S3 no STOP" test ! -e "$W/s3/STOP"

# refusals before anything starts
rm -f "$T/guard.log" "$STUB_OUT"/*
touch "$T/GPU_STOP"
run --stage=S0 "${common[@]}" --out="$W/stop"
check "GPU_STOP refused" test $? = 2
check "GPU_STOP says so" has "$W/run.txt" "GPU_STOP exists"
rm -f "$T/GPU_STOP"
rm -f "$T/IDLE_PAIR_READY"
run --stage=S0 "${common[@]}" --out="$W/idle"
check "no IDLE_PAIR_READY refused" test $? = 2
touch "$T/IDLE_PAIR_READY"
rm -f "$T/LAYER_REAL_OK"
run --stage=S2 "${common[@]}" --out="$W/s2"
check "S2 without OK file refused" test $? = 2
check "S2 without OK file says so" has "$W/run.txt" "needs the real-twin OK file"
printf '{"layer":{"name":"VK_LAYER_OPEN2GPU_afr"}}\n' >"$W/implicit/o2g.json"
run --stage=S0 "${common[@]}" --out="$W/inst"
check "installed implicit layer refused" test $? = 2
check "installed implicit layer says so" has "$W/run.txt" "installed as an implicit layer"
rm -f "$W/implicit/o2g.json"
check "nothing started by the refusals" test ! -e "$T/guard.log" -a ! -e "$STUB_OUT/gamescope.env"

# a probe that ignores TERM: one TERM from timeout, then STOP with the PIDs, no other signal
export STUB_HANG=1 O2G_STAGE_GRACE_S=2
run --stage=S0 "${common[@]}" --out="$W/hang" --timeout=10
rc=$?
unset STUB_HANG O2G_STAGE_GRACE_S
check "hang rc" test $rc = 1
check "hang STOP" has "$W/hang/STOP" "no further signal sent"
check "hang STOP pids" has "$W/hang/STOP" "^pid [0-9]*: [0-9]* (probe)"
check "hang run.log" has "$W/hang/run.log" "^rc=hung$"
check "hang guard post ran" has "$T/guard.log" "^post $W/hang$"
for _ in $(seq 1 20); do grep -q "ended by itself" "$STUB_OUT/signals" 2>/dev/null && break; sleep 1; done
check "hang: exactly one TERM, then the probe ended by itself" test "$(cat "$STUB_OUT/signals")" = "TERM
ended by itself"

echo "run_stage_test: $checks checks, $failed failed"
[ "$failed" = 0 ]
