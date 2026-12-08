#!/usr/bin/env bash
# Open2GPU: one stage of the layer bring-up: the layer probe, inside a
# headless gamescope (--surface=xcb, real GPUs) or on its own (--surface=
# headless, the test driver only). SPDX-License-Identifier: MIT
#
# usage: run-stage.sh --stage=S0|S1|S2|S3 --testing-dir=<dir> --probe=<o2g_layer_probe>
#                     --layer-dir=<manifest folder> --out=<run folder> [options] [--dry-run]
#   --surface=headless|xcb   default headless: the probe on its own, no gamescope (the probe
#                            refuses a real driver on a headless surface, so this is for the
#                            test driver); xcb: the probe inside a headless gamescope (real GPUs)
#   --gamescope=<binary>     default: gamescope from PATH (--surface=xcb only)
#   --frames=600 --width=1280 --height=720 --refresh=60 --timeout=120 --pci=0000:01:00.0
#   --watch-port=<PCI address of the port ABOVE GPU1>   side watch of its link, once a second
#   --real-ok-file=<file>    S2/S3: the layer's real-twin OK file (default <testing-dir>/LAYER_REAL_OK)
#   --commit=<hash>          run.log's commit= (default: git of this script); the probe's and the
#                            layer's own commits are read from their files (below)
#   --dry-run                print every environment variable and command, run nothing, write nothing
#
# What the run folder records (it survives copying: no file times are needed):
# - run.log: stage=, commit=, probe_commit=, probe_sha256=, layer_commit=,
#   layer_sha256=, surface=, gamescope_version=, start_utc=, command:,
#   guard_pre=, rc=, timed_out=, probe_rc=, probe_exit=, probe_stop=, guard_watch=, guard=, invalid=,
#   end_utc=.
#   rc is the command's (timeout's) exit status: 124 when the timeout sent
#   its TERM. probe_rc and probe_exit are the probe's own exit, from its
#   layer_probe.json (written in this run), "none" without one (timeout's
#   status hides the probe's then). After a timeout, a probe whose exit is
#   "stopped by signal" ended on our TERM: probe_stop=stopped by TERM.
# - guard.txt: everything the guard printed (pre and post), as on the console.
# - STOP: written when the guard refuses the start (pre), when the guard's
#   post check returns 3 or more (its STOP lines follow), or when the probe
#   hangs. Only in the run folder: <testing-dir>/GPU_STOP is never written.
# - stage.json (format o2g-run-stage, version 1): the same, plus the
#   arguments and the UTC times (with Unix milliseconds) of the stage's start,
#   the probe's start and end, and the stage's end. Written when the stage
#   starts and again when it ends (a stage that stops half-way leaves the
#   first one, its end times null). result: guardPre, rc, timedOut,
#   probeRc, probeExit, signal ("TERM" when the timeout sent it), probeStop,
#   probeEnded, guard.
# The commits come from the files themselves: the layer and the probe keep
# "o2g-source-commit=<commit>" as one string (layer/src/source_commit.h), so
# the commit is that of the build being run, not of a source tree that may
# have moved on. A file built before the stamp gives "none"; a build from a
# changed tree ends in "-dirty". sha256 is of the file as run (the layer's
# library: the one its manifest in --layer-dir names).
#
# Stages (bring-up plan): S0 --afr=off (no layer), S1 --afr=pass, S2 --afr=hooks --no-timeline,
# S3 --afr=hooks.
#
# Rules this script keeps:
# - The layer's environment reaches the probe only. gamescope (xcb) is started with
#   none of OPEN2GPU_*, DISABLE_OPEN2GPU_AFR, VK_ADD_IMPLICIT_LAYER_PATH,
#   VK_LOADER_LAYERS_*, O2G_PROBE_*, O2G_LAYER_*: the script refuses if the
#   caller has any of them, and removes them from gamescope's environment
#   anyway. The probe sets the layer's variables for its own process (--afr,
#   --layer-dir); the probe's real-driver switches (O2G_PROBE_REAL,
#   O2G_PROBE_STOP_FILE) and the layer's real-twin switches go on the probe's
#   command line after gamescope's "--", through env(1).
# - The layer is not installed where the loader finds implicit layers by
#   itself (that would load it into gamescope); refused if it is.
# - timeout fires once, with TERM (no -k, no KILL, no later signal). GNU
#   timeout sends that TERM to the probe and to its own process group, so the
#   probe may see it twice at the same moment. If the probe is still there
#   30 s after that, the script writes STOP with the PIDs and
#   their /proc/<pid>/stat and sends nothing more.
# - The guard's game watch (gpu-guard.sh watch <run folder> <pid>) runs beside
#   the run: if a game starts, it writes guard.invalid in the run folder and
#   sends the run one TERM (timeout passes it to the probe); run.log gets
#   guard_watch= (0, 3 for a game, "ended" when the probe hung) and the exit
#   is 1. Should the probe still run when the timeout fires, timeout sends
#   its own TERM too.
# - The side watch (--watch-port) runs until the guard's post check has
#   returned (it looks again 2 s and 10 s after the run), so the log shows how
#   long the port stays awake after the probe.
# - Nothing starts while <testing-dir>/GPU_STOP exists or without a valid
#   single-GPU idle flag: <testing-dir>/tools/idle-flag.sh check (exit 0)
#   when that tool is there, else <testing-dir>/IDLE_GPU0_READY must exist
#   (the old two-GPU IDLE_PAIR_READY does not count). S2 and S3 (the twin
#   is on GPU1) also need the two-GPU idle flag <testing-dir>/IDLE_PAIR_READY
#   of this boot: not the single-GPU flag's copy (kind=single-gpu-idle), its
#   boot_id this boot's, no older than its max_age_s (default 3600). The guard
#   (<testing-dir>/tools/gpu-guard.sh) runs before and after, with the
#   caller's GPUS/PORTS/MAX_COR/GUARD_NVML.
# - A run the guard marks invalid (guard.invalid in the run folder: a game,
#   or the VM flag changing during a performance run) ends with exit 1 and
#   run.log invalid=<its first line>.
# - The second GPU (default 0000:07:00.0, $G1ADDR) is not usable while
#   <testing-dir>/GPU1_IN_VM exists (handed to a virtual machine), while
#   <testing-dir>/GPU1_VM_ONLY exists (kept for one), or when fewer than two
#   GPUs are bound to the nvidia driver (the names in $DRVDIR, default
#   /sys/bus/pci/drivers/nvidia: a folder listing, no GPU file is opened).
#   Then S2 and S3 (a twin on the second GPU), --watch-port (the port above
#   it) and --pci=<the second GPU> are refused: exit 2, nothing started, no
#   run folder. S0 and S1 run on one GPU, also while GPU1_IN_VM exists (the
#   guard records that a virtual machine was running).
# - A refusal script in <testing-dir>/tools, when it is there, is asked
#   first (RUN_KIND=correctness, this script's arguments and the probe's
#   flags); its exit 2 refuses the stage the same way. S2 and S3 (two GPUs)
#   ask pair-refuse.sh (PAIR_STAGE=full); S0 and S1 aimed at the second GPU
#   (--pci=<it>: the first light step on GPU1 alone) ask pair-refuse.sh with
#   PAIR_STAGE=touch; every other stage asks single-gpu-refuse.sh, the gate
#   of the GPU0-only series. Without pair-refuse.sh, single-gpu-refuse.sh
#   decides for every stage (so GPU1 stays refused).
# The runner holds the GPU slot; this script does not take it.
set -u

