#!/usr/bin/env bash
# Open2GPU: tests for run-copyin.sh with stand-ins for linktest and the GPU
# guard (no GPU, no Vulkan). SPDX-License-Identifier: MIT
#
# usage: run_copyin_test.sh <run-copyin.sh>
# Checks: the dry run prints the command (with the stop file) and writes
# nothing, also while GPU_STOP exists; the refusals (GPU_STOP, no
# IDLE_PAIR_READY, inherited layer variables, bad arguments) start nothing;
# a run gives linktest its arguments and none of the layer's variables, and
# records run.log; the guard's pre check can stop the start, its post check
# writes STOP in the run folder (never the testing folder's GPU_STOP); a
# failed copy check fails the run; IDLE_PAIR_READY must be a two-GPU flag of
# this boot (the single-GPU copy, no or another boot_id, too old: refused);
# removing GPU1_IN_VM or GPU1_VM_ONLY runs the copy again; the timeout fires one TERM and a linktest
# that ignores it is reported, not signalled again; GPU1_IN_VM, GPU1_VM_ONLY
# or fewer than two GPUs on the nvidia driver refuse the run (exit 2, nothing
# started, no run folder), and GPU1_IN_VM appearing during the guard's pre
# check stops the start.
set -u
script=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
[ -x "$script" ] || { echo "usage: $0 <run-copyin.sh>"; exit 2; }
W=$(mktemp -d /tmp/o2g-copyin-test-XXXXXX)
trap 'rm -rf "$W"' EXIT
checks=0 failed=0
check() {  # check <name> <command...>
    local name=$1; shift
    checks=$((checks + 1))
    if ! "$@"; then failed=$((failed + 1)); echo "FAIL $name"; fi
}
has() { grep -q -- "$2" "$1"; }
lacks() { ! grep -q -E -- "$2" "$1"; }

T=$W/testing
mkdir -p "$T/tools" "$W/bin"
# the two-GPU idle flag: pair_flag [kind] [boot_id, - = none] [age s] [max_age_s] (defaults: a valid one)
echo test-boot-1 >"$W/boot_id"
export O2G_BOOT_ID_FILE=$W/boot_id O2G_NOW_EPOCH=2000000000
pair_flag() {
    { echo "kind=${1:-pair-idle}"; [ "${2-}" = - ] || echo "boot_id=${2:-test-boot-1}"
      echo "created_epoch=$((O2G_NOW_EPOCH - ${3:-60}))"; echo "max_age_s=${4:-3600}"; } >"$T/IDLE_PAIR_READY"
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
[ "$1" = pre ] && [ -n "${STUB_GUARD_PRE_TOUCH-}" ] && touch "$STUB_GUARD_PRE_TOUCH"
[ "$1" = pre ] && [ -n "${STUB_GUARD_PRE_RC-}" ] && { echo "pre: not healthy (stand-in)"; exit "$STUB_GUARD_PRE_RC"; }
[ "$1" = pre ] && { echo "pre: healthy (stand-in)"; exit 0; }
[ -n "${STUB_GUARD_INVALID-}" ] && { echo "INVALID: $STUB_GUARD_INVALID (stand-in)"; echo "$STUB_GUARD_INVALID" >"$2/guard.invalid"; }
case ${STUB_GUARD_POST_RC-0} in
    3) echo "STOP: Xid in kernel log"; echo "post: done"; exit 3 ;;
