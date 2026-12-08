#!/usr/bin/env bash
# Open2GPU P0 link test: one guarded run of "linktest copyin" (host memory ->
# GPU1's own memory, the direction the P0 matrix did not measure).
# SPDX-License-Identifier: MIT
#
# usage: run-copyin.sh --testing-dir=<dir> --linktest=<linktest binary> --out=<run folder> [options] [--dry-run]
#   --seconds=4        copy run length (1..20)
#   --bytes=14745600   one copy (4096..67108864, a multiple of 4; default one 2560x1440 RGBA8 frame)
#   --slots=2          copies in flight (1..3)
#   --rate=0           copies per second (0: back to back; whole numbers 0..1000)
#   --verify-every=32  every Nth copy is copied back and checked (0..1000000)
#   --queue=copy|gfx   GPU1's copy-engine queue (default) or its graphics queue
#   --timeout=60       seconds before timeout sends TERM (at least --seconds + 10)
#   --gpu0=<PCI> --gpu1=<PCI>   which GPU is which (else linktest's own choice: by PCI address)
#   --dry-run          print the preconditions and the command; run nothing, write nothing
#
# What the run folder gets:
# - run.log: commit=, linktest_sha256=, start_utc=, command:, guard_pre=,
#   rc= (124: the timeout sent its TERM), timed_out=, copyin_ok= (from
#   copyin.json), guard_watch=, guard=, invalid= (the guard marked the run
#   invalid: guard.invalid's first line; the exit is then 1), end_utc=.
# - copyin.json (linktest's result), copyin.log (its console output).
# - guard.txt: everything the guard printed (pre and post).
# - STOP: when the guard refuses the start, when its post check returns 3 or
#   more, or when linktest does not end after the TERM. Only in the run
#   folder: <testing-dir>/GPU_STOP is never written.
#
# Rules this script keeps:
# - Nothing starts while <testing-dir>/GPU_STOP exists or without a
#   two-GPU idle flag <testing-dir>/IDLE_PAIR_READY of this boot: not the
#   single-GPU flag's copy (kind=single-gpu-idle), its boot_id this boot's
#   (/proc/sys/kernel/random/boot_id), no older than its max_age_s (default
#   3600) by its created_epoch; nor when <testing-dir>/tools/pair-refuse.sh,
#   if it is there, says no (PAIR_STAGE=full, linktest's arguments plus
#   --gpus=gpu0,gpu1: the gates for two-GPU work); linktest also gets
#   --stop-file=<testing-dir>/GPU_STOP,<testing-dir>/GPU1_IN_VM (it refuses
#   before opening Vulkan, and ends the copies if either file appears).
# - GPU1 only: the run copies into the second GPU, so nothing starts (exit 2,
#   no run folder) while <testing-dir>/GPU1_IN_VM exists (the second GPU is
#   handed to a virtual machine), while <testing-dir>/GPU1_VM_ONLY exists (it
#   is kept for one), or when fewer than two GPUs are bound to the nvidia
#   driver (the names in $DRVDIR, default /sys/bus/pci/drivers/nvidia: a
#   folder listing, no GPU file is opened).
# - The guard (<testing-dir>/tools/gpu-guard.sh) runs before and after, with
#   the caller's GPUS/PORTS/MAX_COR/GUARD_NVML, and its game watch
#   (gpu-guard.sh watch <run folder> <pid>) beside the run: a game that
#   starts leaves guard.invalid and sends the run one TERM (guard_watch=3,
#   exit 1; "ended" when linktest hung).
# - The layer's and the loader's layer variables never reach linktest: refused
#   if the caller has any, and removed anyway.
# - timeout fires once, with TERM (no -k, no KILL, no later signal; GNU
#   timeout sends it to linktest and to its own process group, so linktest
#   may see it twice at the same moment). If linktest
#   is still there the grace time after that, STOP gets the PIDs and their
#   /proc/<pid>/stat, and nothing more is sent.
# - No NVML call from linktest (copyin makes none); the guard decides its own.
# The runner holds the GPU slot; this script does not take it.
set -u

