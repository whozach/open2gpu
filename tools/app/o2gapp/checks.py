# SPDX-License-Identifier: MIT
"""Checks of the Settings page: does each path point at something usable? File-system reads only
(no program is started, no GPU or driver call: the second GPU is looked up in sysfs)."""
import os
import re
import shutil
from pathlib import Path

from . import fileio, launcher, profiles
from .strings import t

OK, WARN, ERROR, INFO = "ok", "warn", "error", "info"
PCI_RX = re.compile(r"^[0-9a-fA-F]{4}:[0-9a-fA-F]{2}:[0-9a-fA-F]{2}\.[0-7]$")


def _exe(path):
    p = Path(path).expanduser()
    return p.is_file() and os.access(p, os.X_OK)


def check_settings(s, sys_pci=None):
    """{key: {"state": ok|warn|error|info, "text": ...}} for each setting."""
    sys_pci = sys_pci or os.environ.get("O2G_SYS_PCI") or "/sys/bus/pci/devices"
    out = {}
    d = (s.dxvk_dlls or "").strip()
    if not d:
        out["dxvk_dlls"] = (INFO, t("check.dlls_unset"))
    else:
        miss = [n for n in ("d3d11.dll", "dxgi.dll") if not (Path(d).expanduser() / n).is_file()]
        out["dxvk_dlls"] = (ERROR, t("check.dlls_missing", files=", ".join(miss))) if miss else (OK, t("check.dlls_ok"))
    w = (s.wine or "").strip()
    if not w:
        out["wine"] = (WARN, t("check.wine_unset"))
    else:
        out["wine"] = (OK, t("check.found")) if _exe(w) else (ERROR, t("check.not_executable"))
    x = (s.smoke_exe or "").strip()
    if not x:
        out["smoke_exe"] = (INFO, t("check.smoke_unset"))
    else:
        out["smoke_exe"] = (OK, t("check.found")) if Path(x).expanduser().is_file() else (ERROR, t("check.file_missing"))
    g = (s.gamescope or "").strip() or "gamescope"
    found = shutil.which(g) if "/" not in g else (str(Path(g).expanduser()) if _exe(g) else None)
    out["gamescope"] = (OK, t("check.gamescope_found", path=found)) if found else (WARN, t("check.gamescope_missing"))
    mode = (s.gpu_mode or "two").strip()
    if mode not in profiles.GPU_MODES:
        out["gpu_mode"] = (ERROR, t("check.gpu_mode_bad", value=mode))
    else:
        out["gpu_mode"] = (OK, t("check.gpu_mode_one" if mode == "one" else "check.gpu_mode_two"))
    pci = (s.gpu1_pci or "").strip()
    if profiles.one_gpu(s):
        out["gpu1_pci"] = (INFO, t("check.gpu1_one"))            # one-GPU mode: no other GPU is looked at
    elif gpu1_vm_state(s)["set"]:
        out["gpu1_pci"] = (INFO, t("check.gpu1_in_vm"))          # its sysfs folder is not looked at
    elif not pci:
        out["gpu1_pci"] = (INFO, t("check.gpu1_auto"))
    elif not PCI_RX.match(pci):
        out["gpu1_pci"] = (ERROR, t("check.gpu1_form"))
    elif not Path(sys_pci, pci.lower()).exists():
        out["gpu1_pci"] = (ERROR, t("check.gpu1_absent"))
    else:
        out["gpu1_pci"] = (OK, t("check.gpu1_ok"))
    guard = launcher.guard_for(s)
    raw = (s.gpu_guard or "").strip()
    if raw == "none":
        out["gpu_guard"] = (INFO, t("check.guard_off"))       # optional: not a thing to check
    elif not guard:
        out["gpu_guard"] = (INFO, t("check.guard_unset"))
    else:
        if _exe(guard):
            out["gpu_guard"] = (OK, t("check.found" if raw else "check.guard_found_env"))
        else:
            out["gpu_guard"] = (ERROR, t("check.not_executable" if raw else "check.guard_missing_env"))
    return {k: {"state": st, "text": text} for k, (st, text) in out.items()}


def gpu1_vm_state(s):
    """Where GPU1_IN_VM would be and whether it is set: {"path", "set", "text"}. While it is set, GPU1 belongs
    to a virtual machine: nothing from Open2GPU touches it and no run starts."""
    f = launcher.vm_file_set(launcher.guard_for(s))
    if not f:
        return {"path": "", "set": False, "text": t("check.vm_unknown")}
    on = fileio.marker_set(f)
    return {"path": f, "set": on, "text": t("check.vm_set") if on else t("check.vm_not_set")}


def stop_file_state(s):
    """Where GPU_STOP would be and whether it is set: {"path", "set", "text"}."""
    f = launcher.stop_file_for(launcher.guard_for(s))
    if not f:
        return {"path": "", "set": False, "text": t("check.stop_unknown")}
    on = fileio.marker_set(f)
    return {"path": f, "set": on, "text": t("check.stop_set") if on else t("check.stop_not_set")}