die() { echo "run-stage: $*" >&2; exit 2; }

G1ADDR=${G1ADDR:-0000:07:00.0}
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
    [ "$n" -ge 2 ] || echo "one GPU only: $n bound to the nvidia driver (${DRVDIR:-/sys/bus/pci/drivers/nvidia})"
}
# The refusal script for this stage and its PAIR_STAGE (see the header): sets
# refuse_tool (empty: none there) and refuse_stage (empty: not pair-refuse.sh).
pick_refusal() {
    refuse_tool= refuse_stage=
    if [ -x "$T/tools/pair-refuse.sh" ]; then
        case $stage in
            S2|S3) refuse_tool=$T/tools/pair-refuse.sh refuse_stage=full; return ;;
            *) [ "$pci" != "$G1ADDR" ] || { refuse_tool=$T/tools/pair-refuse.sh refuse_stage=touch; return; } ;;
        esac
    fi
    [ ! -x "$T/tools/single-gpu-refuse.sh" ] || refuse_tool=$T/tools/single-gpu-refuse.sh
}
# Ask it: prints its words and returns its exit code (0 when there is none).
ask_refusal() {
    pick_refusal
    [ -n "$refuse_tool" ] || return 0
    if [ -n "$refuse_stage" ]; then
        RUN_KIND=correctness PAIR_STAGE=$refuse_stage "$refuse_tool" "${all_args[@]}" "${flags[@]}" "--pci=$pci" 2>&1
    else
        RUN_KIND=correctness "$refuse_tool" "${all_args[@]}" "${flags[@]}" "--pci=$pci" 2>&1
    fi
}
# What a stage would be refused for on one GPU ("" when nothing).
single_gpu_refusal() {
    local why
    why=$(no_gpu1)
    [ -n "$why" ] || return 0
    case $stage in S2|S3) echo "$stage needs two GPUs (its twin is on the second): $why"; return ;; esac
    [ -z "$watchport" ] || { echo "--watch-port watches the port above the second GPU: $why"; return; }
    [ "$pci" != "$G1ADDR" ] || { echo "--pci=$pci is the second GPU: $why"; return; }
}

