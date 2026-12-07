#!/usr/bin/env bash
# Open2GPU: one stage of the layer bring-up, the layer probe inside a headless
# gamescope. SPDX-License-Identifier: MIT
#
# usage: run-stage.sh --stage=S0|S1|S2|S3 --testing-dir=<dir> --probe=<o2g_layer_probe>
#                     --layer-dir=<manifest folder> --out=<run folder> [options] [--dry-run]
#   --gamescope=<binary>     default: gamescope from PATH
#   --frames=600 --width=1280 --height=720 --refresh=60 --timeout=120 --pci=0000:01:00.0
#   --watch-port=<PCI address of the port ABOVE GPU1>   side watch of its link, once a second
#   --real-ok-file=<file>    S2/S3: the layer's real-twin OK file (default <testing-dir>/LAYER_REAL_OK)
#   --commit=<hash>          the layer/probe commit for the run folder (default: git of this script)
#   --dry-run                print every environment variable and command, run nothing, write nothing
#
# Stages (bring-up plan): S0 --afr=off (no layer), S1 --afr=pass, S2 --afr=hooks --no-timeline,
# S3 --afr=hooks.
#
# Rules this script keeps:
# - The layer's environment reaches the probe only. gamescope is started with
#   none of OPEN2GPU_*, DISABLE_OPEN2GPU_AFR, VK_ADD_IMPLICIT_LAYER_PATH,
#   VK_LOADER_LAYERS_*, O2G_PROBE_*, O2G_LAYER_*: the script refuses if the
#   caller has any of them, and removes them from gamescope's environment
#   anyway. The probe sets the layer's variables for its own process (--afr,
#   --layer-dir); the probe's real-driver switches (O2G_PROBE_REAL,
#   O2G_PROBE_STOP_FILE) and the layer's real-twin switches go on the probe's
#   command line after gamescope's "--", through env(1).
# - The layer is not installed where the loader finds implicit layers by
#   itself (that would load it into gamescope); refused if it is.
# - timeout sends TERM once (no -k, no KILL, no second signal). If the probe
#   is still there 30 s after that, the script writes STOP with the PIDs and
#   their /proc/<pid>/stat and sends nothing more.
# - Nothing starts while <testing-dir>/GPU_STOP exists or without
#   <testing-dir>/IDLE_PAIR_READY; the guard (<testing-dir>/tools/gpu-guard.sh)
#   runs before and after, with the caller's GPUS/PORTS/MAX_COR/GUARD_NVML.
# The runner holds the GPU slot; this script does not take it.
set -u

die() { echo "run-stage: $*" >&2; exit 2; }

