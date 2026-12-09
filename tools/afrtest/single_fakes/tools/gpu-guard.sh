#!/usr/bin/env bash
# FAKE gpu-guard.sh for CPU tests of run_single_gpu.sh (the guard contract the runner expects: pre 0/1, post 0/2/3, watch 0/3,
# guard.vm_running / guard.vm_running.post / guard.invalid). Behaviour from files in T: GPU_STOP, GAME, GPU1_IN_VM,
# PRE_RC, POST_RC, NOISE (post writes guard.noise); guard.gpu_mode as the real guard writes it (single while GPU1_VM_ONLY or GPU1_IN_VM exists,
# else pair), or the text of GPU_MODE, or none with NO_GPU_MODE. Touches no GPU.
# SPDX-License-Identifier: MIT
T=$(cd "$(dirname "$0")/.." && pwd)
mode=$1 dir=${2:-}
echo "guard $mode ${dir##*/series/} ${3:-}" >> "$T/calls.log"
echo "$mode NVML=${GUARD_NVML-unset} KIND=${RUN_KIND-unset}" >> "$T/guard_env.log"
vm() { [ -e "$T/GPU1_IN_VM" ] && echo yes || echo no; }
case $mode in
  pre) mkdir -p "$dir"; vm > "$dir/guard.vm_running"
       if [ -e "$T/GPU_MODE" ]; then cat "$T/GPU_MODE" > "$dir/guard.gpu_mode"
       elif [ ! -e "$T/NO_GPU_MODE" ]; then
         if [ -e "$T/GPU1_VM_ONLY" ] || [ -e "$T/GPU1_IN_VM" ]; then echo single; else echo "pair (pair defaults, GPU1 sysfs never read)"; fi > "$dir/guard.gpu_mode"
       fi
       [ -e "$T/GPU_STOP" ] && { echo "REFUSED: GPU_STOP"; exit 1; }
       [ -e "$T/GAME" ] && { echo "REFUSED: a game is running"; exit 1; }
       exit "$(cat "$T/PRE_RC" 2>/dev/null || echo 0)" ;;
  post) vm > "$dir/guard.vm_running.post"; rc=$(cat "$T/POST_RC" 2>/dev/null || echo 0)
        [ -e "$T/GAME" ] && { echo "game at the end" > "$dir/guard.invalid"; rc=3; }
        # the real guard's noise class: NVIDIA flip-timeout lines in the kernel log -> guard.noise, rc unchanged
        [ -e "$T/NOISE" ] && { echo "nvidia-modeset: ERROR: GPU:0: Flip event timeout on head 0" > "$dir/guard.noise"; echo "NOISE: see guard.noise"; }
        [ "$(vm)" != "$(cat "$dir/guard.vm_running")" ] && [ "${RUN_KIND:-}" = perf ] && echo "vm changed" > "$dir/guard.invalid"
        exit "$rc" ;;
  watch) pid=$3
         while kill -0 "$pid" 2>/dev/null; do
           if [ -e "$T/GAME" ]; then echo "game appeared" > "$dir/guard.invalid"; echo "watch TERM $pid" >> "$T/calls.log"
             kill -TERM "$pid"; exit 3; fi
           sleep 0.1
         done; exit 0 ;;
  *) exit 64 ;;
esac
