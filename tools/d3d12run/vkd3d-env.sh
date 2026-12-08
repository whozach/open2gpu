#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# The VKD3D-Proton environment of a real-game D3D12 run, the same in both arms (R0 = Proton's own
# vkd3d-proton, R1 = the fork with O2G_AFR unset), so a difference between them is not a different
# descriptor path. Source it, then call vkd3d_run_env:
#
#   . tools/d3d12run/vkd3d-env.sh
#   vkd3d_run_env <run folder>
#
# vkd3d_run_env
#   VKD3D_CONFIG     gets no_descriptor_heap: the VK_EXT_descriptor_heap path (vkd3d-proton's default since
#                    v3.2) stays off, as dxvk.enableDescriptorHeap = False does for D3D11 runs. Flags already in
#                    VKD3D_CONFIG are kept (vkd3d-proton splits the list at ',' and ';').
#   VKD3D_DEBUG      info, unless set: the line that names the descriptor path is an INFO line
#   VKD3D_LOG_FILE   <run folder>/vkd3d.log
#   writes <run folder>/vkd3d-config.txt (vkd3d_config=..., vkd3d_debug=..., vkd3d_log_file=...)
# After the run, vkd3d-info.sh <run folder>/vkd3d.log writes which path the device really used.
# Sets environment variables and writes one file; touches no device.

# The VKD3D_CONFIG value with no_descriptor_heap in it ($1: the current value, may be empty).
vkd3d_config_with_no_heap() {
    local v=$1 t
    t=",${v//;/,},"
    case $t in
        *,no_descriptor_heap,*) printf '%s\n' "$v" ;;
        *) printf '%s\n' "${v:+$v,}no_descriptor_heap" ;;
    esac
}

vkd3d_run_env() {
    local out=${1:?usage: vkd3d_run_env <run folder>}
    mkdir -p "$out" || return 1
    VKD3D_CONFIG=$(vkd3d_config_with_no_heap "${VKD3D_CONFIG-}")
    VKD3D_DEBUG=${VKD3D_DEBUG:-info}
    VKD3D_LOG_FILE=$out/vkd3d.log
    export VKD3D_CONFIG VKD3D_DEBUG VKD3D_LOG_FILE
    printf 'vkd3d_config=%s\nvkd3d_debug=%s\nvkd3d_log_file=%s\n' "$VKD3D_CONFIG" "$VKD3D_DEBUG" "$VKD3D_LOG_FILE" \
        > "$out/vkd3d-config.txt"
}
