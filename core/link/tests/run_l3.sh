#!/usr/bin/env bash
# Open2GPU core/link L3 runs (headless only). SPDX-License-Identifier: MIT
# Usage: core/link/tests/run_l3.sh [build-dir] [out-dir]
# Needs both GPUs free of other timing work. About 8 minutes in total.
# Stops before the next run on: any Xid, any uncorrectable (non-fatal or fatal) AER, nvidia-smi
# failing or a GPU missing, more than 10 correctable AER in the last hour. Other driver lines
# (GEM import, VA space alloc) and single correctable AER are only logged.
# Optional: IDLE_FLAG=<file> marks the run as an idle-pair repeat; if the file is missing before
# a run, that run is not started and the script stops (DISTURBED).
# Required: GPU_GUARD=<path to your own gpu-guard.sh; none ships with Open2GPU>. Every run is wrapped in
# `gpu-guard.sh pre <dir>` / `post <dir>` (guard files kept in $OUT/guard/<run>/):
# pre fails -> the run is not started and the series stops; post exit 2 (correctable AER only)
# is logged and the series continues; post exit >= 3 stops the series.
# Soft edges: >= IDLE_GAP s (default 12) of no GPU work between runs; the test programs ramp
# their load up and down (--ramp-s, --quiet-s) and keep allocations away from the edges.
# GPU state is polled every 2 s during a run (link gen comes from sysfs inside the tests).
set -u
IDLE_FLAG=${IDLE_FLAG:-}
GPU_GUARD=${GPU_GUARD:-}
IDLE_GAP=${IDLE_GAP:-12}
[ -n "$GPU_GUARD" ] && [ -x "$GPU_GUARD" ] || { echo "set GPU_GUARD to the gpu-guard.sh path (no GPU run without it)"; exit 1; }
# Stop file (written by your crash watcher, if you run one): while it exists no run starts. Default: next to
# the guard's tools/ folder; override with GPU_STOP_FILE.
GPU_STOP_FILE=${GPU_STOP_FILE:-$(dirname "$GPU_GUARD")/../GPU_STOP}
stop_file() { [ -e "$GPU_STOP_FILE" ] && { echo "STOP: $GPU_STOP_FILE exists, no GPU run starts" | tee -a "$OUT/kernel.txt"; exit 6; }; return 0; }
# Process lists read only /proc/<pid>/stat (never cmdline/environ, never pgrep/ps/top/fuser,
# never nvidia-smi without --query): those can hang on a process stuck in the driver.
procs_named() {  # names of running processes whose comm matches the pattern
  local f c; for f in /proc/[0-9]*/stat; do c=$(cut -d'(' -f2 "$f" 2>/dev/null | cut -d')' -f1); [[ "$c" =~ $1 ]] && echo "${f//[^0-9]/}:$c"; done; return 0; }
BUILD=${1:-build/core}
OUT=${2:-build/l3}
T="$BUILD/link/o2g_link_test"
mkdir -p "$OUT"
[ -x "$T" ] || { echo "build first: cmake -S core -B $BUILD -G Ninja && ninja -C $BUILD"; exit 1; }

mkdir -p "$OUT"; stop_file
busy=$(procs_named '^(afrtest|linktest|o2g_link_test|o2g-bench|afr-check|d3d11smoke)')
echo "other GPU test processes: ${busy:-none}"
# Read-only record of everything else on the GPUs (another app or a game may share them;
# results are then tagged as shared). Never stops or touches those processes.
START=$(date '+%Y-%m-%d %H:%M:%S')
echo "start $START" > "$OUT/kernel.txt"

