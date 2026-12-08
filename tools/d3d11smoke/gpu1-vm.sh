# SPDX-License-Identifier: MIT
# Sourced by the d3d11smoke runners (run-wine.sh, afr-check.sh, bench-afr.sh); not run on its own.
#
# Stop file and GPU1 in a VM. While either file exists, no run starts (exit 6, nothing started):
#   GPU_STOP    a GPU problem is being looked at.
#   GPU1_IN_VM  GPU1 belongs to a virtual machine (passed through, not on the NVIDIA driver).
#               Nothing may touch it: no run, no nvidia-smi or NVML query, no sysfs read.
# A run during which GPU1_IN_VM appears is stopped at once (run-wine.sh watches it every 0.25 s)
# and counts as INVALID; the series ends with exit 6. The runners never create or remove either file.
#
# Places: $O2G_GPU_STOP_FILE, else GPU_STOP in the folder above the guard's folder ($O2G_GPU_GUARD:
# <testing>/tools/<guard> -> <testing>/GPU_STOP). $O2G_GPU1_IN_VM_FILE, else GPU1_IN_VM next to
# the stop file. A place that cannot be known is not checked (a note says so). The GPU1_IN_VM
# place is exported as O2G_GPU1_IN_VM_FILE, so the forks check it too before they create a
# second device.

o2g_stop_file() {
  if [[ -n ${O2G_GPU_STOP_FILE:-} ]]; then echo "$O2G_GPU_STOP_FILE"
  elif [[ -n ${O2G_GPU_GUARD:-} && $O2G_GPU_GUARD != none ]]; then
    echo "$(cd "$(dirname "$O2G_GPU_GUARD")/.." 2>/dev/null && pwd)/GPU_STOP"
  fi
}
O2G_STOPF=$(o2g_stop_file)
if [[ -n ${O2G_GPU1_IN_VM_FILE:-} ]]; then O2G_VMF=$O2G_GPU1_IN_VM_FILE
elif [[ -n $O2G_STOPF ]]; then O2G_VMF="$(dirname "$O2G_STOPF")/GPU1_IN_VM"
else O2G_VMF=""
fi
if [[ -n $O2G_VMF ]]; then export O2G_GPU1_IN_VM_FILE=$O2G_VMF; fi

o2g_vm_set() { [[ -n $O2G_VMF && -e $O2G_VMF ]]; }

# GPU1_VM_ONLY: GPU1 is kept for a VM on this machine (vfio-pci, never on the NVIDIA driver).
# One GPU only: the fork runs in plain mode (its place goes to the fork as O2G_GPU1_VM_ONLY_FILE),
# a step that needs GPU1 (O2G_AFR, the afr/broadcast checks, GPU1 or AFR bench runs) is refused
# with exit 2 before anything starts, and no nvidia-smi query is made. Place:
# $O2G_GPU1_VM_ONLY_FILE, else GPU1_VM_ONLY next to the stop file.
if [[ -n ${O2G_GPU1_VM_ONLY_FILE:-} ]]; then O2G_VMOF=$O2G_GPU1_VM_ONLY_FILE
elif [[ -n $O2G_STOPF ]]; then O2G_VMOF="$(dirname "$O2G_STOPF")/GPU1_VM_ONLY"
else O2G_VMOF=""
fi
if [[ -n $O2G_VMOF ]]; then export O2G_GPU1_VM_ONLY_FILE=$O2G_VMOF; fi
o2g_one_gpu() { [[ -n $O2G_VMOF && -e $O2G_VMOF ]]; }

# exit 2 before anything starts: $1 (what was asked) needs GPU1 while GPU1 is kept for a VM
o2g_refuse_two_gpu() {
  echo "REFUSED: $1 needs the second GPU; GPU1_VM_ONLY is set ($O2G_VMOF): one GPU only. Nothing started." >&2
  exit 2
}

# exit 6 before anything starts while either file exists
o2g_refuse_if_stopped() {
  if [[ -n $O2G_STOPF && -e $O2G_STOPF ]]; then
    echo "NOT STARTED: GPU_STOP is set ($O2G_STOPF): no GPU run starts" >&2; exit 6
  fi
  if o2g_vm_set; then
    echo "NOT STARTED: GPU1_IN_VM is set ($O2G_VMF): GPU1 belongs to a VM; no GPU run starts" >&2; exit 6
  fi
  if [[ -z $O2G_VMF && -z ${O2G_VM_NOTE_DONE:-} ]]; then
    echo "note: GPU1_IN_VM not checked: no place known (set O2G_GPU1_IN_VM_FILE, O2G_GPU_STOP_FILE or O2G_GPU_GUARD)" >&2
    export O2G_VM_NOTE_DONE=1
  fi
}