# The commit a build was made from, read from the file (never run).
commit_in() {
    local c
    c=$(grep -a -o -m 1 'o2g-source-commit=[0-9A-Za-z-]\{4,80\}' "$1" 2>/dev/null | head -n 1)
    [ -n "$c" ] && echo "${c#o2g-source-commit=}" || echo none
}
sha256_of() { sha256sum "$1" 2>/dev/null | cut -d' ' -f1; }
utc_now() { date -u +%Y-%m-%dT%H:%M:%S.%3NZ; }
unix_ms() { date +%s%3N; }
# A JSON string (control characters other than tab, newline and CR dropped).
jstr() {
    local s=$1
    s=${s//\\/\\\\}
    s=${s//\"/\\\"}
    s=${s//$'\n'/\\n}
    s=${s//$'\r'/\\r}
    s=${s//$'\t'/\\t}
    s=$(printf '%s' "$s" | tr -d '\000-\010\013\014\016-\037')
    printf '"%s"' "$s"
}
jstr_or_null() { if [ -n "$1" ]; then jstr "$1"; else printf null; fi; }
jnum_or_null() { case $1 in ''|*[!0-9]*) printf null ;; *) printf '%s' "$1" ;; esac; }

all_args=("$@")
stage= T= probe= layerdir= out= gamescope=gamescope frames=600 width=1280 height=720 refresh=60
tmo=120 pci=0000:01:00.0 watchport= okfile= commit= dry=0 surface=headless
for a in "$@"; do
    case $a in
        --stage=*) stage=${a#*=} ;;
        --testing-dir=*) T=${a#*=} ;;
        --probe=*) probe=${a#*=} ;;
        --layer-dir=*) layerdir=${a#*=} ;;
        --out=*) out=${a#*=} ;;
        --gamescope=*) gamescope=${a#*=} ;;
        --surface=*) surface=${a#*=} ;;
        --frames=*) frames=${a#*=} ;;
        --width=*) width=${a#*=} ;;
        --height=*) height=${a#*=} ;;
        --refresh=*) refresh=${a#*=} ;;
        --timeout=*) tmo=${a#*=} ;;
        --pci=*) pci=${a#*=} ;;
        --watch-port=*) watchport=${a#*=} ;;
        --real-ok-file=*) okfile=${a#*=} ;;
        --commit=*) commit=${a#*=} ;;
        --dry-run) dry=1 ;;
        *) die "unknown argument: $a" ;;
    esac
done

isnum() { case $1 in ''|*[!0-9]*) return 1 ;; esac; }
[ -n "$T" ] && [ -n "$probe" ] && [ -n "$out" ] || die "--testing-dir, --probe and --out are required"
case $T in /*) ;; *) die "--testing-dir must be an absolute path" ;; esac
case $out in /*) ;; *) die "--out must be an absolute path" ;; esac
for n in "$frames" "$width" "$height" "$refresh" "$tmo"; do isnum "$n" || die "not a number: $n"; done
[ "$tmo" -ge 10 ] || die "--timeout below 10 s"
# O2G_STAGE_GRACE_S shortens the 30 s wait after the timeout's TERM for this
# script's own test; it never adds a signal. O2G_STAGE_SYSFS points the side
# watch at a stand-in PCI device folder (this script's test; default the real one).
grace=${O2G_STAGE_GRACE_S:-30}
sysfs=${O2G_STAGE_SYSFS:-/sys/bus/pci/devices}
isnum "$grace" && [ "$grace" -ge 1 ] || die "O2G_STAGE_GRACE_S must be a number >= 1"
case $surface in headless|xcb) ;; *) die "--surface must be headless or xcb" ;; esac
case $pci in [0-9a-f][0-9a-f][0-9a-f][0-9a-f]:[0-9a-f][0-9a-f]:[0-9a-f][0-9a-f].[0-7]) ;;
    *) die "--pci is not a PCI address: $pci" ;; esac
if [ -n "$watchport" ]; then
    case $watchport in [0-9a-f][0-9a-f][0-9a-f][0-9a-f]:[0-9a-f][0-9a-f]:[0-9a-f][0-9a-f].[0-7]) ;;
        *) die "--watch-port is not a PCI address: $watchport" ;; esac
fi

case $stage in
    S0) flags=(--afr=off) ;;
    S1) flags=(--afr=pass) ;;
    S2) flags=(--afr=hooks --no-timeline) ;;
    S3) flags=(--afr=hooks) ;;
    *) die "--stage must be S0, S1, S2 or S3" ;;
esac
if [ "$stage" != S0 ]; then
    [ -n "$layerdir" ] || die "$stage needs --layer-dir"
    flags+=("--layer-dir=$layerdir")
fi

# The variables that must never reach gamescope (the layer's, the loader's
# layer switches, the probe's and the layer's real-GPU switches).
layer_vars() {
    env | sed -n 's/^\(OPEN2GPU_[A-Za-z0-9_]*\|DISABLE_OPEN2GPU_AFR\|VK_ADD_IMPLICIT_LAYER_PATH\|VK_IMPLICIT_LAYER_PATH\|VK_LOADER_LAYERS_[A-Za-z0-9_]*\|VK_INSTANCE_LAYERS\|O2G_PROBE_[A-Za-z0-9_]*\|O2G_LAYER_[A-Za-z0-9_]*\)=.*/\1/p'
}
inherited=$(layer_vars | tr '\n' ' ')
[ -z "$inherited" ] || die "refused: the caller's environment has $inherited(gamescope would get them; unset them first)"

