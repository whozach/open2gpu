#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Which vkd3d-proton ran, and on which descriptor path: written next to every D3D12 run (like
# dxvk-info.txt for D3D11), because vkd3d-proton v3.2 uses VK_EXT_descriptor_heap by default and our
# runs turn it off (vkd3d-env.sh); a run where it was on anyway must show it.
#
#   vkd3d-info.sh <vkd3d.log> [d3d12core.dll] [proton vkd3d-proton/version file]   prints key=value lines
#   vkd3d-info.sh --compare <R0 vkd3d-info.txt> <R1 vkd3d-info.txt>                  exit 0 = same path, not heap
#
#   vkd3d_config     VKD3D_CONFIG of the run's environment ("<unset>" when not set)
#   no_heap_flag     yes | no: VKD3D_CONFIG names no_descriptor_heap (split at ',' and ';' as vkd3d-proton does)
#   descriptor_path  what the device used, from the log (needs VKD3D_DEBUG=info):
#                      heap               "VK_EXT_descriptor_heap enabled (...)"
#                      descriptor-buffer  "Device supports VK_EXT_descriptor_buffer!" (logged only on that path)
#                      descriptor-sets    neither, but the log has vkd3d-proton's device lines (mutable descriptors)
#                      unknown            no such lines (no log, or VKD3D_DEBUG below info)
#   heap_line        the heap path's line (sizes, raw UAV counter), or "none"
#   path_lines       how many log lines name that path (heap: one per device; descriptor buffer: one per
#                    descriptor set layout)
#   dll_kind         open2gpu-fork (the DLL carries the fork's "O2G: " log texts) | no-open2gpu-marker | unknown
#   dll_sha256       of the given d3d12core.dll, or unknown
#   proton_vkd3d     first line of Proton's files/lib/wine/vkd3d-proton/version, or unknown
# Reads files only; touches no device.
set -u

kv() { sed -n "s/^$1=//p" "$2" 2>/dev/null | head -1; }

if [[ ${1:-} == --compare ]]; then
    a=${2:?usage: vkd3d-info.sh --compare <R0 info> <R1 info>}; b=${3:?usage: vkd3d-info.sh --compare <R0 info> <R1 info>}
    pa=$(kv descriptor_path "$a"); pb=$(kv descriptor_path "$b")
    fa=$(kv no_heap_flag "$a"); fb=$(kv no_heap_flag "$b")
    bad=
    [[ -n $pa && -n $pb ]] || bad="no descriptor_path line in ${pa:+$b}${pa:-$a}"
    [[ -n $bad || ( $fa == yes && $fb == yes ) ]] || bad="no_descriptor_heap not set in both arms (R0 $fa, R1 $fb)"
    [[ -n $bad || ( $pa != unknown && $pb != unknown ) ]] || bad="descriptor path unknown (R0 $pa, R1 $pb): run with VKD3D_DEBUG=info"
    [[ -n $bad || $pa == "$pb" ]] || bad="the arms used different descriptor paths (R0 $pa, R1 $pb)"
    [[ -n $bad || $pa != heap ]] || bad="the descriptor heap path was on in both arms despite no_descriptor_heap"
    if [[ -n $bad ]]; then echo "not comparable: $bad"; exit 1; fi
    echo "same descriptor path in both arms: $pa (no_descriptor_heap set in both)"
    exit 0
fi

log=${1:?usage: vkd3d-info.sh <vkd3d.log> [d3d12core.dll] [version file]}; dll=${2:-}; ver=${3:-}
lines() { tr -d '\r' < "$log" 2>/dev/null; }

cfg=${VKD3D_CONFIG-<unset>}
case ",${cfg//;/,}," in *,no_descriptor_heap,*) flag=yes ;; *) flag=no ;; esac

heap=$(lines | grep -c 'VK_EXT_descriptor_heap enabled (')
buf=$(lines | grep -c 'Device supports VK_EXT_descriptor_buffer!')
dev=$(lines | grep -cE 'Device (supports|does not support) VK_(EXT|VALVE)_mutable_descriptor_type')
if (( heap > 0 )); then path=heap; n=$heap
elif (( buf > 0 )); then path=descriptor-buffer; n=$buf
elif (( dev > 0 )); then path=descriptor-sets; n=$dev
else path=unknown; n=0
fi
hl=$(lines | grep -m1 -o 'VK_EXT_descriptor_heap enabled (.*')

kind=unknown; sha=unknown
if [[ -n $dll && -f $dll ]]; then
    if strings -a "$dll" 2>/dev/null | grep -q '^O2G: '; then kind=open2gpu-fork; else kind=no-open2gpu-marker; fi
    sha=$(sha256sum "$dll" | cut -d' ' -f1)
fi
pv=unknown
[[ -n $ver && -f $ver ]] && pv=$(head -1 "$ver" | tr -d '\r' | sed 's/^ *//')

echo "vkd3d_config=$cfg"
echo "no_heap_flag=$flag"
echo "descriptor_path=$path"
echo "heap_line=${hl:-none}"
echo "path_lines=$n"
echo "dll_kind=$kind"
echo "dll_sha256=$sha"
echo "proton_vkd3d=${pv:-unknown}"
