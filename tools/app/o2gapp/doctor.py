"""Health check (first run, Settings, `open2gpu doctor`): is this machine ready for Open2GPU?

Read-only: file-system and sysfs reads only. No program is started, NVML is never loaded and no
GPU or driver call is made (GPUs are counted from PCI class files in sysfs). Every failing check
says what to do in plain words.
"""
import importlib.util
import os
import shutil
from pathlib import Path

from . import checks, paths, profiles

OK, WARN, ERROR, INFO = checks.OK, checks.WARN, checks.ERROR, checks.INFO
SYS_PCI = "/sys/bus/pci/devices"
SYS_MODULE = "/sys/module"


def sys_pci():
    """The PCI device folder: $O2G_SYS_PCI (tests and screenshots use a made-up tree), else sysfs."""
    return os.environ.get("O2G_SYS_PCI") or SYS_PCI


def sys_module():
    return os.environ.get("O2G_SYS_MODULE") or SYS_MODULE
DISPLAY_CLASSES = ("0x0300", "0x0302")     # VGA controller, 3D controller
VENDORS = {"0x10de": "NVIDIA", "0x1002": "AMD", "0x8086": "Intel"}
EXPECTED_GPUS = 2
DISK_WARN = 2 << 30          # free space under the runs folder: warn below 2 GiB
DISK_ERROR = 200 << 20       # and stop below 200 MiB (a run writes logs and a frame log)


def _rd(path):
    try:
        with open(path) as f:
            return f.read().strip()
    except OSError:
        return ""


def display_gpus(sys_pci=None):
    """[{pci, vendor, driver}] for every display-class PCI device, in PCI address order.
    Reads only the class, vendor and driver link of each device: cached by the kernel, no device access."""
    sys_pci = sys_pci or globals()["sys_pci"]()
    out = []
    try:
        names = sorted(os.listdir(sys_pci))
    except OSError:
        return out
    for n in names:
        d = Path(sys_pci, n)
        if _rd(d / "class")[:6] not in DISPLAY_CLASSES:
            continue
        vendor = _rd(d / "vendor")
        try:
            driver = os.path.basename(os.readlink(d / "driver"))
        except OSError:
            driver = ""
        out.append({"pci": n, "vendor": VENDORS.get(vendor, vendor or "unknown"), "driver": driver})
    return out


def _free_bytes(path):
    p = Path(path)
    while not p.exists() and p.parent != p:
        p = p.parent
    try:
        return shutil.disk_usage(p).free
    except OSError:
        return None


def _gib(n):
    return f"{n / (1 << 30):.1f} GiB"


def _row(cid, title, state, text, fix=""):
    return {"id": cid, "title": title, "state": state, "text": text, "fix": fix if state in (WARN, ERROR) else ""}


