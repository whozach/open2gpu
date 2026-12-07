#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Run the real app window on a private headless Wayland compositor and take screenshots.
# Nothing appears on the real screens: own XDG_RUNTIME_DIR, own session bus, no Xwayland, the real
# WAYLAND_DISPLAY/DISPLAY unset before anything starts, throwaway config/state/data folders.
#
# usage: test/hidden-run.sh <out-dir> [motion|reduced]
#   APP_SEED=<dir>    optional: copied into the private XDG_CONFIG_HOME (profiles, settings)
#   RUN_PROFILE=<id>  optional: start this profile with `open2gpu run` and shoot the Live page mid-run.
#                     This uses the GPUs, so it needs O2G_GPU_GUARD=<guard script> (run before and after
#                     the run; post rc >= 3 fails this script with exit 3), or O2G_GPU_GUARD=none on
#                     purpose.
set -euo pipefail
if [[ -n "${RUN_PROFILE:-}" && -z "${O2G_GPU_GUARD:-}" ]]; then
    echo "RUN_PROFILE uses the GPUs: set O2G_GPU_GUARD=<guard script> (or =none on purpose)" >&2; exit 2
fi
if [[ -n "${RUN_PROFILE:-}" ]]; then
    STOPF=${O2G_GPU_STOP_FILE:-}
    [[ -z $STOPF && $O2G_GPU_GUARD != none ]] && STOPF="$(cd "$(dirname "$O2G_GPU_GUARD")/.." && pwd)/GPU_STOP"
    if [[ -n $STOPF && -e $STOPF ]]; then echo "GPU_STOP is set ($STOPF): no GPU run starts" >&2; exit 3; fi
fi
OUT=${1:?out dir}
MODE=${2:-}
HERE=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$OUT"
RUN=$(mktemp -d /tmp/open2gpu-hidden.XXXXXX)
mkdir -m 700 "$RUN/rt"
mkdir -p "$RUN/config" "$RUN/state" "$RUN/data"
[[ -n "${APP_SEED:-}" ]] && cp -r "$APP_SEED"/. "$RUN/config/"
x11_before=$(ls -li /tmp/.X11-unix 2>/dev/null || true)

cat > "$RUN/sway.cfg" <<CFG
xwayland disable
output HEADLESS-1 mode 1600x1000 position 0 0
default_border none
CFG