die() { echo "run-copyin: $*" >&2; exit 2; }
utc_now() { date -u +%Y-%m-%dT%H:%M:%S.%3NZ; }
isnum() { case $1 in ''|*[!0-9]*) return 1 ;; esac; }
ispci() { case $1 in [0-9a-f][0-9a-f][0-9a-f][0-9a-f]:[0-9a-f][0-9a-f]:[0-9a-f][0-9a-f].[0-7]) return 0 ;; esac; return 1; }

T= lt= out= seconds=4 bytes=14745600 slots=2 rate=0 every=32 queue=copy tmo=60 gpu0= gpu1= dry=0
for a in "$@"; do
    case $a in
        --testing-dir=*) T=${a#*=} ;;
        --linktest=*) lt=${a#*=} ;;
        --out=*) out=${a#*=} ;;
        --seconds=*) seconds=${a#*=} ;;
        --bytes=*) bytes=${a#*=} ;;
        --slots=*) slots=${a#*=} ;;
        --rate=*) rate=${a#*=} ;;
        --verify-every=*) every=${a#*=} ;;
        --queue=*) queue=${a#*=} ;;
        --timeout=*) tmo=${a#*=} ;;
        --gpu0=*) gpu0=${a#*=} ;;
        --gpu1=*) gpu1=${a#*=} ;;
        --dry-run) dry=1 ;;
        *) die "unknown argument: $a" ;;
    esac
done