def run(s=None, sys_pci=None, free_bytes=None):
    """List of checks: {id, title, state: ok|warn|error|info, text, fix}."""
    s = s if s is not None else profiles.load_settings()
    sys_pci = sys_pci or globals()["sys_pci"]()
    sc = checks.check_settings(s, sys_pci=sys_pci)
    rows = []

    def from_settings(key, title, fix):
        c = sc[key]
        rows.append(_row(key, title, c["state"], c["text"], fix))

    from_settings("dxvk_dlls", "Open2GPU render build",
                  "Build the render build (docs/dxvk-build.md) and set its out/win64/bin folder in Settings → DXVK build.")
    from_settings("wine", "Wine or Proton",
                  "Install Wine, or point Settings → Wine binary at a Proton build's files/bin/wine.")
    from_settings("gamescope", "gamescope (hidden runs)",
                  "Install gamescope (Arch: pacman -S gamescope) or set its full path in Settings.")
    from_settings("smoke_exe", "Smoke test program",
                  "Build d3d11smoke (tools/d3d11smoke/build.sh win64) and set its path in Settings.")

    gpus = display_gpus(sys_pci)
    names = ", ".join(f"{g['pci']} {g['vendor']}" + (f" ({g['driver']})" if g["driver"] else "") for g in gpus)
    if len(gpus) >= EXPECTED_GPUS:
        rows.append(_row("gpus", "Two GPUs", OK, f"{len(gpus)} display devices: {names}."))
    elif gpus:
        rows.append(_row("gpus", "Two GPUs", ERROR, f"Only 1 display device: {names}.",
                         "Open2GPU needs two GPUs. Check that both cards are seated and powered, and that the "
                         "second one is enabled in the firmware setup. A GPU that dropped off the bus comes back "
                         "only after a reboot."))
    else:
        rows.append(_row("gpus", "Two GPUs", ERROR, "No display devices found in sysfs.",
                         "Check that the GPU driver is installed and the machine sees its graphics cards."))
    no_driver = [g["pci"] for g in gpus if not g["driver"]]
    if no_driver:
        rows.append(_row("gpu_driver", "GPU driver", WARN, "No driver bound to " + ", ".join(no_driver) + ".",
                         "Install or load the GPU driver for every card (NVIDIA: the nvidia package)."))
    from_settings("gpu1_pci", "Second GPU address",
                  "Leave Settings → Second GPU empty (automatic) or enter an address from the list above.")

    from_settings("gpu_guard", "GPU guard",
                  "Set Settings → GPU guard to the health-check script the testers use, so every launch "
                  "checks the GPUs before and after.")
    st = checks.stop_file_state(s)
    if st["set"]:
        rows.append(_row("gpu_stop", "GPU_STOP", ERROR, f"Set at {st['path']}: no GPU run starts.",
                         "A GPU problem was reported. Read the reason in the file, fix the cause, then remove the "
                         "file. Only remove it when the person in charge of the test machine says so."))
    elif st["path"]:
        rows.append(_row("gpu_stop", "GPU_STOP", OK, "Not set."))
    else:
        rows.append(_row("gpu_stop", "GPU_STOP", INFO, st["text"]))

    free = free_bytes if free_bytes is not None else _free_bytes(paths.runs_dir())
    if free is None:
        rows.append(_row("disk", "Space for run folders", WARN, "Could not read the free space.",
                         f"Check that {paths.runs_dir().parent} is on a mounted, writable disk."))
    elif free < DISK_ERROR:
        rows.append(_row("disk", "Space for run folders", ERROR, f"{_gib(free)} free.",
                         "Free some space, or delete old run folders from the Runs page's folder."))
    elif free < DISK_WARN:
        rows.append(_row("disk", "Space for run folders", WARN, f"{_gib(free)} free.",
                         "Long runs write frame logs; free a few GiB to be safe."))
    else:
        rows.append(_row("disk", "Space for run folders", OK, f"{_gib(free)} free."))

    qt = importlib.util.find_spec("PySide6") is not None
    rows.append(_row("pyside6", "Qt for Python (window)", OK if qt else WARN,
                     "PySide6 found." if qt else "PySide6 not found: only the command line works.",
                     "Install PySide6 (Arch: pacman -S pyside6)."))
    return rows


def summary(rows):
    n = {k: sum(r["state"] == k for r in rows) for k in (OK, WARN, ERROR, INFO)}
    if n[ERROR]:
        return ERROR, f"{n[ERROR]} problem{'s' if n[ERROR] > 1 else ''} to fix before launching" + \
            (f", {n[WARN]} to check." if n[WARN] else ".")
    if n[WARN]:
        return WARN, f"Ready, with {n[WARN]} thing{'s' if n[WARN] > 1 else ''} to check."
    return OK, "Ready: everything Open2GPU needs is in place."


def text(rows):
    """Plain-text report for `open2gpu doctor`."""
    mark = {OK: "ok  ", WARN: "warn", ERROR: "FAIL", INFO: "info"}
    out = []
    for r in rows:
        out.append(f"[{mark[r['state']]}] {r['title']}: {r['text']}")
        if r["fix"]:
            out.append(f"       what to do: {r['fix']}")
    out.append("")
    out.append(summary(rows)[1])
    return "\n".join(out) + "\n"