# An installed copy of the layer's manifest would load into gamescope itself.
implicit_dirs=${O2G_IMPLICIT_LAYER_DIRS:-/usr/share/vulkan/implicit_layer.d /usr/local/share/vulkan/implicit_layer.d /etc/vulkan/implicit_layer.d ${XDG_DATA_HOME:-$HOME/.local/share}/vulkan/implicit_layer.d}
for d in $implicit_dirs; do
    for m in "$d"/*.json; do
        [ -f "$m" ] || continue
        if grep -q 'VK_LAYER_OPEN2GPU_afr' "$m" 2>/dev/null; then die "refused: the layer is installed as an implicit layer ($m)"; fi
    done
done

[ -n "$okfile" ] || okfile=$T/LAYER_REAL_OK
probe_env=(O2G_PROBE_REAL=1 "O2G_PROBE_STOP_FILE=$T/GPU_STOP")
case $stage in
    S2|S3) probe_env+=("O2G_LAYER_REAL_OK_FILE=$okfile" "O2G_LAYER_STOP_FILE=$T/GPU_STOP") ;;
esac
unset_args=()
for v in OPEN2GPU_AFR OPEN2GPU_AFR_TEST_HOOKS DISABLE_OPEN2GPU_AFR VK_ADD_IMPLICIT_LAYER_PATH VK_IMPLICIT_LAYER_PATH \
         VK_LOADER_LAYERS_ENABLE VK_LOADER_LAYERS_DISABLE VK_LOADER_LAYERS_ALLOW VK_INSTANCE_LAYERS \
         O2G_PROBE_REAL O2G_PROBE_STOP_FILE O2G_LAYER_REAL_OK_FILE O2G_LAYER_STOP_FILE; do
    unset_args+=(-u "$v")
done
probe_cmd=("$probe" "${flags[@]}" "--frames=$frames" "--width=$width" "--height=$height" "--pci=$pci"
           "--surface=$surface" "--out=$out")
if [ "$surface" = xcb ]; then
    cmd=(timeout --signal=TERM "$tmo" env "${unset_args[@]}" "$gamescope" --backend headless -w "$width" -h "$height"
         -r "$refresh" -- env "${probe_env[@]}" "${probe_cmd[@]}")
else  # no gamescope: the probe's switches the same way, the layer's variables removed the same way
    cmd=(timeout --signal=TERM "$tmo" env "${unset_args[@]}" "${probe_env[@]}" "${probe_cmd[@]}")
fi
cmd_text=$(printf ' %q' "${cmd[@]}")
cmd_text=${cmd_text# }

# What is run: the probe's and the layer's commits and hashes, from the files.
probe_commit=none probe_sha=
if [ -f "$probe" ]; then probe_commit=$(commit_in "$probe"); probe_sha=$(sha256_of "$probe"); fi
layer_manifest= layer_lib= layer_commit=n/a layer_sha=
if [ "$stage" != S0 ]; then
    layer_commit=none
    for m in "$layerdir"/*.json; do
        if [ -f "$m" ] && grep -q 'VK_LAYER_OPEN2GPU_afr' "$m" 2>/dev/null; then layer_manifest=$m; break; fi
    done
    if [ -n "$layer_manifest" ]; then
        lp=$(sed -n 's/.*"library_path"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "$layer_manifest" | head -n 1)
        case $lp in
            /*) layer_lib=$lp ;;
            */*) layer_lib=$(dirname "$layer_manifest")/${lp#./} ;;
            *) layer_lib= ;;  # a bare name: the loader's library search picks the file
        esac
    fi
    if [ -n "$layer_lib" ] && [ -f "$layer_lib" ]; then layer_commit=$(commit_in "$layer_lib"); layer_sha=$(sha256_of "$layer_lib"); fi