[ -n "$T" ] && [ -n "$lt" ] && [ -n "$out" ] || die "--testing-dir, --linktest and --out are required"
case $T in /*) ;; *) die "--testing-dir must be an absolute path" ;; esac
case $out in /*) ;; *) die "--out must be an absolute path" ;; esac
for n in "$seconds" "$bytes" "$slots" "$rate" "$every" "$tmo"; do isnum "$n" || die "not a whole number: $n"; done
[ "$seconds" -ge 1 ] && [ "$seconds" -le 20 ] || die "--seconds must be 1..20"
[ "$bytes" -ge 4096 ] && [ "$bytes" -le 67108864 ] && [ $((bytes % 4)) = 0 ] || die "--bytes must be 4096..67108864 and a multiple of 4"
[ "$slots" -ge 1 ] && [ "$slots" -le 3 ] || die "--slots must be 1..3"
[ "$rate" -le 1000 ] || die "--rate must be 0..1000"
[ "$every" -le 1000000 ] || die "--verify-every must be 0..1000000"
case $queue in copy|gfx) ;; *) die "--queue must be copy or gfx" ;; esac
[ "$tmo" -ge 10 ] && [ "$tmo" -ge $((seconds + 10)) ] || die "--timeout must be at least 10 and at least --seconds + 10"
if [ -n "$gpu0" ]; then ispci "$gpu0" || die "--gpu0 is not a PCI address: $gpu0"; fi
if [ -n "$gpu1" ]; then ispci "$gpu1" || die "--gpu1 is not a PCI address: $gpu1"; fi
# O2G_COPYIN_GRACE_S shortens the 30 s wait after the timeout's TERM for this
# script's own test; it never adds a signal.
grace=${O2G_COPYIN_GRACE_S:-30}
isnum "$grace" && [ "$grace" -ge 1 ] || die "O2G_COPYIN_GRACE_S must be a number >= 1"

# GPUs bound to the nvidia driver: the PCI names in its driver folder (listed, never opened).
nvidia_gpus() {
    local n=0 e
    for e in "${DRVDIR:-/sys/bus/pci/drivers/nvidia}"/[0-9a-f][0-9a-f][0-9a-f][0-9a-f]:[0-9a-f][0-9a-f]:[0-9a-f][0-9a-f].[0-7]; do
        [ -e "$e" ] && n=$((n + 1))
    done
    echo "$n"
}
# Why <testing-dir>/IDLE_PAIR_READY does not show both GPUs idle in this boot ("" when it does).
# It must exist, not be the single-GPU flag's copy (kind=single-gpu-idle), name this boot's
# boot_id and be younger than its max_age_s (default 3600 s) by its created_epoch. Reads files only.
pair_flag_why() {
    local f=$T/IDLE_PAIR_READY kind boot now created max
    [ -e "$f" ] || { echo "$f does not exist"; return; }
    kind=$(sed -n 's/^kind=//p' "$f" | head -n 1)
    [ "$kind" != single-gpu-idle ] || { echo "$f is the single-GPU idle flag's copy (kind=single-gpu-idle), not a two-GPU one"; return; }
    boot=$(sed -n 's/^boot_id=//p' "$f" | head -n 1)
    [ -n "$boot" ] || { echo "$f names no boot_id (an old two-GPU flag)"; return; }
    [ "$boot" = "$(cat "${O2G_BOOT_ID_FILE:-/proc/sys/kernel/random/boot_id}" 2>/dev/null)" ] \
        || { echo "$f is from another boot (boot_id=$boot)"; return; }
    created=$(sed -n 's/^created_epoch=//p' "$f" | head -n 1)
    max=$(sed -n 's/^max_age_s=//p' "$f" | head -n 1)
    case $created in ''|*[!0-9]*) echo "$f has no created_epoch"; return ;; esac
    case $max in ''|*[!0-9]*) max=3600 ;; esac
    now=${O2G_NOW_EPOCH:-$(date +%s)}
    [ $((now - created)) -le "$max" ] || echo "$f is $((now - created)) s old (more than its max_age_s $max)"
}
# Why the second GPU cannot be used now ("" when it can).
no_gpu1() {
    if [ -e "$T/GPU1_IN_VM" ]; then echo "$T/GPU1_IN_VM exists (the second GPU is in a virtual machine)"; return; fi
    if [ -e "$T/GPU1_VM_ONLY" ]; then echo "$T/GPU1_VM_ONLY exists (the second GPU is kept for a virtual machine)"; return; fi
    local n
    n=$(nvidia_gpus)
    [ "$n" -ge 2 ] || echo "copyin needs two GPUs; $n bound to the nvidia driver (${DRVDIR:-/sys/bus/pci/drivers/nvidia})"
}

layer_vars() {
    env | sed -n 's/^\(OPEN2GPU_[A-Za-z0-9_]*\|DISABLE_OPEN2GPU_AFR\|VK_ADD_IMPLICIT_LAYER_PATH\|VK_IMPLICIT_LAYER_PATH\|VK_LOADER_LAYERS_[A-Za-z0-9_]*\|VK_INSTANCE_LAYERS\|O2G_PROBE_[A-Za-z0-9_]*\|O2G_LAYER_[A-Za-z0-9_]*\)=.*/\1/p'
}
inherited=$(layer_vars | tr '\n' ' ')
[ -z "$inherited" ] || die "refused: the caller's environment has $inherited(unset them first)"
unset_args=()
for v in OPEN2GPU_AFR OPEN2GPU_AFR_TEST_HOOKS OPEN2GPU_AFR_CONTENT DISABLE_OPEN2GPU_AFR VK_ADD_IMPLICIT_LAYER_PATH \
         VK_IMPLICIT_LAYER_PATH VK_LOADER_LAYERS_ENABLE VK_LOADER_LAYERS_DISABLE VK_LOADER_LAYERS_ALLOW VK_INSTANCE_LAYERS; do
    unset_args+=(-u "$v")
done

lt_args=(copyin "--seconds=$seconds" "--bytes=$bytes" "--slots=$slots" "--rate=$rate" "--verify-every=$every"
         "--queue=$queue" "--stop-file=$T/GPU_STOP,$T/GPU1_IN_VM" "--out=$out/copyin.json")
