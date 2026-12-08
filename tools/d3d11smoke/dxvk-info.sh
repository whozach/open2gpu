#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# Which DXVK ran, and with which descriptor model: written next to every D3D11 run, because
# upstream DXVK turns descriptor heaps off on some GPUs (a stock-DXVK run and a fork run can then
# differ for a reason that has nothing to do with Open2GPU).
#
#   dxvk-info.sh <log dir> [d3d11.dll]   prints key=value lines (run-wine.sh writes them to dxvk-info.txt)
#
#   dll_version        version string inside the DLL ("v3.2-15-g<hash>"; "+" = built from a changed tree)
#   dll_kind           open2gpu-fork | no-open2gpu-marker (the fork's DLL says "Open2GPU" in its version
#                      resource; stock DXVK and fork builds older than that resource have no marker)
#   log_version        "DXVK: v..." line of the run's DXVK log
#   descriptor_heap    VK_EXT_descriptor_heap descriptorHeap of the first device in the log (1 = on)
#   descriptor_buffer  VK_EXT_descriptor_buffer descriptorBuffer of the first device (1 = on)
#   binding_model      "Binding model: ..." line of the d3d11 log (a D3D9 run: of the d3d9 log; D3D10 logs to d3d11): what the device really uses (Descriptor heap,
#                      Descriptor buffer or Legacy); the feature lines above say what the device offers after
#                      DXVK's own filter (dxvk.enableDescriptorHeap)
#   dxvk_config        DXVK_CONFIG of the run's environment ("<unset>" when not set; real-game R0/R1 runs set
#                      "dxvk.enableDescriptorHeap = False" in both, so stock and fork use the same descriptor model)
# A value that cannot be found is "unknown". Reads files only; touches no device.
set -u
dir=${1:?usage: dxvk-info.sh <log dir> [d3d11.dll]}; dll=${2:-$dir/d3d11.dll}
first() { grep -h -m1 -oE "$1" "${@:2}" 2>/dev/null | head -1; }
feat() {  # feature name -> value of its first "info:    <name>   : N" line in the d3d11 logs, else the d3d9 logs
  local v; v=$(grep -h -m1 -E "^info: +$1 +: [0-9]+" "$dir"/*d3d11.log "$dir"/*d3d9.log 2>/dev/null | head -1 | tr -d '\r' | grep -oE '[0-9]+$')
  echo "${v:-unknown}"
}
if [[ -f $dll ]]; then
  v=$(strings -a "$dll" 2>/dev/null | grep -m1 -E '^v[0-9]+\.[0-9]+(\.[0-9]+)?(-[0-9]+-g[0-9a-f]+)?\+?$')
  if strings -a -el "$dll" 2>/dev/null | grep -q "Open2GPU"; then k=open2gpu-fork; else k=no-open2gpu-marker; fi
else v=""; k=unknown
fi
lv=$(first 'DXVK: v[^ ]+' "$dir"/*.log); lv=${lv#DXVK: }; lv=${lv%$'\r'}
echo "dll_version=${v:-unknown}"
echo "dll_kind=$k"
echo "log_version=${lv:-unknown}"
echo "descriptor_heap=$(feat descriptorHeap)"
echo "descriptor_buffer=$(feat descriptorBuffer)"
bm=$(grep -h -m1 -E '^info: +Binding model: ' "$dir"/*d3d11.log "$dir"/*d3d9.log 2>/dev/null | head -1 | tr -d '\r'); bm=${bm#*Binding model: }
echo "binding_model=${bm:-unknown}"
echo "dxvk_config=${DXVK_CONFIG-<unset>}"