fi

# stage.json: written at the stage's start and again at its end (atomically).
gs_version= stage_start_utc= stage_start_ms= probe_start_utc= probe_start_ms= probe_end_utc= probe_end_ms=
stage_end_utc= stage_end_ms= pre= rc_s= probe_ended= post= timed_out= probe_rc= probe_exit= probe_stop=
write_stage_json() {
    local f=$out/stage.json layer=null rcj ended=null
    if [ "$stage" != S0 ]; then
        layer="{\"manifest\":$(jstr_or_null "$layer_manifest"),\"library\":$(jstr_or_null "$layer_lib"),"
        layer+="\"commit\":$(jstr "$layer_commit"),\"sha256\":$(jstr_or_null "$layer_sha")}"
    fi
    case $rc_s in '') rcj=null ;; *[!0-9]*) rcj=$(jstr "$rc_s") ;; *) rcj=$rc_s ;; esac
    case $probe_ended in true|false) ended=$probe_ended ;; esac
    {
        printf '{"format":"o2g-run-stage","version":1,"stage":%s,' "$(jstr "$stage")"
        printf '"args":{"frames":%s,"width":%s,"height":%s,"refresh":%s,"timeoutS":%s,"graceS":%s,"pci":%s,"watchPort":%s,' \
            "$frames" "$width" "$height" "$refresh" "$tmo" "$grace" "$(jstr "$pci")" "$(jstr_or_null "$watchport")"
        printf '"surface":%s},' "$(jstr "$surface")"
        printf '"commit":%s,"probe":{"path":%s,"commit":%s,"sha256":%s},"layer":%s,' "$(jstr "$commit")" \
            "$(jstr "$probe")" "$(jstr "$probe_commit")" "$(jstr_or_null "$probe_sha")" "$layer"
        printf '"gamescopeVersion":%s,"command":%s,' "$(jstr_or_null "$gs_version")" "$(jstr "$cmd_text")"
        printf '"times":{"stageStartUtc":%s,"stageStartUnixMs":%s,"probeStartUtc":%s,"probeStartUnixMs":%s,' \
            "$(jstr_or_null "$stage_start_utc")" "$(jnum_or_null "$stage_start_ms")" \
            "$(jstr_or_null "$probe_start_utc")" "$(jnum_or_null "$probe_start_ms")"
        printf '"probeEndUtc":%s,"probeEndUnixMs":%s,"stageEndUtc":%s,"stageEndUnixMs":%s},' \
            "$(jstr_or_null "$probe_end_utc")" "$(jnum_or_null "$probe_end_ms")" \
            "$(jstr_or_null "$stage_end_utc")" "$(jnum_or_null "$stage_end_ms")"
        local tj=null sig=null
        case $timed_out in true) tj=true sig='"TERM"' ;; false) tj=false ;; esac
        printf '"result":{"guardPre":%s,"rc":%s,"timedOut":%s,"probeRc":%s,"probeExit":%s,"signal":%s,' \
            "$(jnum_or_null "$pre")" "$rcj" "$tj" "$(jnum_or_null "$probe_rc")" "$(jstr_or_null "$probe_exit")" "$sig"
        printf '"probeStop":%s,"probeEnded":%s,"guard":%s}}\n' "$(jstr_or_null "$probe_stop")" "$ended" \
            "$(jnum_or_null "$post")"
    } >"$f.tmp" && mv -f "$f.tmp" "$f"
}
end_stage() {  # the stage's end: time, run.log, stage.json
    stage_end_utc=$(utc_now)
    stage_end_ms=$(unix_ms)
    echo "end_utc=$stage_end_utc" >>"$log"
    write_stage_json
}