stage= T= probe= layerdir= out= gamescope=gamescope frames=600 width=1280 height=720 refresh=60
tmo=120 pci=0000:01:00.0 watchport= okfile= commit= dry=0
for a in "$@"; do
    case $a in
        --stage=*) stage=${a#*=} ;;
        --testing-dir=*) T=${a#*=} ;;
        --probe=*) probe=${a#*=} ;;
        --layer-dir=*) layerdir=${a#*=} ;;
        --out=*) out=${a#*=} ;;
        --gamescope=*) gamescope=${a#*=} ;;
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
# script's own test; it never adds a signal
grace=${O2G_STAGE_GRACE_S:-30}
isnum "$grace" && [ "$grace" -ge 1 ] || die "O2G_STAGE_GRACE_S must be a number >= 1"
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
probe_cmd=("$probe" "${flags[@]}" "--frames=$frames" "--width=$width" "--height=$height" "--pci=$pci" "--out=$out")
cmd=(timeout --signal=TERM "$tmo" env "${unset_args[@]}" "$gamescope" --backend headless -w "$width" -h "$height"
     -r "$refresh" -- env "${probe_env[@]}" "${probe_cmd[@]}")

if [ "$dry" = 1 ]; then
    echo "# run-stage $stage (dry run: nothing is started or written)"
    echo "run folder: $out"
    echo "testing dir: $T"
    echo "preconditions: $T/IDLE_PAIR_READY exists, $T/GPU_STOP absent"
    echo "guard env: GPUS=${GPUS-<unset>} PORTS=${PORTS-<unset>} MAX_COR=${MAX_COR-<unset>} GUARD_NVML=${GUARD_NVML-<unset>} GUARD_NVML_GAP=${GUARD_NVML_GAP-<unset>}"
    echo "guard pre: $T/tools/gpu-guard.sh pre $out"
    [ -n "$watchport" ] && echo "side watch: once a second /sys/bus/pci/devices/$watchport/current_link_speed and current_link_width -> $out/side-watch.log; journalctl -k -f -> $out/journal.log"
    echo "gamescope env removed: ${unset_args[*]}"
    echo "gamescope env added: (none)"
    echo "probe env added: ${probe_env[*]}"
    echo "probe sets for itself: --afr/--layer-dir -> OPEN2GPU_AFR, OPEN2GPU_AFR_TEST_HOOKS, VK_ADD_IMPLICIT_LAYER_PATH, VK_LOADER_LAYERS_*"
    printf 'command:'; printf ' %q' "${cmd[@]}"; echo
    echo "after the timeout's TERM: wait $grace s, then STOP with PIDs and /proc/<pid>/stat, no further signal"
    echo "guard post: $T/tools/gpu-guard.sh post $out"
    exit 0
fi

[ -e "$T/IDLE_PAIR_READY" ] || die "refused: $T/IDLE_PAIR_READY does not exist"
[ ! -e "$T/GPU_STOP" ] || die "refused: $T/GPU_STOP exists"
case $stage in
    S2|S3) [ -f "$okfile" ] || die "refused: $stage needs the real-twin OK file $okfile" ;;
esac
command -v "$gamescope" >/dev/null || die "gamescope not found: $gamescope"
[ -x "$probe" ] || die "probe not executable: $probe"
mkdir -p "$out" || die "cannot make $out"
cd "$out" || die "cannot enter $out"
log=$out/run.log
{
    echo "stage=$stage"
    [ -n "$commit" ] || commit=$(git -C "$(dirname "$0")" rev-parse HEAD 2>/dev/null || echo unknown)
    echo "commit=$commit"
    echo "gamescope_version=$("$gamescope" --version 2>&1 | head -n 1)"
    printf 'command:'; printf ' %q' "${cmd[@]}"; echo
} >>"$log"

"$T/tools/gpu-guard.sh" pre "$out"
pre=$?
echo "guard_pre=$pre" >>"$log"
[ "$pre" = 0 ] || { echo "STOP: guard pre rc=$pre" >"$out/STOP"; exit 1; }

watch_pids=()
if [ -n "$watchport" ]; then
    ( while :; do
          printf '%s %s %s\n' "$(date +%s.%N)" "$(cat "/sys/bus/pci/devices/$watchport/current_link_speed" 2>/dev/null)" \
              "$(cat "/sys/bus/pci/devices/$watchport/current_link_width" 2>/dev/null)"
          sleep 1
      done ) >>"$out/side-watch.log" 2>&1 &
    watch_pids+=($!)
    if command -v journalctl >/dev/null; then
        journalctl -k -f -o short-monotonic -n 0 >>"$out/journal.log" 2>&1 &
        watch_pids+=($!)
    fi
fi

"${cmd[@]}" >>"$out/probe.log" 2>&1 &
tpid=$!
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
    rc=99
else
    wait "$tpid"
    rc=$?
    echo "rc=$rc" >>"$log"
fi
for p in "${watch_pids[@]}"; do kill -TERM "$p" 2>/dev/null; done   # our own side watch only

"$T/tools/gpu-guard.sh" post "$out"
post=$?
echo "guard=$post" >>"$log"
[ "$rc" = 0 ] && [ "$post" = 0 ] && exit 0
exit 1
