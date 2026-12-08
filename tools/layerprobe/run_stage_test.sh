#!/usr/bin/env bash
# Open2GPU: tests for run-stage.sh with stand-ins for gamescope, the probe
# and the GPU guard (no GPU, no Vulkan, no real gamescope).
# SPDX-License-Identifier: MIT
#
# usage: run_stage_test.sh <run-stage.sh>
# Checks: the dry run prints every variable and the command, runs and writes
# nothing, and never puts a layer variable in gamescope's environment; a run
# with the stand-ins gives gamescope none of them and the probe its switches;
# the refusals (inherited variables, GPU_STOP, no IDLE_GPU0_READY or a no from
# the idle-flag tool, the old IDLE_PAIR_READY not counted, no OK file
# for S2/S3, an installed implicit manifest); timeout sends one TERM and a
# probe that ignores it is reported, not signalled again; the run folder's
# record (run.log and stage.json): the probe's and the layer's commits read
# from their files, their sha256, UTC start and end times that order and
# measure (the probe's run time, the gap between two stages), the record
# of a hung probe and of a guard that stops the stage before it starts;
# --surface=headless (the default: no gamescope) and xcb; the guard's text
# in guard.txt and a STOP file when its post check says stop (never the
# testing folder's GPU_STOP); the side watch running until the guard's post
# check returns; a timeout's record (rc 124 and the probe's own exit); one
# GPU (GPU1_IN_VM, GPU1_VM_ONLY, fewer than two GPUs on the nvidia driver):
# S2, S3, --watch-port and --pci=<the second GPU> refused (exit 2, nothing
# started, no run folder), S0 and S1 still run; removing GPU1_IN_VM or
# GPU1_VM_ONLY brings S2/S3 back; S2/S3 need the two-GPU idle flag of this
# boot (missing, the single-GPU copy, no or another boot_id, too old: refused); the single-GPU refusal
# script asked first, with RUN_KIND=correctness, and its refusal kept; the pair
# refusal script asked instead for S2/S3 (PAIR_STAGE=full) and for S0/S1 on
# the second GPU (touch), its no kept, single-gpu-refuse.sh without it.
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
touch "$T/IDLE_GPU0_READY"
# the two-GPU idle flag S2/S3 need: pair_flag [kind] [boot_id, - = none] [age s] [max_age_s] (defaults: a valid one)
echo test-boot-1 >"$W/boot_id"
export O2G_BOOT_ID_FILE=$W/boot_id O2G_NOW_EPOCH=2000000000
pair_flag() {
    { echo "kind=${1:-pair-idle}"; [ "${2-}" = - ] || echo "boot_id=${2:-test-boot-1}"; echo "created_epoch=$((O2G_NOW_EPOCH - ${3:-60}))"
      echo "max_age_s=${4:-3600}"; } >"$T/IDLE_PAIR_READY"
}
pair_flag
cat >"$T/tools/gpu-guard.sh" <<'EOF'
#!/bin/sh
# watch <dir> <pid>: STUB_GAME_AFTER=<s> plays a game starting that long after the run did
if [ "$1" = watch ]; then
    echo "watch $2 $3" >>"$(dirname "$0")/../guard-watch.log"
    if [ -n "${STUB_GAME_AFTER-}" ]; then
        sleep "$STUB_GAME_AFTER"
        echo "STOP (not a GPU fault): a game started during the run (stand-in)"
        echo "game appeared during the run: stand-in" >"$2/guard.invalid"
        [ -n "${STUB_GAME_NOKILL-}" ] || kill -TERM "$3" 2>/dev/null
        exit 3
    fi
    while kill -0 "$3" 2>/dev/null; do sleep 0.2; done
    echo "watch: no game (stand-in)"
    exit 0
fi
echo "$1 $2" >>"$(dirname "$0")/../guard.log"
[ "$1" = pre ] && [ -n "${STUB_GUARD_PRE_RC-}" ] && { echo "pre: not healthy (stand-in)"; exit "$STUB_GUARD_PRE_RC"; }
[ "$1" = pre ] && { echo "pre: healthy (stand-in)"; exit 0; }
[ -n "${STUB_GUARD_POST_SLEEP-}" ] && sleep "$STUB_GUARD_POST_SLEEP"
[ -n "${STUB_GUARD_INVALID-}" ] && { echo "INVALID: $STUB_GUARD_INVALID (stand-in)"; echo "$STUB_GUARD_INVALID" >"$2/guard.invalid"; }
case ${STUB_GUARD_POST_RC-0} in
    2) echo "note: correctable AER counter changed during this run (logged only)"; exit 2 ;;
    3) echo "STOP: Xid in kernel log"; echo "STOP (10 s after end): stand-in health"; echo "post: done"; exit 3 ;;