if [ "$dry" = 1 ]; then
    echo "# run-stage $stage (dry run: nothing is started or written)"
    echo "run folder: $out"
    echo "testing dir: $T"
    echo "preconditions: $T/GPU_STOP absent; idle flag: $T/tools/idle-flag.sh check (else $T/IDLE_GPU0_READY exists; IDLE_PAIR_READY does not count)"
    case $stage in S2|S3)
        echo "two-GPU idle flag ($stage): $T/IDLE_PAIR_READY a two-GPU flag of this boot within its max_age_s"
        why=$(pair_flag_why); [ -z "$why" ] || echo "now: $stage: $why: a real run would be refused" ;;
    esac
    echo "second GPU ($G1ADDR): $(why=$(no_gpu1); echo "${why:-usable (two GPUs on the nvidia driver, no GPU1_IN_VM or GPU1_VM_ONLY)}")"
    why=$(single_gpu_refusal)
    [ -z "$why" ] || echo "now: $why: a real run would be refused"
    pick_refusal
    echo "refusal script: ${refuse_tool:-(none)}${refuse_stage:+ (PAIR_STAGE=$refuse_stage)}"
    sg=$(ask_refusal) || echo "now: $refuse_tool: $sg: a real run would be refused"
    echo "guard env: GPUS=${GPUS-<unset>} PORTS=${PORTS-<unset>} MAX_COR=${MAX_COR-<unset>} GUARD_NVML=${GUARD_NVML-<unset>} GUARD_NVML_GAP=${GUARD_NVML_GAP-<unset>}"
    echo "probe: $probe commit $probe_commit sha256 ${probe_sha:-(no file)}"
    if [ "$stage" = S0 ]; then
        echo "layer: none (S0)"
    else
        echo "layer: manifest ${layer_manifest:-(none in $layerdir)} library ${layer_lib:-(not resolved)} commit $layer_commit sha256 ${layer_sha:-(no file)}"
    fi
    echo "run.log: stage commit probe_commit probe_sha256 layer_commit layer_sha256 surface gamescope_version start_utc command guard_pre probe_start_utc probe_end_utc rc timed_out probe_rc probe_exit guard_watch guard invalid end_utc"
    if [ "$surface" = xcb ]; then
        echo "surface: xcb, the probe inside a headless gamescope ($gamescope)"
    else
        echo "surface: headless, the probe on its own, no gamescope (test driver only: the probe refuses a real driver here)"
    fi
    echo "stage.json: $out/stage.json, at the start and again at the end (UTC times of the stage's start, the probe's start and end, the stage's end)"
    echo "guard pre: $T/tools/gpu-guard.sh pre $out (printed text also -> $out/guard.txt)"
    echo "guard watch: $T/tools/gpu-guard.sh watch $out <the run's pid> beside the run (a game: guard.invalid, one TERM to the run)"
    [ -n "$watchport" ] && echo "side watch: once a second $sysfs/$watchport/current_link_speed and current_link_width -> $out/side-watch.log; journalctl -k -f -> $out/journal.log; until guard post has returned"
    if [ "$surface" = xcb ]; then
        echo "gamescope env removed: ${unset_args[*]}"
        echo "gamescope env added: (none)"
    else
        echo "probe env removed: ${unset_args[*]}"
    fi
    echo "probe env added: ${probe_env[*]}"
    echo "probe sets for itself: --afr/--layer-dir -> OPEN2GPU_AFR, OPEN2GPU_AFR_TEST_HOOKS, VK_ADD_IMPLICIT_LAYER_PATH, VK_LOADER_LAYERS_*"
    printf 'command:'; printf ' %q' "${cmd[@]}"; echo
    echo "after the timeout's TERM: wait $grace s, then STOP with PIDs and /proc/<pid>/stat, no further signal"
    echo "timeout: rc=124 in run.log, timed_out=TERM, and the probe's own exit (probe_rc, probe_exit) from $out/layer_probe.json"
    echo "guard post: $T/tools/gpu-guard.sh post $out (printed text also -> $out/guard.txt; rc >= 3: STOP in $out with its STOP lines)"
    exit 0