inner() {
    set -euo pipefail
    unset WAYLAND_DISPLAY DISPLAY HYPRLAND_INSTANCE_SIGNATURE SWAYSOCK
    export XDG_RUNTIME_DIR="$RUN/rt" XDG_CONFIG_HOME="$RUN/config" XDG_STATE_HOME="$RUN/state" \
           XDG_DATA_HOME="$RUN/data" XDG_CACHE_HOME="$RUN/cache"
    WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_LIBINPUT_NO_DEVICES=1 \
        sway -c "$RUN/sway.cfg" >"$RUN/sway.log" 2>&1 &
    SWAY=$!
    trap 'kill ${APP:-} $SWAY 2>/dev/null || true' EXIT
    for _ in $(seq 50); do ls "$XDG_RUNTIME_DIR"/wayland-* >/dev/null 2>&1 && break; sleep 0.1; done
    export WAYLAND_DISPLAY=$(basename "$(ls "$XDG_RUNTIME_DIR"/wayland-? | head -1)")
    export SWAYSOCK=$(ls "$XDG_RUNTIME_DIR"/sway-ipc.*.sock | head -1)

    # guard: must talk only to the private compositor
    [[ -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" && "$XDG_RUNTIME_DIR" == "$RUN/rt" && -z "${DISPLAY:-}" ]] \
        || { echo "GUARD FAILED: not on the hidden compositor" >&2; exit 3; }
    echo "guard ok: $XDG_RUNTIME_DIR/$WAYLAND_DISPLAY"

    [[ $MODE == reduced ]] && export OPEN2GPU_REDUCED_MOTION=1
    QT_QPA_PLATFORM=wayland "$HERE/open2gpu" >"$RUN/app.log" 2>&1 &
    APP=$!
    for _ in $(seq 60); do swaymsg -t get_tree 2>/dev/null | grep -q '"app_id": "open2gpu"' && break; sleep 0.1; done
    swaymsg -t get_tree | python3 -c '
import json,sys
def walk(n, out):
    if n.get("app_id"): out.append((n["app_id"], n.get("name"), n["rect"]["width"], n["rect"]["height"]))
    for c in n.get("nodes", []) + n.get("floating_nodes", []): walk(c, out)
o=[]; walk(json.load(sys.stdin), o); print("windows:", o)'
    sleep 1.5
    shot() { grim -o HEADLESS-1 "$OUT/$1.png"; }
    page() { QT_QPA_PLATFORM=wayland timeout 5 "$HERE/open2gpu" --page "$1" "${@:2}"; }   # hands over and exits
    shot 00-start
    for p in games live runs settings; do page "$p"; sleep 1.2; shot "page-$p"; done
    # count by /proc/<pid>/stat name only (cmdline reads can hang behind a process stuck in the driver)
    n=0; for f in /proc/[0-9]*/stat; do IFS= read -r l < "$f" 2>/dev/null && [[ $l == *"(open2gpu)"* ]] && n=$((n+1)); done
    echo "app processes: $n (1 = single instance held)"

    if [[ -n "${RUN_PROFILE:-}" ]]; then
        "$HERE/open2gpu" run "$RUN_PROFILE"
        page live
        # mid-run: wait for the first frames (a new private prefix is made first)
        for _ in $(seq 120); do compgen -G "$XDG_STATE_HOME/open2gpu/runs/*/frames.csv" >/dev/null && \
            [[ $(cat "$XDG_STATE_HOME"/open2gpu/runs/*/frames.csv | wc -l) -gt 200 ]] && break; sleep 0.25; done
        shot run-live-mid
        for _ in $(seq 120); do grep -q '"state": "ended"' "$XDG_STATE_HOME"/open2gpu/runs/*/run.json 2>/dev/null && break; sleep 0.5; done
        sleep 1.5; shot run-live-end
        page runs; sleep 1.2; shot run-runs
    fi
    if [[ $MODE == motion || $MODE == reduced ]]; then
        page games; sleep 1.2
        page live
        for f in $(seq -w 0 11); do grim -o HEADLESS-1 -s 0.5 "$OUT/motion-$f.png"; done
    fi
    kill $APP 2>/dev/null || true; wait $APP 2>/dev/null || true
    kill $SWAY 2>/dev/null || true; wait $SWAY 2>/dev/null || true
}
export -f inner
export RUN OUT MODE HERE RUN_PROFILE O2G_GPU_GUARD
unset WAYLAND_DISPLAY DISPLAY HYPRLAND_INSTANCE_SIGNATURE SWAYSOCK XDG_CURRENT_DESKTOP XDG_SESSION_DESKTOP
export XDG_RUNTIME_DIR="$RUN/rt" QT_NO_XDG_DESKTOP_PORTAL=1
dbus-run-session -- bash -c inner
cp "$RUN/app.log" "$OUT/app.log"
# Every socket that existed before (the real displays) must still be there with the same inode.
# New entries can be other programs' gamescope/Xwayland sessions; they are listed, not failed.
x11_after=$(ls -li /tmp/.X11-unix 2>/dev/null || true)
missing=$(comm -23 <(sort <<<"$x11_before") <(sort <<<"$x11_after") | grep -v '^total' || true)
if [[ -z "$missing" ]]; then echo "x11: real sockets unchanged"; else echo "WARNING: x11 sockets missing or changed:" >&2; echo "$missing" >&2; fi
extra=$(comm -13 <(sort <<<"$x11_before") <(sort <<<"$x11_after") | grep -v '^total' || true)
[[ -n "$extra" ]] && echo "x11: new entries (other sessions): $extra"
guard_stop=0
if [[ -n "${RUN_PROFILE:-}" ]]; then
    for d in "$RUN"/state/open2gpu/runs/*/; do
        [[ -f "$d/log.txt" ]] || continue
        mkdir -p "$OUT/run/$(basename "$d")"
        cp "$d"/log.txt "$d"/run.json "$d"/guard.* "$OUT/run/$(basename "$d")/" 2>/dev/null || true
        g=$(sed -n 's/^open2gpu: guard rc=//p' "$d/log.txt" | tail -n1)
        echo "run $(basename "$d"): guard rc=${g:-none}"
        [[ -n "$g" && "$g" -ge 3 ]] && guard_stop=1
    done
fi
rm -rf "$RUN"
echo "screens in $OUT"
if [[ $guard_stop -eq 1 ]]; then echo "GPU guard: STOP all GPU work and report" >&2; exit 3; fi