kernel_errors() {  # prints a reason to stop, or nothing; logs noise lines to kernel.txt
  local since now cor
  since=$(journalctl -k --since "$START" --no-pager 2>/dev/null)
  echo "$since" | grep -E 'NVKMS memory to GEM|VA Space alloc failed|severity=Correctable' > "$OUT/kernel.noise.txt" || true
  echo "$since" | grep -E 'NVRM: Xid|severity=Uncorrect|severity=Fatal|AER: (Uncorrectable|Multiple Uncorrect)|fallen off the bus' || true
  # --query-gpu only (nvidia-smi -L and plain nvidia-smi list processes and can hang)
  timeout 10 nvidia-smi --query-gpu=index,pci.bus_id --format=csv,noheader > "$OUT/.gpus" 2>&1 &&
    [ "$(grep -cE '^[0-9]+, ' "$OUT/.gpus")" -ge 2 ] && ! grep -qiE 'N/A|unknown error|requires reset' "$OUT/.gpus" ||
    echo "nvidia-smi failed or a GPU is missing: $(cat "$OUT/.gpus")"
  cor=$(journalctl -k --since "-1h" --no-pager 2>/dev/null | grep -c 'severity=Correctable')
  [ "$cor" -gt 10 ] && echo "$cor correctable AER in the last hour"
  return 0
}
sample_before() {  # 3 samples, 1 s apart, plus per-process GPU use
  for i in 1 2 3; do timeout 10 nvidia-smi --query-gpu=index,utilization.gpu,memory.used,memory.free --format=csv,noheader,nounits; sleep 1; done > "$OUT/$1.pre.csv"
  { timeout 10 nvidia-smi --query-compute-apps=gpu_bus_id,pid,used_memory --format=csv,noheader 2>/dev/null |
      while IFS=', ' read -r bus pid mem unit; do echo "$bus pid=$pid name=$(cut -d'(' -f2 /proc/$pid/stat 2>/dev/null | cut -d')' -f1) $mem $unit"; done
  } > "$OUT/$1.apps.txt"
}
run() {  # name, command...
  local name=$1; shift
  local k; k=$(kernel_errors)
  if [ -n "$k" ]; then echo "STOP: driver errors since start, not running $name:"; echo "$k" | tee -a "$OUT/kernel.txt"; exit 3; fi
  stop_file
  if [ -n "$IDLE_FLAG" ] && [ ! -e "$IDLE_FLAG" ]; then echo "STOP: idle flag gone before $name (DISTURBED)" | tee -a "$OUT/kernel.txt"; exit 4; fi
  sample_before "$name"
  local g="$OUT/guard/$name" rc
  if ! "$GPU_GUARD" pre "$g" > "$OUT/$name.guard.txt" 2>&1; then
    echo "STOP: guard pre failed before $name: $(cat "$OUT/$name.guard.txt")" | tee -a "$OUT/kernel.txt"; exit 1
  fi
  timeout 600 nvidia-smi --query-gpu=timestamp,index,utilization.gpu,memory.used,pcie.link.gen.current,pcie.link.width.current \
    --format=csv,noheader,nounits -lms 2000 > "$OUT/$name.smi.csv" 2>/dev/null &
  local smi=$!
  echo "== $name: $*"
  timeout 400 "$@" > "$OUT/$name.json" 2> "$OUT/$name.err"
  echo "   exit $?"
  kill $smi 2>/dev/null; wait $smi 2>/dev/null
  "$GPU_GUARD" post "$g" >> "$OUT/$name.guard.txt" 2>&1; rc=$?
  [ -e "$GPU_STOP_FILE" ] && { echo "STOP: $GPU_STOP_FILE appeared during $name" | tee -a "$OUT/kernel.txt"; exit 6; }
  echo "guard rc=$rc" >> "$OUT/$name.guard.txt"; echo "   guard rc=$rc"
  if [ $rc -ge 3 ]; then echo "STOP: guard after $name: $(cat "$OUT/$name.guard.txt")" | tee -a "$OUT/kernel.txt"; exit 3; fi
  [ $rc -eq 2 ] && echo "$name: correctable AER during the run (logged only)" | tee -a "$OUT/kernel.txt"
  if [ -n "$IDLE_FLAG" ] && [ ! -e "$IDLE_FLAG" ]; then echo "$name: DISTURBED (idle flag gone during the run)" | tee -a "$OUT/kernel.txt"; exit 4; fi
  sleep "$IDLE_GAP"
}