fi

[ ! -e "$T/GPU_STOP" ] || die "refused: $T/GPU_STOP exists"
why=$(single_gpu_refusal)
[ -z "$why" ] || die "refused: $why"
pick_refusal   # (ask_refusal runs in a subshell: the names for the message come from here)
sg=$(ask_refusal) || die "refused by $refuse_tool${refuse_stage:+ (PAIR_STAGE=$refuse_stage)}: $sg"
# the single-GPU idle flag (reads files and /proc only)
if [ -x "$T/tools/idle-flag.sh" ]; then
    idle=$("$T/tools/idle-flag.sh" check 2>&1) || die "refused: $T/tools/idle-flag.sh check: $idle"
else
    [ -e "$T/IDLE_GPU0_READY" ] || die "refused: $T/IDLE_GPU0_READY does not exist (IDLE_PAIR_READY does not count)"
fi
case $stage in
    S2|S3) [ -f "$okfile" ] || die "refused: $stage needs the real-twin OK file $okfile"
           why=$(pair_flag_why)   # its twin is on GPU1: both GPUs idle in this boot, not GPU0 alone
           [ -z "$why" ] || die "refused: $stage needs the two-GPU idle flag: $why" ;;
esac
if [ "$surface" = xcb ]; then command -v "$gamescope" >/dev/null || die "gamescope not found: $gamescope"; fi
[ -x "$probe" ] || die "probe not executable: $probe"
mkdir -p "$out" || die "cannot make $out"
cd "$out" || die "cannot enter $out"
log=$out/run.log
stage_start_utc=$(utc_now)
stage_start_ms=$(unix_ms)
[ -n "$commit" ] || commit=$(git -C "$(dirname "$0")" rev-parse HEAD 2>/dev/null || echo unknown)
if [ "$surface" = xcb ]; then gs_version=$("$gamescope" --version 2>&1 | head -n 1); else gs_version="none (headless)"; fi
write_stage_json
{
    echo "stage=$stage"
    echo "commit=$commit"
    echo "probe_commit=$probe_commit"
    echo "probe_sha256=${probe_sha:-none}"
    echo "layer_commit=$layer_commit"
    echo "layer_sha256=${layer_sha:-none}"
    echo "surface=$surface"
    echo "gamescope_version=$gs_version"
    echo "start_utc=$stage_start_utc"
    echo "command: $cmd_text"
} >>"$log"

# the guard's text goes to the console and to guard.txt
echo "== guard pre $(utc_now)" >>"$out/guard.txt"
"$T/tools/gpu-guard.sh" pre "$out" 2>&1 | tee -a "$out/guard.txt"
pre=${PIPESTATUS[0]}
echo "== guard pre rc=$pre" >>"$out/guard.txt"
echo "guard_pre=$pre" >>"$log"
if [ "$pre" != 0 ]; then
    echo "STOP: guard pre rc=$pre" >"$out/STOP"
    rc_s="not started"
    end_stage
    exit 1
fi

watch_pids=()
if [ -n "$watchport" ]; then
    ( while :; do
          printf '%s %s %s\n' "$(date +%s.%N)" "$(cat "$sysfs/$watchport/current_link_speed" 2>/dev/null)" \
              "$(cat "$sysfs/$watchport/current_link_width" 2>/dev/null)"
          sleep 1
      done ) >>"$out/side-watch.log" 2>&1 &
    watch_pids+=($!)
    if command -v journalctl >/dev/null; then
        journalctl -k -f -o short-monotonic -n 0 >>"$out/journal.log" 2>&1 &
        watch_pids+=($!)
    fi