esac
echo "post: clean (stand-in)"
exit 0
EOF
# linktest stand-in: records its environment and arguments, writes copyin.json
# at --out (STUB_OK=false: a failed check, exit 2); STUB_HANG=1 ignores TERM
# for a while (then ends by itself).
cat >"$W/bin/linktest" <<'EOF'
#!/bin/bash
env >"$STUB_OUT/linktest.env"
printf '%s\n' "$@" >"$STUB_OUT/linktest.args"
o=
for a in "$@"; do case $a in --out=*) o=${a#--out=} ;; esac; done
if [ "${STUB_SLOW-}" = 1 ]; then
    rm -f "$STUB_OUT/linktest.term"
    trap 'echo TERM >>"$STUB_OUT/linktest.term"; printf "{\n  \"ok\": false\n}\n" >"$o"; exit 4' TERM
    end=$((SECONDS + 15))
    while [ $SECONDS -lt $end ]; do sleep 1 & wait $!; done
    exit 0
fi
if [ "${STUB_HANG-}" = 1 ]; then
    echo $$ >"$STUB_OUT/linktest.pid"
    trap '' TERM
    end=$((SECONDS + 20))
    while [ $SECONDS -lt $end ]; do sleep 1; done
    exit 0
fi
ok=${STUB_OK:-true}
printf '{\n  "test": "copyin",\n  "copies": 10,\n  "ok": %s\n}\n' "$ok" >"$o"
echo "copyin stand-in ok=$ok"
[ "$ok" = true ] && exit 0
exit 2
EOF
chmod +x "$T/tools/gpu-guard.sh" "$W/bin/linktest"
export STUB_OUT=$W
# the nvidia driver's folder: two GPUs bound (names only; the script lists, never opens)
export DRVDIR=$W/drv
mkdir -p "$DRVDIR/0000:01:00.0" "$DRVDIR/0000:07:00.0" "$DRVDIR/module"
touch "$DRVDIR/bind" "$DRVDIR/new_id"
LT=$W/bin/linktest
base=(--testing-dir="$T" --linktest="$LT")

# 1. dry run: the command with the stop file and the output; nothing written, nothing run
out=$W/run-dry
"$script" "${base[@]}" --out="$out" --seconds=5 --dry-run >"$W/dry.txt" 2>&1
check "dry run exits 0" [ $? = 0 ]
check "dry run shows the stop files" grep -qF -- "--stop-file=$T/GPU_STOP\\,$T/GPU1_IN_VM " "$W/dry.txt"  # %q escapes the comma
check "dry run shows the result file" has "$W/dry.txt" "--out=$out/copyin.json"
check "dry run shows copyin and its options" has "$W/dry.txt" "copyin --seconds=5 --bytes=14745600 --slots=2"
check "dry run: one TERM, no KILL" has "$W/dry.txt" "timeout --signal=TERM 60 env"
check "dry run: no -k" lacks "$W/dry.txt" "timeout.* -k|KILL "
check "dry run: layer variables removed" has "$W/dry.txt" "-u OPEN2GPU_AFR"
check "dry run writes nothing" [ ! -e "$out" ]
check "dry run runs nothing" [ ! -e "$W/linktest.args" ]
check "dry run runs no guard" [ ! -e "$T/guard.log" ]
touch "$T/GPU_STOP"
"$script" "${base[@]}" --out="$out" --dry-run >"$W/dry2.txt" 2>&1
check "dry run under GPU_STOP exits 0" [ $? = 0 ]
check "dry run under GPU_STOP says a run is refused" has "$W/dry2.txt" "GPU_STOP exists: a real run would be refused"
check "dry run under GPU_STOP writes nothing" [ ! -e "$out" ]

# 2. refusals: nothing started, no run folder
out=$W/run-refused
"$script" "${base[@]}" --out="$out" >"$W/r1.txt" 2>&1
check "GPU_STOP: refused (2)" [ $? = 2 ]
check "GPU_STOP: says why" has "$W/r1.txt" "refused: $T/GPU_STOP exists"
rm -f "$T/GPU_STOP"
mv "$T/IDLE_PAIR_READY" "$T/IDLE_PAIR_READY.x"
"$script" "${base[@]}" --out="$out" >"$W/r2.txt" 2>&1
check "no IDLE_PAIR_READY: refused (2)" [ $? = 2 ]
check "no IDLE_PAIR_READY: says why" has "$W/r2.txt" "IDLE_PAIR_READY does not exist"
mv "$T/IDLE_PAIR_READY.x" "$T/IDLE_PAIR_READY"
OPEN2GPU_AFR=hooks "$script" "${base[@]}" --out="$out" >"$W/r3.txt" 2>&1
check "inherited layer variable: refused (2)" [ $? = 2 ]
check "inherited layer variable: named" has "$W/r3.txt" "OPEN2GPU_AFR"
VK_LOADER_LAYERS_ENABLE='*' "$script" "${base[@]}" --out="$out" >/dev/null 2>&1
check "inherited loader layer switch: refused (2)" [ $? = 2 ]
for bad in --seconds=0 --seconds=21 --seconds=x --bytes=4095 --bytes=4098 --bytes=67108868 --slots=0 --slots=4 \
           --rate=1001 --rate=1.5 --verify-every=1000001 --queue=compute --timeout=9 "--seconds=20 --timeout=29" \
           --gpu1=7:0.0 --bogus; do
    # shellcheck disable=SC2086
    "$script" "${base[@]}" --out="$out" $bad >/dev/null 2>&1
    check "bad argument $bad: refused (2)" [ $? = 2 ]
done
"$script" --testing-dir=testing --linktest="$LT" --out="$out" >/dev/null 2>&1
check "relative testing dir: refused (2)" [ $? = 2 ]
"$script" "${base[@]}" --out=run >/dev/null 2>&1
check "relative run folder: refused (2)" [ $? = 2 ]
# the second GPU not usable: GPU1_IN_VM, GPU1_VM_ONLY, fewer than two GPUs on the nvidia driver
touch "$T/GPU1_IN_VM"
"$script" "${base[@]}" --out="$out" >"$W/v1.txt" 2>&1
check "GPU1_IN_VM: refused (2)" [ $? = 2 ]
check "GPU1_IN_VM: says why" has "$W/v1.txt" "refused: $T/GPU1_IN_VM exists"
"$script" "${base[@]}" --out="$out" --dry-run >"$W/v1d.txt" 2>&1
check "GPU1_IN_VM: dry run exits 0" [ $? = 0 ]
check "GPU1_IN_VM: dry run says a run is refused" has "$W/v1d.txt" "GPU1_IN_VM exists (the second GPU is in a virtual machine): a real run would be refused"
rm -f "$T/GPU1_IN_VM"
touch "$T/GPU1_VM_ONLY"
"$script" "${base[@]}" --out="$out" >"$W/v2.txt" 2>&1
check "GPU1_VM_ONLY: refused (2)" [ $? = 2 ]
check "GPU1_VM_ONLY: says why" has "$W/v2.txt" "refused: $T/GPU1_VM_ONLY exists"
rm -f "$T/GPU1_VM_ONLY"
mv "$DRVDIR/0000:07:00.0" "$W/drv-gpu1"
"$script" "${base[@]}" --out="$out" >"$W/v3.txt" 2>&1
check "one GPU on the driver: refused (2)" [ $? = 2 ]
check "one GPU on the driver: says why" has "$W/v3.txt" "copyin needs two GPUs; 1 bound to the nvidia driver"
"$script" "${base[@]}" --out="$out" --dry-run >"$W/v3d.txt" 2>&1
check "one GPU: dry run says a run is refused" has "$W/v3d.txt" "1 bound to the nvidia driver ($DRVDIR): a real run would be refused"
DRVDIR=$W/no-such-driver "$script" "${base[@]}" --out="$out" >"$W/v4.txt" 2>&1
check "no nvidia driver folder: refused (2)" [ $? = 2 ]
check "no nvidia driver folder: says 0" has "$W/v4.txt" "copyin needs two GPUs; 0 bound"
mv "$W/drv-gpu1" "$DRVDIR/0000:07:00.0"
# the two-GPU idle flag: present but not one of this boot for both GPUs
pr() {  # pr <case> <why> <pair_flag args...>
    local c=$1 why=$2; shift 2
    pair_flag "$@"
    "$script" "${base[@]}" --out="$out" >"$W/p.txt" 2>&1
    check "pair flag $c: refused (2)" [ $? = 2 ]
    check "pair flag $c: says why" grep -qF "refused: $T/IDLE_PAIR_READY $why" "$W/p.txt"
    "$script" "${base[@]}" --out="$out" --dry-run >"$W/pd.txt" 2>&1
    check "pair flag $c: dry run says a run is refused" grep -qF "now: $T/IDLE_PAIR_READY $why: a real run would be refused" "$W/pd.txt"
}
pr single "is the single-GPU idle flag's copy (kind=single-gpu-idle), not a two-GPU one" single-gpu-idle
pr noboot "names no boot_id (an old two-GPU flag)" pair-idle -
pr otherboot "is from another boot (boot_id=test-boot-0)" pair-idle test-boot-0
pr old "is 3601 s old (more than its max_age_s 3600)" pair-idle "" 3601
pr oldshort "is 61 s old (more than its max_age_s 60)" pair-idle "" 61 60
printf '2026-12-06T00:59:10\n' >"$T/IDLE_PAIR_READY"   # the old idle-watch flag: a timestamp only
"$script" "${base[@]}" --out="$out" >"$W/p.txt" 2>&1
check "pair flag timestamp only: refused (2)" [ $? = 2 ]
check "pair flag timestamp only: says why" grep -qF "names no boot_id" "$W/p.txt"
{ echo kind=pair-idle; echo boot_id=test-boot-1; } >"$T/IDLE_PAIR_READY"
"$script" "${base[@]}" --out="$out" >"$W/p.txt" 2>&1
check "pair flag without created_epoch: refused" grep -qF "refused: $T/IDLE_PAIR_READY has no created_epoch" "$W/p.txt"
pair_flag
check "refusals start nothing" [ ! -e "$W/linktest.args" ]
check "refusals run no guard" [ ! -e "$T/guard.log" ]
check "refusals write no run folder" [ ! -e "$out" ]

# 3. a run: linktest's arguments, its environment, run.log, the guard before and after
out=$W/run-ok
"$script" "${base[@]}" --out="$out" --seconds=3 --bytes=65536 --slots=3 --rate=82 --verify-every=4 --queue=gfx \
    --gpu1=0000:07:00.0 >"$W/ok.txt" 2>&1
check "run exits 0" [ $? = 0 ]
check "linktest ran copyin" has "$W/linktest.args" "^copyin$"
for a in --seconds=3 --bytes=65536 --slots=3 --rate=82 --verify-every=4 --queue=gfx --gpu1=0000:07:00.0 \
         "--stop-file=$T/GPU_STOP,$T/GPU1_IN_VM" "--out=$out/copyin.json"; do
    check "linktest got $a" has "$W/linktest.args" "^$a\$"
done
check "linktest got no layer variable" lacks "$W/linktest.env" "^(OPEN2GPU_|VK_LOADER_LAYERS_|VK_ADD_IMPLICIT_LAYER_PATH|VK_INSTANCE_LAYERS)"
check "run.log: linktest's hash" has "$out/run.log" "^linktest_sha256=$(sha256sum "$LT" | cut -d' ' -f1)$"
check "run.log: command" has "$out/run.log" "^command: timeout --signal=TERM 60 env"
check "run.log: guard pre" has "$out/run.log" "^guard_pre=0$"
check "run.log: rc" has "$out/run.log" "^rc=0$"
check "run.log: not timed out" has "$out/run.log" "^timed_out=no$"
check "run.log: copyin ok" has "$out/run.log" "^copyin_ok=true$"
check "run.log: guard post" has "$out/run.log" "^guard=0$"
check "run.log: guard watch" has "$out/run.log" "^guard_watch=0$"
check "guard watch on the run's pid" has "$T/guard-watch.log" "^watch $out [0-9][0-9]*$"
check "guard.txt has the watch" has "$out/guard.txt" "^watch: no game (stand-in)$"
check "run.log: start and end" has "$out/run.log" "^end_utc=20"
check "guard ran pre then post" [ "$(cut -d' ' -f1 "$T/guard.log" | tr '\n' ' ')" = "pre post " ]
check "guard.txt has both" has "$out/guard.txt" "post: clean (stand-in)"
check "copyin.log has linktest's output" has "$out/copyin.log" "copyin stand-in ok=true"
check "no STOP" [ ! -e "$out/STOP" ]
check "GPU_STOP never written" [ ! -e "$T/GPU_STOP" ]

# 3b. the unlock: each marker refuses, removing it runs the copy again (same folder, nothing remembered)
for m in GPU1_IN_VM GPU1_VM_ONLY; do
    touch "$T/$m"
    rm -f "$W/linktest.args" "$T/guard.log"
    "$script" "${base[@]}" --out="$W/flip-$m-on" >"$W/f.txt" 2>&1
    check "flip $m present: refused (2)" [ $? = 2 ]
    check "flip $m present: says why" has "$W/f.txt" "refused: $T/$m exists"
    check "flip $m present: nothing started" test ! -e "$W/linktest.args" -a ! -e "$T/guard.log" -a ! -e "$W/flip-$m-on"
    rm -f "$T/$m"
    "$script" "${base[@]}" --out="$W/flip-$m-off" --seconds=1 >"$W/f.txt" 2>&1
    check "flip $m removed: runs (0)" [ $? = 0 ]
    check "flip $m removed: linktest ran copyin" has "$W/linktest.args" "^copyin$"
    check "flip $m removed: guard pre then post" [ "$(cut -d' ' -f1 "$T/guard.log" | tr '\n' ' ')" = "pre post " ]
done
# the pair flag of the other kind: the single-GPU copy refuses even with both markers gone
pair_flag single-gpu-idle
rm -f "$W/linktest.args"
"$script" "${base[@]}" --out="$W/flip-single" >"$W/f.txt" 2>&1
check "flip markers gone, single-GPU flag copy: refused (2)" [ $? = 2 ]
check "flip markers gone, single-GPU flag copy: nothing started" test ! -e "$W/linktest.args"
pair_flag

# 4. a failed copy check fails the run
out=$W/run-bad
STUB_OK=false "$script" "${base[@]}" --out="$out" >/dev/null 2>&1
check "failed check: exit 1" [ $? = 1 ]
check "failed check: rc 2" has "$out/run.log" "^rc=2$"
check "failed check: copyin_ok=false" has "$out/run.log" "^copyin_ok=false$"

# 5. the guard's pre check stops the start
rm -f "$T/guard.log" "$W/linktest.args"
out=$W/run-pre
STUB_GUARD_PRE_RC=3 "$script" "${base[@]}" --out="$out" >/dev/null 2>&1
check "guard pre refuses: exit 1" [ $? = 1 ]
check "guard pre refuses: STOP" has "$out/STOP" "STOP: guard pre rc=3"
check "guard pre refuses: linktest not run" [ ! -e "$W/linktest.args" ]
check "guard pre refuses: no post" [ "$(cut -d' ' -f1 "$T/guard.log" | tr '\n' ' ')" = "pre " ]

# 5b. GPU1_IN_VM appears while the guard's pre check runs: STOP, linktest not run
rm -f "$T/guard.log" "$W/linktest.args"
out=$W/run-vm-pre
STUB_GUARD_PRE_TOUCH=$T/GPU1_IN_VM "$script" "${base[@]}" --out="$out" >/dev/null 2>&1
check "GPU1_IN_VM during guard pre: exit 1" [ $? = 1 ]
check "GPU1_IN_VM during guard pre: STOP" has "$out/STOP" "STOP: $T/GPU1_IN_VM appeared before the start"
check "GPU1_IN_VM during guard pre: linktest not run" [ ! -e "$W/linktest.args" ]
rm -f "$T/GPU1_IN_VM"

# 5c. a game starts during the run: the watch sends one TERM, guard.invalid, exit 1, no STOP
out=$W/run-game
STUB_GAME_AFTER=1 STUB_SLOW=1 "$script" "${base[@]}" --out="$out" >/dev/null 2>&1
check "game: exit 1" [ $? = 1 ]
check "game: guard_watch=3" has "$out/run.log" "^guard_watch=3$"
check "game: guard.invalid" has "$out/guard.invalid" "game appeared during the run"
check "game: linktest ended on the TERM" has "$W/linktest.term" "^TERM$"
check "game: not a timeout" has "$out/run.log" "^timed_out=no$"
check "game: no STOP file (not a GPU fault)" [ ! -e "$out/STOP" ]
check "game: guard post still ran" has "$out/run.log" "^guard=0$"

# 5d. the watch says a game but linktest ended well by itself (no TERM reached it): still exit 1
out=$W/run-game2
STUB_GAME_AFTER=0 STUB_GAME_NOKILL=1 "$script" "${base[@]}" --out="$out" >/dev/null 2>&1
check "game, run ended well: exit 1" [ $? = 1 ]
check "game, run ended well: rc 0, guard_watch=3" [ "$(grep -E '^(rc|guard_watch)=' "$out/run.log" | tr '\n' ' ')" = "rc=0 guard_watch=3 " ]

# 5e. the guard marks the run invalid (guard rc unchanged): exit 1, invalid= in run.log
out=$W/run-inv
STUB_GUARD_INVALID="vm_running changed during the run" "$script" "${base[@]}" --out="$out" >/dev/null 2>&1
check "invalid: exit 1" [ $? = 1 ]
check "invalid: run.log" has "$out/run.log" "^invalid=vm_running changed during the run$"
check "invalid: rc 0, guard 0" [ "$(grep -E '^(rc|guard)=' "$out/run.log" | tr '\n' ' ')" = "rc=0 guard=0 " ]
check "a clean run has no invalid=" lacks "$W/run-ok/run.log" "^invalid="

# 6. the guard's post check says stop: STOP in the run folder only
out=$W/run-post
STUB_GUARD_POST_RC=3 "$script" "${base[@]}" --out="$out" >/dev/null 2>&1
check "guard post stop: exit 1" [ $? = 1 ]
check "guard post stop: STOP" has "$out/STOP" "STOP: guard post rc=3"
check "guard post stop: its STOP lines" has "$out/STOP" "STOP: Xid in kernel log"
check "guard post stop: GPU_STOP never written" [ ! -e "$T/GPU_STOP" ]

# 7. a linktest that ignores the TERM: reported with its /proc stat, no second signal
out=$W/run-hang
start=$SECONDS
STUB_HANG=1 O2G_COPYIN_GRACE_S=2 "$script" "${base[@]}" --out="$out" --seconds=1 --timeout=11 >/dev/null 2>&1
rc=$?
check "hang: exit 1" [ $rc = 1 ]
check "hang: STOP says no further signal" has "$out/STOP" "no further signal sent"
check "hang: STOP has the pid's stat" has "$out/STOP" "^pid [0-9]*: [0-9]* ("
check "hang: run.log rc=hung" has "$out/run.log" "^rc=hung$"
check "hang: guard post still ran" has "$out/run.log" "^guard=0$"
check "hang: guard watch ended by the script" has "$out/run.log" "^guard_watch=ended$"
check "hang: waited timeout + grace" [ $((SECONDS - start)) -ge 12 ]
check "hang: the script did not wait for the hung linktest (its game watch stopped)" [ $((SECONDS - start)) -lt 19 ]
# the stand-in ends by itself (20 s after it started); wait for it so nothing is left
hp=$(cat "$W/linktest.pid" 2>/dev/null)
check "hang: the stand-in's pid" [ -n "$hp" ]
for _ in $(seq 1 30); do
    [ -n "$hp" ] && [ -d "/proc/$hp" ] || break
    sleep 1
done

# 6. the pair refusal script, when the testing folder has one: asked last (after GPU_STOP, the markers and
# the two-GPU idle flag), PAIR_STAGE=full, linktest's arguments plus --gpus=gpu0,gpu1; its no kept
printf '%s\n' '#!/bin/sh' \
    '{ echo "PAIR_STAGE=${PAIR_STAGE-unset}"; printf "%s\n" "$@"; } >"$STUB_OUT/pr.args"' \
    '[ -n "${STUB_PR_REFUSE-}" ] && { echo "REFUSED (pair stand-in): $STUB_PR_REFUSE. Nothing started."; exit 2; }' \
    'exit 0' >"$T/tools/pair-refuse.sh"
chmod +x "$T/tools/pair-refuse.sh"
pair_flag
rm -f "$W/linktest.args" "$T/guard.log" "$STUB_OUT/pr.args"
"$script" "${base[@]}" --out="$W/pr-ok" --seconds=1 --gpu1=0000:07:00.0 >"$W/pr.txt" 2>&1
check "pair script yes: runs (0)" [ $? = 0 ]
check "pair script: PAIR_STAGE=full" has "$STUB_OUT/pr.args" "^PAIR_STAGE=full$"
check "pair script: gets copyin" has "$STUB_OUT/pr.args" "^copyin$"
check "pair script: gets --gpu1" has "$STUB_OUT/pr.args" "^--gpu1=0000:07:00.0$"
check "pair script: gets the two-GPU word" has "$STUB_OUT/pr.args" "^--gpus=gpu0,gpu1$"
check "pair script: the word is not given to linktest" lacks "$W/linktest.args" "^--gpus="
rm -f "$W/linktest.args" "$T/guard.log"
STUB_PR_REFUSE="G4 missing" "$script" "${base[@]}" --out="$W/pr-no" >"$W/pr.txt" 2>&1
check "pair script no: refused (2)" [ $? = 2 ]
check "pair script no: says why" has "$W/pr.txt" "refused by $T/tools/pair-refuse.sh (PAIR_STAGE=full): REFUSED (pair stand-in): G4 missing"
check "pair script no: nothing started" test ! -e "$W/linktest.args" -a ! -e "$T/guard.log" -a ! -e "$W/pr-no"
STUB_PR_REFUSE=z "$script" "${base[@]}" --out="$W/pr-dry" --dry-run >"$W/prd.txt" 2>&1
check "pair script dry: exit 0" [ $? = 0 ]
check "pair script dry: names it" has "$W/prd.txt" "refusal script: $T/tools/pair-refuse.sh (PAIR_STAGE=full)"
check "pair script dry: says a run is refused" has "$W/prd.txt" "now: $T/tools/pair-refuse.sh: REFUSED (pair stand-in): z. Nothing started.: a real run would be refused"
check "pair script dry: writes nothing" test ! -e "$W/pr-dry"
# its own refusals come first: with a marker the pair script is not asked
touch "$T/GPU1_VM_ONLY"; rm -f "$STUB_OUT/pr.args"
"$script" "${base[@]}" --out="$W/pr-m" >"$W/pr.txt" 2>&1
check "marker before the pair script: refused (2)" [ $? = 2 ]
check "marker before the pair script: not asked" test ! -e "$STUB_OUT/pr.args"
rm -f "$T/GPU1_VM_ONLY" "$T/tools/pair-refuse.sh"

echo "$checks checks, $failed failed"
[ "$failed" = 0 ]