# L3a: plain VkDevices (no core::Device), 12 s, with and without KeepAlive; old core path
run stream-ext-ka   "$T" stream-ext --seconds=12 --keepalive=own-compute --keepalive-us=2000
run stream-ext-noka "$T" stream-ext --seconds=12
run stream-core-ka  "$T" stream --seconds=12 --keepalive=own-compute --keepalive-us=2000
# L3b: requirement errors (correctness only)
run ext-check "$T" ext-check
# L3c probe, only with PROBE_HEADLESS=1: VK_EXT_headless_surface (this driver reports no present
# support for it: expect a clear "cannot present to this surface" error, exit 2)
[ "${PROBE_HEADLESS:-0}" = 1 ] && run present-headless "$T" present-ext --surface=headless --seconds=12 --keepalive=own-compute
# L3c: inside a headless gamescope on the display GPU (no output anywhere), without and with
# 6 ms render load on GPU0 queue 0
if command -v gamescope >/dev/null; then
  bus=$(timeout 10 nvidia-smi --query-gpu=pci.bus_id --format=csv,noheader -i 0 | sed -E 's/^0000//; s/^([0-9a-fA-F]{4}):([0-9a-fA-F]{2}):([0-9a-fA-F]{2})\.([0-9])$/\1_\2_\3_\4/' | tr 'A-F' 'a-f')
  for load in 0 6; do
    name=present-gamescope; [ "$load" = 0 ] || name=present-gamescope-load$load
    before=$(hyprctl clients -j 2>/dev/null | grep -o '"class": "[^"]*"' | sort | tr '\n' ' ')
    ( sleep 8; hyprctl clients -j 2>/dev/null | grep -o '"class": "[^"]*"' | sort | tr '\n' ' ' > "$OUT/$name.hypr-during" ) &
    run "$name" env DRI_PRIME="pci-$bus" MESA_VK_DEVICE_SELECT_FORCE_DEFAULT_DEVICE=1 \
      gamescope --backend headless -W 2560 -H 1440 -w 2560 -h 1440 -r 165 -- \
      env -u DRI_PRIME -u MESA_VK_DEVICE_SELECT_FORCE_DEFAULT_DEVICE \
      "$T" present-ext --surface=xcb --seconds=12 --keepalive=own-compute --gpu0-load-ms=$load
    { echo "desktop window classes before: $before"; echo "during: $(cat "$OUT/$name.hypr-during" 2>/dev/null)"; } | tee "$OUT/$name.hypr"
    grep -qi gamescope "$OUT/$name.hypr-during" 2>/dev/null && { echo "STOP: a gamescope window reached the desktop"; exit 5; }
  done
fi
# L3d: 120 s stream with KeepAlive + paired chunks to 3 GiB + 20 create/destroy cycles, leak check
run soak "$T" soak-ext --seconds=120 --paired-gib=3 --cycles=20

python3 -I - "$OUT" <<'EOF'
import csv, glob, os, sys
out = sys.argv[1]
for f in sorted(glob.glob(os.path.join(out, '*.smi.csv'))):
    name = os.path.basename(f)[:-8]
    rows = [r for r in csv.reader(open(f)) if len(r) >= 6]
    pre = [r for r in csv.reader(open(os.path.join(out, name + '.pre.csv'))) if len(r) >= 4]
    util = {i: [float(r[2]) for r in rows if r[1].strip() == str(i)] for i in (0, 1)}
    g1gen = [int(r[4]) for r in rows if r[1].strip() == '1' and r[4].strip().isdigit()]
    mem = {i: max([float(r[3]) for r in rows if r[1].strip() == str(i)] or [0]) for i in (0, 1)}
    pre_u = {i: [float(r[1]) for r in pre if r[0].strip() == str(i)] for i in (0, 1)}
    free = {i: min([float(r[3]) for r in pre if r[0].strip() == str(i)] or [0]) for i in (0, 1)}
    mean = {i: sum(util[i]) / max(len(util[i]), 1) for i in (0, 1)}
    print(f"{name}: util before gpu0 {pre_u[0]} gpu1 {pre_u[1]} | mean during gpu0 {mean[0]:.0f}% gpu1 {mean[1]:.0f}% | "
          f"free MiB before {free} | max used MiB {mem} | gpu1 link gen during min {min(g1gen) if g1gen else '-'} max {max(g1gen) if g1gen else '-'}")
EOF
sleep 5  # the kernel can log an event a moment after the last run exits
k=$(kernel_errors); echo "stop-level driver errors during the runs: ${k:-none}" | tee -a "$OUT/kernel.txt"
echo "logged-only driver lines during the runs: $(wc -l < "$OUT/kernel.noise.txt") (see kernel.noise.txt)" | tee -a "$OUT/kernel.txt"