fi

probe_start_utc=$(utc_now)
probe_start_ms=$(unix_ms)
echo "probe_start_utc=$probe_start_utc" >>"$log"
"${cmd[@]}" >>"$out/probe.log" 2>&1 &
tpid=$!
# the guard's game watch beside the run: a game that starts sends the run one TERM (through
# timeout, to the probe) and leaves guard.invalid in the run folder; not a GPU fault
echo "== guard watch $(utc_now)" >>"$out/guard.txt"
"$T/tools/gpu-guard.sh" watch "$out" "$tpid" >>"$out/guard.txt" 2>&1 &
gwpid=$!
# timeout sends TERM at $tmo s; give the probe 30 s more to end, then report and leave it
deadline=$(( $(date +%s) + tmo + grace ))
while [ -d "/proc/$tpid" ] && [ "$(date +%s)" -lt "$deadline" ]; do sleep 1; done
if [ -d "/proc/$tpid" ]; then
    {
        echo "STOP: the probe did not end $grace s after the timeout's TERM; no further signal sent"
        # timeout, gamescope, the probe and anything below them: /proc reads only
        descend() { echo "$1"; for c in $(cat "/proc/$1/task/"*/children 2>/dev/null); do descend "$c"; done; }
        for p in $(descend "$tpid"); do echo "pid $p: $(cat "/proc/$p/stat" 2>/dev/null)"; done
    } >"$out/STOP"
    echo "rc=hung" >>"$log"
    echo "timed_out=TERM sent after $tmo s" >>"$log"
    rc=99 rc_s=hung probe_ended=false timed_out=true
    kill -TERM "$gwpid" 2>/dev/null   # our own game watch (it would wait for the hung run), never the run
    wait "$gwpid" 2>/dev/null
    gwatch=ended
else
    wait "$tpid"
    rc=$?
    probe_end_utc=$(utc_now)
    probe_end_ms=$(unix_ms)
    echo "probe_end_utc=$probe_end_utc" >>"$log"
    echo "rc=$rc" >>"$log"
    rc_s=$rc probe_ended=true
    # 124: timeout sent its TERM (the command's own status is not kept); the probe's own exit is
    # in its JSON, when it wrote one in this run (not older than the probe's start)
    if [ "$rc" = 124 ]; then timed_out=true; echo "timed_out=TERM sent after $tmo s" >>"$log"; else timed_out=false; fi
    pj=$out/layer_probe.json
    if [ -f "$pj" ] && [ "$(stat -c %Y "$pj" 2>/dev/null || echo 0)" -ge $((probe_start_ms / 1000)) ]; then
        probe_rc=$(grep -a -o '"exitCode":[0-9]*' "$pj" | head -n 1 | cut -d: -f2)
        probe_exit=$(grep -a -o '"exitName":"[^"]*"' "$pj" | head -n 1 | sed 's/^"exitName":"//; s/"$//')
    fi
    echo "probe_rc=${probe_rc:-none}" >>"$log"
    echo "probe_exit=${probe_exit:-none}" >>"$log"
    if [ "$timed_out" = true ] && [ "$probe_exit" = "stopped by signal" ]; then
        probe_stop="stopped by TERM"
        echo "probe_stop=$probe_stop" >>"$log"
    fi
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
# the side watch ran until now: the guard's late looks (+2 s, +10 s) are in it
for p in "${watch_pids[@]}"; do kill -TERM "$p" 2>/dev/null; done   # our own side watch only
if [ "$post" -ge 3 ] 2>/dev/null; then  # the guard says stop: in the run folder, never <testing-dir>/GPU_STOP
    {
        echo "STOP: guard post rc=$post"
        sed -n '/^== guard post /,$p' "$out/guard.txt" | grep -a '^STOP' || true
    } >>"$out/STOP"
fi
invalid=
if [ -e "$out/guard.invalid" ]; then
    invalid=$(head -n 1 "$out/guard.invalid")
    echo "invalid=${invalid:-yes}" >>"$log"
fi
end_stage
[ "$rc" = 0 ] && [ "$post" = 0 ] && [ "$gwatch" = 0 ] && [ ! -e "$out/guard.invalid" ] && exit 0
exit 1