[ -n "$gpu0" ] && lt_args+=("--gpu0=$gpu0")
[ -n "$gpu1" ] && lt_args+=("--gpu1=$gpu1")
cmd=(timeout --signal=TERM "$tmo" env "${unset_args[@]}" "$lt" "${lt_args[@]}")
# <testing-dir>/tools/pair-refuse.sh, when it is there, decides whether a two-GPU step may start now
# (PAIR_STAGE=full; its exit 2 refuses). It gets linktest's arguments plus --gpus=gpu0,gpu1: the copy
# always uses both GPUs, and without that word its arguments need not name the second GPU at all.
pair_refusal() {
    [ -x "$T/tools/pair-refuse.sh" ] || return 0
    PAIR_STAGE=full "$T/tools/pair-refuse.sh" "${lt_args[@]}" --gpus=gpu0,gpu1 2>&1
}
cmd_text=$(printf ' %q' "${cmd[@]}")
cmd_text=${cmd_text# }
lt_sha=
[ -f "$lt" ] && lt_sha=$(sha256sum "$lt" 2>/dev/null | cut -d' ' -f1)

if [ "$dry" = 1 ]; then
    echo "# run-copyin (dry run: nothing is started or written)"
    echo "run folder: $out"
    echo "testing dir: $T"
    echo "preconditions: $T/IDLE_PAIR_READY a two-GPU flag of this boot within its max_age_s, $T/GPU_STOP absent, $T/GPU1_IN_VM and $T/GPU1_VM_ONLY absent, two GPUs on the nvidia driver"
    if [ -e "$T/GPU_STOP" ]; then echo "now: $T/GPU_STOP exists: a real run would be refused"; fi
    why=$(no_gpu1)
    if [ -n "$why" ]; then echo "now: $why: a real run would be refused"; fi
    why=$(pair_flag_why)
    if [ -n "$why" ]; then echo "now: $why: a real run would be refused"; fi
    if [ -x "$T/tools/pair-refuse.sh" ]; then
        echo "refusal script: $T/tools/pair-refuse.sh (PAIR_STAGE=full), linktest's arguments plus --gpus=gpu0,gpu1"
        pr=$(pair_refusal) || echo "now: $T/tools/pair-refuse.sh: $pr: a real run would be refused"
    else
        echo "refusal script: (none)"
    fi
    echo "guard env: GPUS=${GPUS-<unset>} PORTS=${PORTS-<unset>} MAX_COR=${MAX_COR-<unset>} GUARD_NVML=${GUARD_NVML-<unset>} GUARD_NVML_GAP=${GUARD_NVML_GAP-<unset>}"
    echo "linktest: $lt sha256 ${lt_sha:-(no file)}"
    echo "guard pre: $T/tools/gpu-guard.sh pre $out (printed text also -> $out/guard.txt)"
    echo "guard watch: $T/tools/gpu-guard.sh watch $out <the run's pid> beside the run (a game: guard.invalid, one TERM to the run)"
    echo "linktest env removed: ${unset_args[*]}"
    printf 'command:'; printf ' %q' "${cmd[@]}"; echo
    echo "after the timeout's TERM: wait $grace s, then STOP with PIDs and /proc/<pid>/stat, no further signal"
    echo "guard post: $T/tools/gpu-guard.sh post $out (rc >= 3: STOP in $out with its STOP lines)"
    echo "run.log: commit linktest_sha256 start_utc command guard_pre rc timed_out copyin_ok guard_watch guard end_utc"
    exit 0
fi

why=$(pair_flag_why)
[ -z "$why" ] || die "refused: $why"
[ ! -e "$T/GPU_STOP" ] || die "refused: $T/GPU_STOP exists"
why=$(no_gpu1)
[ -z "$why" ] || die "refused: $why"
pr=$(pair_refusal) || die "refused by $T/tools/pair-refuse.sh (PAIR_STAGE=full): $pr"
[ -x "$lt" ] || die "linktest not executable: $lt"
[ -x "$T/tools/gpu-guard.sh" ] || die "guard not executable: $T/tools/gpu-guard.sh"
mkdir -p "$out" || die "cannot make $out"
cd "$out" || die "cannot enter $out"
log=$out/run.log
{
    echo "commit=$(git -C "$(dirname "$0")" rev-parse HEAD 2>/dev/null || echo unknown)"
    echo "linktest_sha256=${lt_sha:-none}"
    echo "start_utc=$(utc_now)"
    echo "command: $cmd_text"
} >>"$log"

echo "== guard pre $(utc_now)" >>"$out/guard.txt"
"$T/tools/gpu-guard.sh" pre "$out" 2>&1 | tee -a "$out/guard.txt"
pre=${PIPESTATUS[0]}
echo "== guard pre rc=$pre" >>"$out/guard.txt"
echo "guard_pre=$pre" >>"$log"
if [ "$pre" != 0 ]; then
    echo "STOP: guard pre rc=$pre" >"$out/STOP"
    echo "end_utc=$(utc_now)" >>"$log"
    exit 1
fi
# a stop file may have appeared while the guard looked
for f in "$T/GPU_STOP" "$T/GPU1_IN_VM"; do
    if [ -e "$f" ]; then
        echo "STOP: $f appeared before the start" >"$out/STOP"
        echo "end_utc=$(utc_now)" >>"$log"
        exit 1
    fi
done

"${cmd[@]}" >>"$out/copyin.log" 2>&1 &
tpid=$!
# the guard's game watch beside the run: a game that starts sends the run one TERM (through
# timeout, to linktest) and leaves guard.invalid in the run folder; not a GPU fault
echo "== guard watch $(utc_now)" >>"$out/guard.txt"
"$T/tools/gpu-guard.sh" watch "$out" "$tpid" >>"$out/guard.txt" 2>&1 &
gwpid=$!
deadline=$(( $(date +%s) + tmo + grace ))
while [ -d "/proc/$tpid" ] && [ "$(date +%s)" -lt "$deadline" ]; do sleep 1; done
if [ -d "/proc/$tpid" ]; then
    {
        echo "STOP: linktest did not end $grace s after the timeout's TERM; no further signal sent"
        descend() { echo "$1"; for c in $(cat "/proc/$1/task/"*/children 2>/dev/null); do descend "$c"; done; }
        for p in $(descend "$tpid"); do echo "pid $p: $(cat "/proc/$p/stat" 2>/dev/null)"; done
    } >"$out/STOP"
    echo "rc=hung" >>"$log"
    echo "timed_out=TERM sent after $tmo s" >>"$log"
    rc=99
    kill -TERM "$gwpid" 2>/dev/null   # our own game watch (it would wait for the hung run), never the run
    wait "$gwpid" 2>/dev/null
    gwatch=ended
else
    wait "$tpid"
    rc=$?
    echo "rc=$rc" >>"$log"
    if [ "$rc" = 124 ]; then echo "timed_out=TERM sent after $tmo s" >>"$log"; else echo "timed_out=no" >>"$log"; fi
    ok=none
    if [ -f "$out/copyin.json" ]; then
        if grep -q '"ok": true' "$out/copyin.json"; then ok=true; elif grep -q '"ok": false' "$out/copyin.json"; then ok=false; fi
    fi
    echo "copyin_ok=$ok" >>"$log"
    wait "$gwpid"   # it ends within its poll time once the run has ended
    gwatch=$?
fi
echo "== guard watch rc=$gwatch" >>"$out/guard.txt"
echo "guard_watch=$gwatch" >>"$log"

echo "== guard post $(utc_now)" >>"$out/guard.txt"
"$T/tools/gpu-guard.sh" post "$out" 2>&1 | tee -a "$out/guard.txt"
post=${PIPESTATUS[0]}
echo "== guard post rc=$post" >>"$out/guard.txt"
echo "guard=$post" >>"$log"
if [ "$post" -ge 3 ] 2>/dev/null; then
    {
        echo "STOP: guard post rc=$post"
        sed -n '/^== guard post /,$p' "$out/guard.txt" | grep -a '^STOP' || true
    } >>"$out/STOP"
fi
if [ -e "$out/guard.invalid" ]; then
    invalid=$(head -n 1 "$out/guard.invalid")
    echo "invalid=${invalid:-yes}" >>"$log"
fi
echo "end_utc=$(utc_now)" >>"$log"
[ "$rc" = 0 ] && [ "$post" = 0 ] && [ "$gwatch" = 0 ] && [ ! -e "$out/guard.invalid" ] && exit 0
exit 1
