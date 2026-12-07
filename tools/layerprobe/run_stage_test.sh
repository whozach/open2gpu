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
# probe that ignores it is reported, not signalled again; the run folder's
# record (run.log and stage.json): the probe's and the layer's commits read
# from their files, their sha256, UTC start and end times that order and
# measure (the probe's run time, the gap between two stages), the record
# of a hung probe and of a guard that stops the stage before it starts.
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
[ "$1" = pre ] && [ -n "${STUB_GUARD_PRE_RC-}" ] && exit "$STUB_GUARD_PRE_RC"
exit 0
EOF
# gamescope stand-in: records its environment and arguments, then runs what follows "--"
cat >"$W/bin/gamescope" <<'EOF'
#!/bin/sh
[ "${1-}" = --version ] && { echo "${STUB_GS_VERSION:-gamescope stand-in}"; exit 0; }
env >"$STUB_OUT/gamescope.env"
printf '%s\n' "$@" >"$STUB_OUT/gamescope.args"
while [ $# -gt 0 ] && [ "$1" != -- ]; do shift; done
shift
exec "$@"
EOF
# probe stand-in: records its environment and arguments; STUB_HANG=1 ignores TERM for a while,
# STUB_SLEEP=<s> takes that long. It carries a build's commit marker, as the real probe does.
P_COMMIT=1111111111111111111111111111111111111111
printf '#!/bin/bash\n# o2g-source-commit=%s\n' "$P_COMMIT" >"$W/bin/probe"
cat >>"$W/bin/probe" <<'EOF'
[ -n "${STUB_SLEEP-}" ] && sleep "$STUB_SLEEP"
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
# the layer's manifest folder: the manifest names the library next to it, the library carries its marker
L_COMMIT=2222222222222222222222222222222222222222-dirty
L=$W/layer
mkdir -p "$L"
printf '{"file_format_version":"1.0.0","layer":{"name":"VK_LAYER_OPEN2GPU_afr","library_path":"./libVkLayer_open2gpu_afr.so"}}\n' \
    >"$L/VkLayer_open2gpu_afr.json"
printf '\177ELF\000\000o2g-source-commit=%s\000\001\002' "$L_COMMIT" >"$L/libVkLayer_open2gpu_afr.so"
P_SHA=$(sha256sum "$W/bin/probe" | cut -d' ' -f1)
L_SHA=$(sha256sum "$L/libVkLayer_open2gpu_afr.so" | cut -d' ' -f1)
# jget <stage.json> <a.b.c>: the value (strings as they are, others as JSON)
jget() {
    python3 -c 'import json,sys
v=json.load(open(sys.argv[1]))
for k in sys.argv[2].split("."): v=v[k]
print(v if isinstance(v,str) else json.dumps(v))' "$1" "$2" 2>/dev/null || echo "(no value)"
}
iso_utc() { [[ $1 =~ ^20[0-9][0-9]-[01][0-9]-[0-3][0-9]T[0-2][0-9]:[0-5][0-9]:[0-6][0-9]\.[0-9]{3}Z$ ]]; }

clean_env=(env -u OPEN2GPU_AFR -u OPEN2GPU_AFR_TEST_HOOKS -u VK_ADD_IMPLICIT_LAYER_PATH -u O2G_PROBE_REAL
           -u O2G_PROBE_STOP_FILE -u O2G_LAYER_REAL_OK_FILE -u O2G_LAYER_STOP_FILE -u VK_LOADER_LAYERS_ENABLE
           -u VK_LOADER_LAYERS_DISABLE -u VK_LOADER_LAYERS_ALLOW -u DISABLE_OPEN2GPU_AFR -u VK_INSTANCE_LAYERS
           -u VK_IMPLICIT_LAYER_PATH)
common=(--testing-dir="$T" --probe="$W/bin/probe" --layer-dir="$L" --gamescope="$W/bin/gamescope")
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
check "S1 pass" has "$W/dry-S1.txt" "--afr=pass --layer-dir=$L"
check "S2 hooks no timeline" has "$W/dry-S2.txt" "--afr=hooks --no-timeline --layer-dir="
check "S3 hooks" has "$W/dry-S3.txt" "--afr=hooks --layer-dir="
check "S0 no real-twin switch" lacks "$W/dry-S0.txt" "O2G_LAYER_REAL_OK_FILE="
check "S1 no real-twin switch" lacks "$W/dry-S1.txt" "O2G_LAYER_REAL_OK_FILE="
check "S3 real-twin switch for the probe" has "$W/probe-part" "O2G_LAYER_REAL_OK_FILE=$T/LAYER_REAL_OK O2G_LAYER_STOP_FILE=$T/GPU_STOP"
# the dry run names what would be run: commits and hashes from the files
for s in S0 S1 S2 S3; do
    check "dry $s probe commit and hash" has "$W/dry-$s.txt" "^probe: $W/bin/probe commit $P_COMMIT sha256 $P_SHA$"
    check "dry $s says stage.json" has "$W/dry-$s.txt" "^stage.json: $W/dry-$s/stage.json"
done
check "dry S0 no layer" has "$W/dry-S0.txt" "^layer: none (S0)$"
for s in S1 S2 S3; do
    check "dry $s layer commit and hash" has "$W/dry-$s.txt" \
        "^layer: manifest $L/VkLayer_open2gpu_afr.json library $L/libVkLayer_open2gpu_afr.so commit $L_COMMIT sha256 $L_SHA$"
done
# a build from before the marker, and a manifest that names a bare library (the loader's search picks it)
grep -v 'o2g-source-commit' "$W/bin/probe" >"$W/bin/probe-old"
chmod +x "$W/bin/probe-old"
mkdir -p "$W/layer-bare"
sed 's#"./libVkLayer_open2gpu_afr.so"#"libVkLayer_open2gpu_afr.so"#' "$L/VkLayer_open2gpu_afr.json" >"$W/layer-bare/m.json"
"${clean_env[@]}" "$script" --stage=S1 --testing-dir="$T" --probe="$W/bin/probe-old" --layer-dir="$W/layer-bare" \
    --gamescope="$W/bin/gamescope" --out="$W/dry-old" --dry-run >"$W/dry-old.txt" 2>&1
check "dry old probe: no commit" has "$W/dry-old.txt" "^probe: $W/bin/probe-old commit none sha256 [0-9a-f]\{64\}$"
check "dry bare library: not resolved" has "$W/dry-old.txt" "library (not resolved) commit none sha256 (no file)$"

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
STUB_SLEEP=2 STUB_GS_VERSION='gamescope "stand-in" \ v1' run --stage=S3 "${common[@]}" --out="$W/s3" --timeout=10 --commit=abc123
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
    "--afr=hooks --layer-dir=$L --frames=600 --width=1280 --height=720 --pci=0000:01:00.0 --out=$W/s3 "
check "S3 gamescope args" test "$(head -n 10 "$STUB_OUT/gamescope.args" | tr '\n' ' ')" = "--backend headless -w 1280 -h 720 -r 60 -- env "
check "S3 run.log" has "$W/s3/run.log" "^rc=0$"
check "S3 run.log guard" has "$W/s3/run.log" "^guard=0$"
check "S3 run.log commit" has "$W/s3/run.log" "^commit=abc123$"
check "S3 guard pre then post" test "$(cat "$T/guard.log")" = "pre $W/s3
post $W/s3"
check "S3 run.log gamescope version" test "$(sed -n 's/^gamescope_version=//p' "$W/s3/run.log")" = 'gamescope "stand-in" \ v1'
check "S3 run.log probe commit" has "$W/s3/run.log" "^probe_commit=$P_COMMIT$"
check "S3 run.log probe sha256" has "$W/s3/run.log" "^probe_sha256=$P_SHA$"
check "S3 run.log layer commit" has "$W/s3/run.log" "^layer_commit=$L_COMMIT$"
check "S3 run.log layer sha256" has "$W/s3/run.log" "^layer_sha256=$L_SHA$"
for k in start_utc probe_start_utc probe_end_utc end_utc; do
    check "S3 run.log $k" iso_utc "$(sed -n "s/^$k=//p" "$W/s3/run.log")"
done
# stage.json: the same, parsed
J=$W/s3/stage.json
check "S3 stage.json parses" python3 -c 'import json,sys; json.load(open(sys.argv[1]))' "$J"
check "S3 stage.json format" test "$(jget "$J" format) $(jget "$J" version) $(jget "$J" stage)" = "o2g-run-stage 1 S3"
check "S3 stage.json commit" test "$(jget "$J" commit)" = abc123
check "S3 stage.json probe" test "$(jget "$J" probe.commit) $(jget "$J" probe.sha256) $(jget "$J" probe.path)" = \
    "$P_COMMIT $P_SHA $W/bin/probe"
check "S3 stage.json layer" test "$(jget "$J" layer.commit) $(jget "$J" layer.sha256) $(jget "$J" layer.library)" = \
    "$L_COMMIT $L_SHA $L/libVkLayer_open2gpu_afr.so"
check "S3 stage.json gamescope version (quotes, backslash)" test "$(jget "$J" gamescopeVersion)" = 'gamescope "stand-in" \ v1'
check "S3 stage.json command" test "$(jget "$J" command)" = "$(sed -n 's/^command: //p' "$W/s3/run.log")"
check "S3 stage.json args" test "$(jget "$J" args.frames) $(jget "$J" args.timeoutS) $(jget "$J" args.graceS) $(jget "$J" args.watchPort)" = \
    "600 10 30 null"
check "S3 stage.json result" test "$(jget "$J" result.guardPre) $(jget "$J" result.rc) $(jget "$J" result.probeEnded) $(jget "$J" result.guard)" = \
    "0 0 true 0"
for t in stageStart probeStart probeEnd stageEnd; do
    check "S3 stage.json $t UTC" iso_utc "$(jget "$J" times.${t}Utc)"
    # the UTC time and the Unix milliseconds name the same second
    ms=$(jget "$J" times.${t}UnixMs)
    check "S3 stage.json $t ms" test "$(date -u -d "@$((ms / 1000))" +%Y-%m-%dT%H:%M:%S)" = "$(jget "$J" times.${t}Utc | cut -c1-19)"
done
t0=$(jget "$J" times.stageStartUnixMs) t1=$(jget "$J" times.probeStartUnixMs)
t2=$(jget "$J" times.probeEndUnixMs) t3=$(jget "$J" times.stageEndUnixMs)
check "S3 times in order" test "$t0" -le "$t1" -a "$t1" -le "$t2" -a "$t2" -le "$t3"
check "S3 probe time measured (the stand-in sleeps 2 s)" test $((t2 - t1)) -ge 2000 -a $((t2 - t1)) -lt 9000
check "S3 run.log start_utc is stage.json's" test "$(sed -n 's/^start_utc=//p' "$W/s3/run.log")" = "$(jget "$J" times.stageStartUtc)"
check "S3 run.log end_utc is stage.json's" test "$(sed -n 's/^end_utc=//p' "$W/s3/run.log")" = "$(jget "$J" times.stageEndUtc)"
check "S3 no stage.json.tmp left" test ! -e "$J.tmp"
# a copy of the folder (new file times) holds the same record
cp -r "$W/s3" "$W/s3-copy" && touch -d '2001-01-01 00:00:00' "$W/s3-copy"/*
check "S3 copied folder: same stage.json" cmp -s "$J" "$W/s3-copy/stage.json"
check "S3 no STOP" test ! -e "$W/s3/STOP"
# the next stage: the gap between the two is measured from the two records
sleep 1
rm -f "$T/guard.log"
run --stage=S0 "${common[@]}" --out="$W/s0-next" --timeout=10
check "next stage rc" test $? = 0
J0=$W/s0-next/stage.json
check "next stage: S0 has no layer" test "$(jget "$J0" layer)" = null
check "next stage: run.log layer_commit n/a" has "$W/s0-next/run.log" "^layer_commit=n/a$"
gap=$(( $(jget "$J0" times.stageStartUnixMs) - t3 ))
check "gap between the stages measured (>= 1 s, < 9 s)" test "$gap" -ge 1000 -a "$gap" -lt 9000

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
J=$W/hang/stage.json
check "hang stage.json result" test "$(jget "$J" result.rc) $(jget "$J" result.probeEnded) $(jget "$J" times.probeEndUtc)" = "hung false null"
check "hang stage.json stage end" iso_utc "$(jget "$J" times.stageEndUtc)"
check "hang stage.json grace" test "$(jget "$J" args.graceS)" = 2
for _ in $(seq 1 20); do grep -q "ended by itself" "$STUB_OUT/signals" 2>/dev/null && break; sleep 1; done
check "hang: exactly one TERM, then the probe ended by itself" test "$(cat "$STUB_OUT/signals")" = "TERM
ended by itself"

# the guard stops the stage before the probe: recorded, nothing started
rm -f "$STUB_OUT"/*
STUB_GUARD_PRE_RC=3 run --stage=S1 "${common[@]}" --out="$W/guardstop"
check "guard pre stop rc" test $? = 1
J=$W/guardstop/stage.json
check "guard pre stop: STOP" has "$W/guardstop/STOP" "guard pre rc=3"
check "guard pre stop: stage.json" test "$(jget "$J" result.guardPre) $(jget "$J" result.rc) $(jget "$J" times.probeStartUtc)" = \
    "3 not started null"
check "guard pre stop: stage end" iso_utc "$(jget "$J" times.stageEndUtc)"
check "guard pre stop: no probe" test ! -e "$STUB_OUT/probe.env"

echo "run_stage_test: $checks checks, $failed failed"
[ "$failed" = 0 ]
