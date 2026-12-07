"""Checks of the Settings page: does each path point at something usable? File-system reads only
(no program is started, no GPU or driver call: the second GPU is looked up in sysfs)."""
import os
import re
import shutil
from pathlib import Path

from . import launcher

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
        out["dxvk_dlls"] = (WARN, "Not set: Open2GPU cannot be switched on for a game.")
    else:
        miss = [n for n in ("d3d11.dll", "dxgi.dll") if not (Path(d).expanduser() / n).is_file()]
        out["dxvk_dlls"] = (ERROR, "Missing here: " + ", ".join(miss)) if miss else (OK, "d3d11.dll and dxgi.dll found.")
    w = (s.wine or "").strip()
    if not w:
        out["wine"] = (WARN, "Not set: Windows games need a Wine binary (or one in their profile).")
    else:
        out["wine"] = (OK, "Found.") if _exe(w) else (ERROR, "Not found or not executable.")
    x = (s.smoke_exe or "").strip()
    if not x:
        out["smoke_exe"] = (INFO, "Not set: the built-in smoke test is unavailable.")
    else:
        out["smoke_exe"] = (OK, "Found.") if Path(x).expanduser().is_file() else (ERROR, "File not found.")
    g = (s.gamescope or "").strip() or "gamescope"
    found = shutil.which(g) if "/" not in g else (str(Path(g).expanduser()) if _exe(g) else None)
    out["gamescope"] = (OK, f"Found: {found}") if found else (WARN, "Not found: hidden runs and the smoke test will fail.")
    pci = (s.gpu1_pci or "").strip()
    if not pci:
        out["gpu1_pci"] = (INFO, "Automatic: the render build picks the other card.")
    elif not PCI_RX.match(pci):
        out["gpu1_pci"] = (ERROR, "Use the form 0000:07:00.0.")
    elif not Path(sys_pci, pci.lower()).exists():
        out["gpu1_pci"] = (ERROR, "No PCI device with this address.")
    else:
        out["gpu1_pci"] = (OK, "PCI device present.")
    guard = launcher.guard_for(s)
    raw = (s.gpu_guard or "").strip()
    if raw == "none":
        out["gpu_guard"] = (WARN, "Off on purpose: launches run without a health check.")
    elif not guard:
        out["gpu_guard"] = (WARN, "Not set (and no $O2G_GPU_GUARD): launches run without a health check.")
    else:
        src = "" if raw else " (from $O2G_GPU_GUARD)"
        out["gpu_guard"] = (OK, f"Found{src}.") if _exe(guard) else (ERROR, f"Not found or not executable{src}.")
    return {k: {"state": st, "text": t} for k, (st, t) in out.items()}


def stop_file_state(s):
    """Where GPU_STOP would be and whether it is set: {"path", "set", "text"}."""
    f = launcher.stop_file_for(launcher.guard_for(s))
    if not f:
        return {"path": "", "set": False, "text": "Unknown: set a GPU guard (or $O2G_GPU_STOP_FILE) so the app can see it."}
    on = os.path.exists(f)
    return {"path": f, "set": on, "text": "Set: no GPU run starts until it is removed." if on else "Not set."}