esac
echo "post: clean (stand-in)"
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
# probe stand-in: records its environment and arguments and writes layer_probe.json (exit 0
# "ok") in its --out folder, as the real probe does; STUB_HANG=1 ignores TERM for a while,
# STUB_SLEEP=<s> takes that long; STUB_TERM=1 waits for TERM, then writes exit 8 "stopped
# by signal" and exits 8 (the real probe's way); STUB_TERM=die waits, writes nothing, and
# dies of the TERM. It carries a build's commit marker, as the real probe does.
P_COMMIT=1111111111111111111111111111111111111111
printf '#!/bin/bash\n# o2g-source-commit=%s\n' "$P_COMMIT" >"$W/bin/probe"
cat >>"$W/bin/probe" <<'EOF'
[ -n "${STUB_SLEEP-}" ] && sleep "$STUB_SLEEP"
env >"$STUB_OUT/probe.env"
printf '%s\n' "$@" >"$STUB_OUT/probe.args"
o=.
for a in "$@"; do case $a in --out=*) o=${a#--out=} ;; esac; done
pjson() { printf '{"format":"o2g-layer-probe","version":1,"exitCode":%s,"exitName":"%s","layer":{"exitCode":77}}\n' "$1" "$2" >"$o/layer_probe.json"; }
if [ "${STUB_TERM-}" = 1 ]; then
    trap 'pjson 8 "stopped by signal"; exit 8' TERM
    end=$((SECONDS + 30))
    while [ $SECONDS -lt $end ]; do sleep 1 & wait $!; done
    exit 0
fi
if [ "${STUB_TERM-}" = die ]; then
    end=$((SECONDS + 30))
    while [ $SECONDS -lt $end ]; do sleep 1; done
    exit 0
fi
[ "${STUB_HANG-}" = 1 ] || pjson 0 ok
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
# the nvidia driver's folder: two GPUs bound (names only; the script lists it, never opens a GPU file)
export DRVDIR=$W/drv
mkdir -p "$DRVDIR/0000:01:00.0" "$DRVDIR/0000:07:00.0" "$DRVDIR/module"
touch "$DRVDIR/bind" "$DRVDIR/new_id"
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
xcb=(--surface=xcb)
BAD='OPEN2GPU|VK_ADD_IMPLICIT_LAYER_PATH|VK_IMPLICIT_LAYER_PATH|VK_LOADER_LAYERS|VK_INSTANCE_LAYERS|O2G_PROBE_|O2G_LAYER_'

# ---- dry runs: every stage
for s in S0 S1 S2 S3; do
    out=$W/dry-$s
    "${clean_env[@]}" "$script" --stage=$s "${common[@]}" "${xcb[@]}" --out="$out" --dry-run >"$W/dry-$s.txt" 2>&1
    check "dry $s rc" test $? = 0
    check "dry $s says xcb" has "$W/dry-$s.txt" "^surface: xcb, the probe inside a headless gamescope"
    check "dry $s probe surface xcb" has "$W/dry-$s.txt" " --surface=xcb --out="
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
# headless (the default): no gamescope in the command, the probe's environment cleaned the same way
for s in S0 S3; do
    "${clean_env[@]}" "$script" --stage=$s "${common[@]}" --out="$W/dry-h$s" --dry-run >"$W/dry-h$s.txt" 2>&1
    check "dry headless $s rc" test $? = 0
    f=$W/dry-h$s.txt
    check "dry headless $s says so" has "$f" "^surface: headless, the probe on its own, no gamescope"
    check "dry headless $s no gamescope" lacks "$f" "^command: .*gamescope"
    check "dry headless $s command" has "$f" "^command: timeout --signal=TERM 120 env -u OPEN2GPU_AFR -u OPEN2GPU_AFR_TEST_HOOKS .* O2G_PROBE_REAL=1 O2G_PROBE_STOP_FILE=$T/GPU_STOP \(O2G_LAYER_[A-Z_]*=[^ ]* \)*$W/bin/probe "
    check "dry headless $s probe surface" has "$f" " --surface=headless --out=$W/dry-h$s$"
    check "dry headless $s removes layer variables" has "$f" "^probe env removed: -u OPEN2GPU_AFR -u OPEN2GPU_AFR_TEST_HOOKS"
    check "dry headless $s writes nothing" test ! -e "$W/dry-h$s"
    check "dry headless $s says guard.txt" has "$f" "printed text also -> $W/dry-h$s/guard.txt"
done
check "dry headless S3 OK file switch" has "$W/dry-hS3.txt" "O2G_LAYER_REAL_OK_FILE=$T/LAYER_REAL_OK O2G_LAYER_STOP_FILE=$T/GPU_STOP $W/bin/probe --afr=hooks"
"${clean_env[@]}" "$script" --stage=S0 "${common[@]}" --surface=wayland --out="$W/x" --dry-run >/dev/null 2>&1
check "bad surface refused" test $? = 2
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
STUB_SLEEP=2 STUB_GS_VERSION='gamescope "stand-in" \ v1' run --stage=S3 "${common[@]}" "${xcb[@]}" --out="$W/s3" --timeout=10 --commit=abc123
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
    "--afr=hooks --layer-dir=$L --frames=600 --width=1280 --height=720 --pci=0000:01:00.0 --surface=xcb --out=$W/s3 "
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
check "S3 stage.json probe's own exit" test "$(jget "$J" result.timedOut) $(jget "$J" result.probeRc) $(jget "$J" result.probeExit) $(jget "$J" result.signal)" = \
    "false 0 ok null"
check "S3 stage.json surface" test "$(jget "$J" args.surface)" = xcb
check "S3 run.log surface" has "$W/s3/run.log" "^surface=xcb$"
check "S3 run.log probe's own exit" test "$(sed -n 's/^probe_rc=//p; s/^probe_exit=//p' "$W/s3/run.log" | tr '\n' ' ')" = "0 ok "
check "S3 run.log no timed_out" lacks "$W/s3/run.log" "^timed_out=|^probe_stop="
check "S3 stage.json no probeStop" test "$(jget "$J" result.probeStop)" = null
check "S3 guard.txt pre and post" test "$(grep -v '^== guard [a-z]* 20' "$W/s3/guard.txt")" = "pre: healthy (stand-in)
== guard pre rc=0
watch: no game (stand-in)
== guard watch rc=0
post: clean (stand-in)
== guard post rc=0"
check "S3 run.log guard_watch" has "$W/s3/run.log" "^guard_watch=0$"
check "S3 guard watch on the run's pid" has "$T/guard-watch.log" "^watch $W/s3 [0-9][0-9]*$"
check "S3 no guard.invalid" test ! -e "$W/s3/guard.invalid"
check "S3 guard text on the console too" has "$W/run.txt" "^post: clean (stand-in)$"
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
rm -f "$STUB_OUT"/*
run --stage=S0 "${common[@]}" --out="$W/s0-next" --timeout=10
check "next stage rc" test $? = 0
J0=$W/s0-next/stage.json
# the default surface: headless, no gamescope started
check "headless: no gamescope started" test ! -e "$STUB_OUT/gamescope.env"
check "headless: the probe ran" test -s "$STUB_OUT/probe.env"
check "headless: probe env has no layer gate" lacks "$STUB_OUT/probe.env" "^OPEN2GPU_|^VK_ADD_IMPLICIT|^VK_LOADER_LAYERS"
check "headless: probe env real switch" has "$STUB_OUT/probe.env" "^O2G_PROBE_REAL=1$"
check "headless: probe env keeps the rest" has "$STUB_OUT/probe.env" "^O2G_TEST_MARK=kept"
check "headless: probe args" test "$(tr '\n' ' ' <"$STUB_OUT/probe.args")" = \
    "--afr=off --frames=600 --width=1280 --height=720 --pci=0000:01:00.0 --surface=headless --out=$W/s0-next "
check "headless: run.log" test "$(sed -n 's/^surface=//p; s/^gamescope_version=//p' "$W/s0-next/run.log" | tr '\n' '|')" = "headless|none (headless)|"
check "headless: stage.json" test "$(jget "$J0" args.surface)|$(jget "$J0" gamescopeVersion)" = "headless|none (headless)"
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
rm -f "$T/IDLE_GPU0_READY"
touch "$T/IDLE_PAIR_READY"   # the old two-GPU flag does not count
run --stage=S0 "${common[@]}" --out="$W/idle"
check "no IDLE_GPU0_READY refused" test $? = 2
check "no IDLE_GPU0_READY says so" has "$W/run.txt" "refused: $T/IDLE_GPU0_READY does not exist (IDLE_PAIR_READY does not count)"
check "no IDLE_GPU0_READY: no run folder" test ! -e "$W/idle"
pair_flag
touch "$T/IDLE_GPU0_READY"
# the idle-flag tool, when the testing folder has it, decides (not the file alone)
printf '%s\n' '#!/bin/sh' '[ "$1" = check ] || exit 64' \
    '[ -n "${STUB_IDLE_NO-}" ] && { echo "IDLE FLAG REFUSED: $STUB_IDLE_NO"; exit 2; }' 'exit 0' >"$T/tools/idle-flag.sh"
chmod +x "$T/tools/idle-flag.sh"
rm -f "$T/guard.log"
STUB_IDLE_NO="the flag is from another boot" run --stage=S0 "${common[@]}" --out="$W/idle2"
check "idle-flag check no: refused" test $? = 2
check "idle-flag check no: says why" has "$W/run.txt" "refused: $T/tools/idle-flag.sh check: IDLE FLAG REFUSED: the flag is from another boot"
check "idle-flag check no: no run folder, no guard" test ! -e "$W/idle2" -a ! -e "$T/guard.log"
rm -f "$T/IDLE_GPU0_READY"   # the tool's yes is enough (it checks the file itself)
run --stage=S0 "${common[@]}" --out="$W/idle3" --timeout=10
check "idle-flag check yes: runs" test $? = 0
rm -f "$T/guard.log" "$T/guard-watch.log" "$STUB_OUT"/*   # the refusals' check below starts clean
touch "$T/IDLE_GPU0_READY"
rm -f "$T/tools/idle-flag.sh"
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
hang_start=$SECONDS
run --stage=S0 "${common[@]}" --out="$W/hang" --timeout=10
rc=$?
hang_secs=$((SECONDS - hang_start))
unset STUB_HANG O2G_STAGE_GRACE_S
check "hang rc" test $rc = 1
check "hang STOP" has "$W/hang/STOP" "no further signal sent"
check "hang STOP pids" has "$W/hang/STOP" "^pid [0-9]*: [0-9]* (probe)"
check "hang run.log" has "$W/hang/run.log" "^rc=hung$"
check "hang guard post ran" has "$T/guard.log" "^post $W/hang$"
check "hang guard watch ended by the script" has "$W/hang/run.log" "^guard_watch=ended$"
check "hang: the script did not wait for the hung probe (its game watch stopped)" test "$hang_secs" -lt 16
J=$W/hang/stage.json
check "hang stage.json result" test "$(jget "$J" result.rc) $(jget "$J" result.probeEnded) $(jget "$J" times.probeEndUtc)" = "hung false null"
check "hang stage.json stage end" iso_utc "$(jget "$J" times.stageEndUtc)"
check "hang stage.json grace" test "$(jget "$J" args.graceS)" = 2
check "hang stage.json timed out" test "$(jget "$J" result.timedOut) $(jget "$J" result.signal) $(jget "$J" result.probeRc)" = "true TERM null"
check "hang run.log timed_out" has "$W/hang/run.log" "^timed_out=TERM sent after 10 s$"
for _ in $(seq 1 20); do grep -q "ended by itself" "$STUB_OUT/signals" 2>/dev/null && break; sleep 1; done
# the timeout fired once: GNU timeout sends its TERM to the probe and to its process group, so a
# probe that handles the first before the second arrives logs it twice (seen under load)
sigs=$(cat "$STUB_OUT/signals")
check "hang: the timeout's TERM only, then the probe ended by itself" \
    test "$sigs" = "TERM
ended by itself" -o "$sigs" = "TERM
TERM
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
check "guard pre stop: guard.txt" has "$W/guardstop/guard.txt" "^pre: not healthy (stand-in)$"
check "guard pre stop: no GPU_STOP in the testing folder" test ! -e "$T/GPU_STOP"

# the guard's post check says stop: STOP in the run folder with its STOP lines, its text in guard.txt
rm -f "$STUB_OUT"/* "$T/guard.log"
STUB_GUARD_POST_RC=3 run --stage=S1 "${common[@]}" --out="$W/poststop" --timeout=10
check "guard post stop rc" test $? = 1
check "guard post stop: run.log" has "$W/poststop/run.log" "^guard=3$"
check "guard post stop: STOP" test "$(cat "$W/poststop/STOP")" = "STOP: guard post rc=3
STOP: Xid in kernel log
STOP (10 s after end): stand-in health"
check "guard post stop: guard.txt" has "$W/poststop/guard.txt" "^STOP: Xid in kernel log$"
check "guard post stop: guard.txt rc" has "$W/poststop/guard.txt" "^== guard post rc=3$"
check "guard post stop: console too" has "$W/run.txt" "^STOP: Xid in kernel log$"
check "guard post stop: no GPU_STOP in the testing folder" test ! -e "$T/GPU_STOP"
check "guard post stop: stage.json" test "$(jget "$W/poststop/stage.json" result.guard)" = 3
STUB_GUARD_POST_RC=2 run --stage=S1 "${common[@]}" --out="$W/postnote" --timeout=10
check "guard post note rc" test $? = 1
check "guard post note: no STOP" test ! -e "$W/postnote/STOP"
check "guard post note: guard.txt" has "$W/postnote/guard.txt" "^note: correctable AER counter changed"
# the side watch runs until the guard's post check has returned (it waits 3 s here)
S=$W/sys/0000:00:1d.0
mkdir -p "$S"
echo "16.0 GT/s PCIe" >"$S/current_link_speed"
echo 4 >"$S/current_link_width"
printf '#!/bin/sh\necho "journal stand-in"\nwhile :; do sleep 1; done\n' >"$W/bin/journalctl"
chmod +x "$W/bin/journalctl"
STUB_GUARD_POST_SLEEP=3 O2G_STAGE_SYSFS=$W/sys run --stage=S1 "${common[@]}" --out="$W/watch" --timeout=10 --watch-port=0000:00:1d.0
check "watch rc" test $? = 0
JW=$W/watch/stage.json
pe=$(jget "$JW" times.probeEndUnixMs) se=$(jget "$JW" times.stageEndUnixMs)
last=$(tail -n 1 "$W/watch/side-watch.log" | cut -d' ' -f1 | tr -d .)
last_ms=${last:0:13}
check "watch: lines after the probe's end" test "$(awk -v pe="$pe" '$1 * 1000 > pe' "$W/watch/side-watch.log" | wc -l)" -ge 2
check "watch: last look >= 2 s after the probe's end" test "$((last_ms - pe))" -ge 2000
check "watch: last look before the stage's end" test "$last_ms" -le "$se"
check "watch: link speed read" has "$W/watch/side-watch.log" " 16.0 GT/s PCIe 4$"
check "watch: journal" has "$W/watch/journal.log" "^journal stand-in$"
n1=$(wc -l <"$W/watch/side-watch.log")
sleep 2
check "watch: stopped with the stage" test "$(wc -l <"$W/watch/side-watch.log")" = "$n1"
rm -f "$W/bin/journalctl"

# a timeout: rc 124 kept, the probe's own exit (it ended on our TERM) recorded beside it
STUB_TERM=1 run --stage=S0 "${common[@]}" --out="$W/tmo" --timeout=10
check "timeout rc" test $? = 1
check "timeout run.log rc" has "$W/tmo/run.log" "^rc=124$"
check "timeout run.log timed_out" has "$W/tmo/run.log" "^timed_out=TERM sent after 10 s$"
check "timeout run.log probe's exit" test "$(sed -n 's/^probe_rc=//p; s/^probe_exit=//p' "$W/tmo/run.log" | tr '\n' '|')" = "8|stopped by signal|"
J=$W/tmo/stage.json
check "timeout stage.json" test "$(jget "$J" result.rc) $(jget "$J" result.timedOut) $(jget "$J" result.signal) $(jget "$J" result.probeRc) $(jget "$J" result.probeEnded)" = \
    "124 true TERM 8 true"
check "timeout stage.json probeExit" test "$(jget "$J" result.probeExit)|$(jget "$J" result.probeStop)" = "stopped by signal|stopped by TERM"
check "timeout run.log probe_stop" has "$W/tmo/run.log" "^probe_stop=stopped by TERM$"
check "timeout: no STOP" test ! -e "$W/tmo/STOP"
# a probe that dies of the TERM writes nothing; an older layer_probe.json in the folder is not taken
mkdir -p "$W/tmo-die"
printf '{"exitCode":0,"exitName":"ok"}\n' >"$W/tmo-die/layer_probe.json"
touch -d '2001-01-01 00:00:00' "$W/tmo-die/layer_probe.json"
STUB_TERM=die run --stage=S0 "${common[@]}" --out="$W/tmo-die" --timeout=10
check "timeout die rc" test $? = 1
check "timeout die run.log" test "$(sed -n 's/^rc=//p; s/^probe_rc=//p; s/^probe_exit=//p' "$W/tmo-die/run.log" | tr '\n' '|')" = "124|none|none|"
J=$W/tmo-die/stage.json
check "timeout die stage.json" test "$(jget "$J" result.rc) $(jget "$J" result.timedOut) $(jget "$J" result.probeRc) $(jget "$J" result.probeExit) $(jget "$J" result.probeStop)" = \
    "124 true null null null"
check "timeout die: no probe_stop" lacks "$W/tmo-die/run.log" "^probe_stop="

# ---- a game starts during the run: the guard's watch sends the run one TERM, guard.invalid, exit 1
rm -f "$STUB_OUT/signals"
STUB_GAME_AFTER=1 STUB_TERM=1 run --stage=S1 "${common[@]}" --out="$W/game" --timeout=20
rc=$?
check "game: exit 1" test $rc = 1
check "game: guard_watch=3" has "$W/game/run.log" "^guard_watch=3$"
check "game: guard.invalid" has "$W/game/guard.invalid" "game appeared during the run"
check "game: the probe ended on the TERM" has "$W/game/run.log" "^probe_exit=stopped by signal$"
check "game: not a timeout" lacks "$W/game/run.log" "^timed_out=TERM"
check "game: the watch's text in guard.txt" has "$W/game/guard.txt" "^STOP (not a GPU fault): a game started"
check "game: no STOP file (not a GPU fault)" test ! -e "$W/game/STOP"
check "game: guard post still ran" has "$W/game/run.log" "^guard=0$"
check "game: ended well before the timeout" test "$(jget "$W/game/stage.json" times.probeEndUnixMs)" -lt \
    $(( $(jget "$W/game/stage.json" times.probeStartUnixMs) + 15000 ))

# the watch says a game but the run ended well by itself (no TERM reached it): still exit 1
STUB_GAME_AFTER=0 STUB_GAME_NOKILL=1 run --stage=S1 "${common[@]}" --out="$W/game2" --timeout=20
rc=$?
check "game, run ended well: exit 1" test $rc = 1
check "game, run ended well: rc 0, guard_watch=3" test "$(grep -E '^(rc|guard_watch)=' "$W/game2/run.log" | tr '\n' ' ')" = "rc=0 guard_watch=3 "

# the guard marks the run invalid (guard rc unchanged, e.g. the VM flag changed in a perf run): exit 1
STUB_GUARD_INVALID="vm_running changed during the run" run --stage=S1 "${common[@]}" --out="$W/inv" --timeout=10
rc=$?
check "invalid: exit 1" test $rc = 1
check "invalid: run.log" has "$W/inv/run.log" "^invalid=vm_running changed during the run$"
check "invalid: guard 0, rc 0" test "$(grep -E '^(rc|guard)=' "$W/inv/run.log" | tr '\n' ' ')" = "rc=0 guard=0 "
check "S3 run.log no invalid" lacks "$W/s3/run.log" "^invalid="

# ---- one GPU: GPU1_IN_VM, GPU1_VM_ONLY, fewer than two GPUs on the nvidia driver
# refused <case> <why text> <run-stage args...>: exit 2, the reason, no run folder, no guard, no probe
refused() {
    local c=$1 why=$2; shift 2
    rm -f "$T/guard.log" "$STUB_OUT/probe.args" "$STUB_OUT/gamescope.args"
    run "$@" --out="$W/one-$c"
    local rc=$?
    check "one GPU $c: exit 2" test $rc = 2
    check "one GPU $c: says why" grep -qF -- "$why" "$W/run.txt"
    check "one GPU $c: no run folder" test ! -e "$W/one-$c"
    check "one GPU $c: no guard" test ! -e "$T/guard.log"
    check "one GPU $c: no probe" test ! -e "$STUB_OUT/probe.args"
    check "one GPU $c: no gamescope" test ! -e "$STUB_OUT/gamescope.args"
}
# ran <case> <run-stage args...>: a stage that runs on one GPU
ran() {
    local c=$1; shift
    rm -f "$T/guard.log" "$STUB_OUT/probe.args"
    run "$@" --out="$W/one-$c" --timeout=10
    local rc=$?
    check "one GPU $c: runs (exit 0)" test $rc = 0
    check "one GPU $c: probe ran" test -s "$STUB_OUT/probe.args"
    check "one GPU $c: guard pre then post" test "$(cut -d' ' -f1 "$T/guard.log" | tr '\n' ' ')" = "pre post "
}
mkdir -p "$W/sys1/0000:00:1d.0"
echo "8.0 GT/s PCIe" >"$W/sys1/0000:00:1d.0/current_link_speed"
echo 16 >"$W/sys1/0000:00:1d.0/current_link_width"
touch "$T/GPU1_IN_VM"
for s in S2 S3; do
    refused "vm-$s" "refused: $s needs two GPUs (its twin is on the second): $T/GPU1_IN_VM exists" --stage=$s "${common[@]}" "${xcb[@]}"
done
O2G_STAGE_SYSFS=$W/sys1 refused vm-watch "refused: --watch-port watches the port above the second GPU: $T/GPU1_IN_VM exists" \
    --stage=S1 "${common[@]}" "${xcb[@]}" --watch-port=0000:00:1d.0
refused vm-pci "refused: --pci=0000:07:00.0 is the second GPU: $T/GPU1_IN_VM exists" --stage=S0 "${common[@]}" "${xcb[@]}" --pci=0000:07:00.0
ran vm-S0 --stage=S0 "${common[@]}" "${xcb[@]}"
ran vm-S1 --stage=S1 "${common[@]}" "${xcb[@]}"
check "one GPU vm-S1: probe on GPU0" has "$STUB_OUT/probe.args" "^--pci=0000:01:00.0$"
"${clean_env[@]}" "$script" --stage=S3 "${common[@]}" "${xcb[@]}" --out="$W/one-dry" --dry-run >"$W/one-dry.txt" 2>&1
check "one GPU dry S3: exit 0" test $? = 0
check "one GPU dry S3: says a run is refused" grep -qF "now: S3 needs two GPUs (its twin is on the second): $T/GPU1_IN_VM exists" "$W/one-dry.txt"
check "one GPU dry S3: names the second GPU's state" grep -qF "second GPU (0000:07:00.0): $T/GPU1_IN_VM exists" "$W/one-dry.txt"
check "one GPU dry S3: writes nothing" test ! -e "$W/one-dry"
rm -f "$T/GPU1_IN_VM"
touch "$T/GPU1_VM_ONLY"
refused vmonly-S2 "refused: S2 needs two GPUs (its twin is on the second): $T/GPU1_VM_ONLY exists" --stage=S2 "${common[@]}" "${xcb[@]}"
ran vmonly-S1 --stage=S1 "${common[@]}" "${xcb[@]}"
rm -f "$T/GPU1_VM_ONLY"
mv "$DRVDIR/0000:07:00.0" "$W/drv-gpu1"
for s in S2 S3; do
    refused "drv1-$s" "refused: $s needs two GPUs (its twin is on the second): one GPU only: 1 bound to the nvidia driver ($DRVDIR)" \
        --stage=$s "${common[@]}" "${xcb[@]}"
done
O2G_STAGE_SYSFS=$W/sys1 refused drv1-watch "refused: --watch-port watches the port above the second GPU: one GPU only: 1 bound" \
    --stage=S1 "${common[@]}" "${xcb[@]}" --watch-port=0000:00:1d.0
refused drv1-pci "refused: --pci=0000:07:00.0 is the second GPU: one GPU only" --stage=S1 "${common[@]}" "${xcb[@]}" --pci=0000:07:00.0
G1ADDR=0000:08:00.0 refused drv1-g1addr "refused: --pci=0000:08:00.0 is the second GPU" --stage=S1 "${common[@]}" "${xcb[@]}" --pci=0000:08:00.0
ran drv1-S1 --stage=S1 "${common[@]}" "${xcb[@]}"
ran drv1-S0-headless --stage=S0 "${common[@]}"
DRVDIR=$W/no-driver refused drv0-S3 "refused: S3 needs two GPUs (its twin is on the second): one GPU only: 0 bound" --stage=S3 "${common[@]}" "${xcb[@]}"
mv "$W/drv-gpu1" "$DRVDIR/0000:07:00.0"
# two GPUs back: S2 runs again (the rule follows the files; nothing is remembered)
touch "$T/LAYER_REAL_OK"
ran two-S2 --stage=S2 "${common[@]}" "${xcb[@]}"
rm -f "$T/LAYER_REAL_OK"

# ---- the unlock: removing a marker brings the two-GPU stages back, its presence refuses them;
# the one-GPU stages run either way (each marker on its own, in the same folder, nothing remembered)
touch "$T/LAYER_REAL_OK"
for m in GPU1_IN_VM GPU1_VM_ONLY; do
    touch "$T/$m"
    for s in S2 S3; do
        refused "flip-$m-on-$s" "refused: $s needs two GPUs (its twin is on the second): $T/$m exists" --stage=$s "${common[@]}" "${xcb[@]}"
    done
    ran "flip-$m-on-S0" --stage=S0 "${common[@]}"
    ran "flip-$m-on-S1" --stage=S1 "${common[@]}" "${xcb[@]}"
    rm -f "$T/$m"
    for s in S2 S3; do
        ran "flip-$m-off-$s" --stage=$s "${common[@]}" "${xcb[@]}"
        check "one GPU flip-$m-off-$s: the probe has the real-twin switch" has "$STUB_OUT/probe.env" "^O2G_LAYER_REAL_OK_FILE=$T/LAYER_REAL_OK$"
    done
    ran "flip-$m-off-S1" --stage=S1 "${common[@]}" "${xcb[@]}"
    check "one GPU flip-$m-off-S1: the probe still on GPU0" has "$STUB_OUT/probe.args" "^--pci=0000:01:00.0$"
done
# both markers: the first one named
touch "$T/GPU1_IN_VM" "$T/GPU1_VM_ONLY"
refused flip-both-S3 "refused: S3 needs two GPUs (its twin is on the second): $T/GPU1_IN_VM exists" --stage=S3 "${common[@]}" "${xcb[@]}"
rm -f "$T/GPU1_IN_VM"
refused flip-left-S3 "refused: S3 needs two GPUs (its twin is on the second): $T/GPU1_VM_ONLY exists" --stage=S3 "${common[@]}" "${xcb[@]}"
rm -f "$T/GPU1_VM_ONLY"

# ---- the two-GPU idle flag: S2/S3 need IDLE_PAIR_READY of this boot; S0/S1 do not look at it
pf() {  # pf <case> <why> <pair_flag args...>: S2 and S3 refused, S1 runs
    local c=$1 why=$2; shift 2
    if [ "$c" = missing ]; then rm -f "$T/IDLE_PAIR_READY"; else pair_flag "$@"; fi
    refused "pair-$c-S2" "refused: S2 needs the two-GPU idle flag: $T/IDLE_PAIR_READY $why" --stage=S2 "${common[@]}" "${xcb[@]}"
    refused "pair-$c-S3" "refused: S3 needs the two-GPU idle flag: $T/IDLE_PAIR_READY $why" --stage=S3 "${common[@]}" "${xcb[@]}"
    ran "pair-$c-S1" --stage=S1 "${common[@]}" "${xcb[@]}"
}
pf missing "does not exist"
pf single "is the single-GPU idle flag's copy (kind=single-gpu-idle), not a two-GPU one" single-gpu-idle
pf noboot "names no boot_id (an old two-GPU flag)" pair-idle -
printf '2026-12-06T00:59:10\n' >"$T/IDLE_PAIR_READY"   # the old idle-watch flag: a timestamp only
refused pair-oldwatch-S2 "refused: S2 needs the two-GPU idle flag: $T/IDLE_PAIR_READY names no boot_id" --stage=S2 "${common[@]}" "${xcb[@]}"
pf otherboot "is from another boot (boot_id=test-boot-0)" pair-idle test-boot-0
pf old "is 3601 s old (more than its max_age_s 3600)" pair-idle "" 3601
pf oldshort "is 61 s old (more than its max_age_s 60)" pair-idle "" 61 60
{ echo kind=pair-idle; echo boot_id=test-boot-1; echo max_age_s=3600; } >"$T/IDLE_PAIR_READY"
refused pair-nocreated-S2 "refused: S2 needs the two-GPU idle flag: $T/IDLE_PAIR_READY has no created_epoch" --stage=S2 "${common[@]}" "${xcb[@]}"
pair_flag pair-idle "" 3600
ran pair-edge-S2 --stage=S2 "${common[@]}" "${xcb[@]}"
pair_flag
ran pair-ok-S3 --stage=S3 "${common[@]}" "${xcb[@]}"
"${clean_env[@]}" "$script" --stage=S3 "${common[@]}" "${xcb[@]}" --out="$W/pair-dry" --dry-run >"$W/pair-dry.txt" 2>&1
check "pair dry S3: names the flag" grep -qF "two-GPU idle flag (S3): $T/IDLE_PAIR_READY a two-GPU flag of this boot" "$W/pair-dry.txt"
check "pair dry S3: valid, nothing refused" lacks "$W/pair-dry.txt" "a real run would be refused"
pair_flag single-gpu-idle
"${clean_env[@]}" "$script" --stage=S3 "${common[@]}" "${xcb[@]}" --out="$W/pair-dry" --dry-run >"$W/pair-dry.txt" 2>&1
check "pair dry S3 single flag: says a run is refused" grep -qF "now: S3: $T/IDLE_PAIR_READY is the single-GPU idle flag's copy" "$W/pair-dry.txt"
check "pair dry S3: writes nothing" test ! -e "$W/pair-dry"
pair_flag
rm -f "$T/LAYER_REAL_OK"

# ---- the single-GPU refusal script, when the testing folder has one: asked first, its no kept
printf '%s\n' '#!/bin/sh' \
    '{ echo "RUN_KIND=${RUN_KIND-unset}"; printf "%s\n" "$@"; } >"$STUB_OUT/sg.args"' \
    '[ -n "${STUB_SG_REFUSE-}" ] && { echo "REFUSED (stand-in): $STUB_SG_REFUSE. Nothing started."; exit 2; }' \
    'exit 0' >"$T/tools/single-gpu-refuse.sh"
chmod +x "$T/tools/single-gpu-refuse.sh"
ran sg-ok --stage=S1 "${common[@]}" "${xcb[@]}"
check "single-GPU script: asked as a correctness run" has "$STUB_OUT/sg.args" "^RUN_KIND=correctness$"
check "single-GPU script: gets the stage" has "$STUB_OUT/sg.args" "^--stage=S1$"
check "single-GPU script: gets the probe's --afr" has "$STUB_OUT/sg.args" "^--afr=pass$"
check "single-GPU script: gets --pci" has "$STUB_OUT/sg.args" "^--pci=0000:01:00.0$"
STUB_SG_REFUSE="names gpu1" refused sg-no "refused by $T/tools/single-gpu-refuse.sh: REFUSED (stand-in): names gpu1" \
    --stage=S1 "${common[@]}" "${xcb[@]}"
"${clean_env[@]}" STUB_SG_REFUSE=x "$script" --stage=S1 "${common[@]}" "${xcb[@]}" --out="$W/sg-dry" --dry-run \
    >"$W/sg-dry.txt" 2>&1
check "single-GPU script dry: exit 0" test $? = 0
check "single-GPU script dry: says a run is refused" grep -qF "now: $T/tools/single-gpu-refuse.sh: REFUSED (stand-in): x" "$W/sg-dry.txt"
check "single-GPU script dry: writes nothing" test ! -e "$W/sg-dry"

# ---- the pair refusal script (two-GPU stages, and the first light step on GPU1 alone)
printf '%s\n' '#!/bin/sh' \
    '{ echo "RUN_KIND=${RUN_KIND-unset}"; echo "PAIR_STAGE=${PAIR_STAGE-unset}"; printf "%s\n" "$@"; } >"$STUB_OUT/pr.args"' \
    '[ -n "${STUB_PR_REFUSE-}" ] && { echo "REFUSED (pair stand-in): $STUB_PR_REFUSE. Nothing started."; exit 2; }' \
    'exit 0' >"$T/tools/pair-refuse.sh"
chmod +x "$T/tools/pair-refuse.sh"
touch "$T/LAYER_REAL_OK"
pair_flag
asked() {  # asked <case> <pair|single> [PAIR_STAGE]: which script the last run asked
    if [ "$2" = pair ]; then
        check "refusal $1: pair-refuse.sh asked" test -s "$STUB_OUT/pr.args"
        check "refusal $1: PAIR_STAGE=$3" has "$STUB_OUT/pr.args" "^PAIR_STAGE=$3$"
        check "refusal $1: as a correctness run" has "$STUB_OUT/pr.args" "^RUN_KIND=correctness$"
        check "refusal $1: single-gpu-refuse.sh not asked" test ! -e "$STUB_OUT/sg.args"
    else
        check "refusal $1: single-gpu-refuse.sh asked" test -s "$STUB_OUT/sg.args"
        check "refusal $1: pair-refuse.sh not asked" test ! -e "$STUB_OUT/pr.args"
    fi
}
for s in S2 S3; do
    rm -f "$STUB_OUT/pr.args" "$STUB_OUT/sg.args"
    ran "pr-$s" --stage=$s "${common[@]}" "${xcb[@]}"
    asked "$s" pair full
    check "refusal $s: gets the stage and --pci" has "$STUB_OUT/pr.args" "^--stage=$s$"
    check "refusal $s: gets the probe's --afr" has "$STUB_OUT/pr.args" "^--afr=hooks$"
done
for s in S0 S1; do
    rm -f "$STUB_OUT/pr.args" "$STUB_OUT/sg.args"
    ran "pr-touch-$s" --stage=$s "${common[@]}" "${xcb[@]}" --pci=0000:07:00.0
    asked "$s on GPU1" pair touch
    check "refusal $s on GPU1: gets --pci of GPU1" has "$STUB_OUT/pr.args" "^--pci=0000:07:00.0$"
    check "refusal $s on GPU1: the probe on GPU1" has "$STUB_OUT/probe.args" "^--pci=0000:07:00.0$"
    rm -f "$STUB_OUT/pr.args" "$STUB_OUT/sg.args"
    ran "pr-gpu0-$s" --stage=$s "${common[@]}" "${xcb[@]}"
    asked "$s on GPU0" single
done
rm -f "$STUB_OUT/pr.args" "$STUB_OUT/sg.args"
STUB_PR_REFUSE="gates not met" refused pr-no-S3 \
    "refused by $T/tools/pair-refuse.sh (PAIR_STAGE=full): REFUSED (pair stand-in): gates not met" --stage=S3 "${common[@]}" "${xcb[@]}"
STUB_PR_REFUSE="touch: two GPUs" refused pr-no-touch \
    "refused by $T/tools/pair-refuse.sh (PAIR_STAGE=touch): REFUSED (pair stand-in): touch: two GPUs" \
    --stage=S1 "${common[@]}" "${xcb[@]}" --pci=0000:07:00.0
# the pair script's yes does not undo a refusal of its own run-stage checks (markers, idle flag)
touch "$T/GPU1_VM_ONLY"
rm -f "$STUB_OUT/pr.args"
refused pr-marker-S2 "refused: S2 needs two GPUs (its twin is on the second): $T/GPU1_VM_ONLY exists" --stage=S2 "${common[@]}" "${xcb[@]}"
check "refusal with a marker: no script asked" test ! -e "$STUB_OUT/pr.args"
rm -f "$T/GPU1_VM_ONLY"
pair_flag single-gpu-idle
refused pr-flag-S2 "refused: S2 needs the two-GPU idle flag" --stage=S2 "${common[@]}" "${xcb[@]}"
pair_flag
# dry run: names the script and its stage, and its no
"${clean_env[@]}" STUB_PR_REFUSE=y "$script" --stage=S3 "${common[@]}" "${xcb[@]}" --out="$W/pr-dry" --dry-run >"$W/pr-dry.txt" 2>&1
check "pair script dry: exit 0" test $? = 0
check "pair script dry: names it" grep -qF "refusal script: $T/tools/pair-refuse.sh (PAIR_STAGE=full)" "$W/pr-dry.txt"
check "pair script dry: says a run is refused" grep -qF "now: $T/tools/pair-refuse.sh: REFUSED (pair stand-in): y" "$W/pr-dry.txt"
check "pair script dry: writes nothing" test ! -e "$W/pr-dry"
# without pair-refuse.sh: single-gpu-refuse.sh decides S2/S3 too (so GPU1 stays refused where it refuses)
rm -f "$T/tools/pair-refuse.sh" "$STUB_OUT/sg.args"
ran pr-none-S2 --stage=S2 "${common[@]}" "${xcb[@]}"
check "no pair script: single-gpu-refuse.sh asked for S2" test -s "$STUB_OUT/sg.args"
STUB_SG_REFUSE="names gpu1" refused pr-none-no-S2 "refused by $T/tools/single-gpu-refuse.sh: REFUSED (stand-in): names gpu1" \
    --stage=S2 "${common[@]}" "${xcb[@]}"
rm -f "$T/LAYER_REAL_OK"
rm -f "$T/tools/single-gpu-refuse.sh"

echo "run_stage_test: $checks checks, $failed failed"
[ "$failed" = 0 ]
