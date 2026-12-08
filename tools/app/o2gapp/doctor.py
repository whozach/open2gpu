# SPDX-License-Identifier: MIT
"""Health check (first run, Settings, `open2gpu doctor`): is this machine ready for Open2GPU?

Read-only: file-system and sysfs reads only. No program is started, NVML is never loaded and no
GPU or driver call is made (GPUs are counted from PCI class files in sysfs). Every failing check
says what to do in plain words.
"""
import importlib.util
import os
import re
import shutil
from pathlib import Path

from . import checks, fileio, launcher, paths, profiles
from .strings import t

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
        return fileio.read_head(path, 64 << 10).decode("utf-8", "replace").strip()
    except (OSError, ValueError):
        return ""


PCI_IDS = ("/usr/share/hwdata/pci.ids", "/usr/share/misc/pci.ids")
_MODELS = {}


def card_model(vendor, device):
    """'NVIDIA GeForce …' from the PCI ID list (a plain text file; no device access), '' when unknown.
    $O2G_PCI_IDS names another list ('' = none: the tests' fake cards stay nameless)."""
    env = os.environ.get("O2G_PCI_IDS")
    paths = (env,) if env else () if env == "" else PCI_IDS
    v, d = vendor.lower().removeprefix("0x"), device.lower().removeprefix("0x")
    if not v or not d:
        return ""
    for path in paths:
        key = (path, v)
        if key not in _MODELS:
            _MODELS[key] = _vendor_block(path, v)
        name = _MODELS[key].get(d)
        if name:
            # "GB203 [GeForce RTX …]" -> the part in brackets, which is the name on the box
            m = re.search(r"\[([^\]]+)\]", name)
            vname = VENDORS.get("0x" + v, "")
            return f"{vname} {m.group(1) if m else name}".strip()
    return ""


def _vendor_block(path, v):
    out, inside = {}, False
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            for line in f:
                if not line.strip() or line.startswith("#"):
                    continue
                if not line[0].isspace():
                    if inside:
                        break
                    inside = line[:4].lower() == v
                elif inside and line.startswith("\t") and not line.startswith("\t\t"):
                    dev, _, name = line.strip().partition("  ")
                    out[dev.lower()] = name.strip()
    except OSError:
        pass
    return out


def display_gpus(sys_pci=None, gpu0_only=False):
    """[{pci, vendor, device, model, driver}] for every display-class PCI device, in PCI address order.
    Reads only the class, vendor, device and driver link of each device: cached by the kernel, no device access.
    gpu0_only (GPU1_IN_VM is set): the scan stops at the first NVIDIA one (GPU0), so no file of GPU1 is read."""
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
        device = _rd(d / "device")
        out.append({"pci": n, "vendor": VENDORS.get(vendor, vendor or "unknown"), "device": device,
                    "model": card_model(vendor, device), "driver": driver})
        if gpu0_only and vendor == "0x10de":
            break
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

    one = profiles.one_gpu(s)
    if one and sc["dxvk_dlls"]["state"] != OK:      # one-GPU mode: the render build is not used, nothing to fix
        rows.append(_row("dxvk_dlls", t("doctor.title_dlls"), INFO, t("guide.fork_one_mode")))
    else:
        from_settings("dxvk_dlls", t("doctor.title_dlls"), t("doctor.fix_dlls"))
    from_settings("wine", t("doctor.title_wine"), t("doctor.fix_wine"))
    from_settings("gamescope", t("doctor.title_gamescope"), t("doctor.fix_gamescope"))
    from_settings("smoke_exe", t("doctor.title_smoke"), t("doctor.fix_smoke"))

    vm = checks.gpu1_vm_state(s)
    gpus = display_gpus(sys_pci, gpu0_only=vm["set"] or one)
    names = ", ".join(f"{g['pci']} {g['model'] or g['vendor']}" + (f" ({g['driver']})" if g["driver"] else "") for g in gpus)
    if one and gpus:
        rows.append(_row("gpus", t("doctor.title_gpus_one"), OK, t("doctor.gpus_one_mode", names=names)))
    elif vm["set"]:
        rows.append(_row("gpus", t("doctor.title_gpus"), WARN, t("doctor.gpus_vm", names=names or "-"),
                         t("doctor.fix_vm")))
    elif len(gpus) >= EXPECTED_GPUS:
        rows.append(_row("gpus", t("doctor.title_gpus"), OK, t("doctor.gpus_ok", count=len(gpus), names=names)))
    elif gpus and not one:
        rows.append(_row("gpus", t("doctor.title_gpus"), WARN, t("doctor.gpus_one", names=names),
                         t("doctor.fix_gpus_one")))
    else:
        rows.append(_row("gpus", t("doctor.title_gpus"), ERROR, t("doctor.gpus_none"), t("doctor.fix_gpus_none")))
    no_driver = [g["pci"] for g in gpus if not g["driver"]]
    if no_driver:
        rows.append(_row("gpu_driver", t("doctor.title_driver"), WARN, t("doctor.no_driver", cards=", ".join(no_driver)),
                         t("doctor.fix_driver")))
    from_settings("gpu_mode", t("doctor.title_mode"), t("doctor.fix_mode"))
    from_settings("gpu1_pci", t("doctor.title_gpu1"), t("doctor.fix_gpu1"))

    from_settings("gpu_guard", t("doctor.title_guard"), t("doctor.fix_guard"))
    st = checks.stop_file_state(s)
    if st["set"]:
        rows.append(_row("gpu_stop", t("doctor.title_stop"), ERROR, t("doctor.stop_set", path=st["path"]),
                         t("doctor.fix_stop")))
    elif st["path"]:
        rows.append(_row("gpu_stop", t("doctor.title_stop"), OK, t("check.stop_not_set")))
    else:
        rows.append(_row("gpu_stop", t("doctor.title_stop"), INFO, st["text"]))
    tc = launcher.touch_state(launcher.guard_for(s))
    if tc["active"] and not one and not vm["set"]:     # only where the test scripts' two-GPU gates are in use
        if tc["state"] == "ok":
            rows.append(_row("gpu1_touch", t("doctor.title_touch"), OK, t("doctor.touch_ok", path=tc["path"])))
        else:
            rows.append(_row("gpu1_touch", t("doctor.title_touch"), INFO,
                             t("doctor.touch_not", why=launcher.touch_why(tc["state"]), path=tc["path"])))
    if vm["set"]:
        rows.append(_row("gpu1_vm", t("doctor.title_vm"), WARN, t("doctor.vm_set", path=vm["path"]), t("doctor.fix_vm")))
    elif vm["path"]:
        rows.append(_row("gpu1_vm", t("doctor.title_vm"), OK, t("check.vm_not_set")))
    else:
        rows.append(_row("gpu1_vm", t("doctor.title_vm"), INFO, vm["text"]))

    free = free_bytes if free_bytes is not None else _free_bytes(paths.runs_dir())
    if free is None:
        rows.append(_row("disk", t("doctor.title_disk"), WARN, t("doctor.disk_unknown"),
                         t("doctor.fix_disk_unknown", folder=paths.runs_dir().parent)))
    elif free < DISK_ERROR:
        rows.append(_row("disk", t("doctor.title_disk"), ERROR, t("doctor.disk_free", free=_gib(free)),
                         t("doctor.fix_disk_low")))
    elif free < DISK_WARN:
        rows.append(_row("disk", t("doctor.title_disk"), WARN, t("doctor.disk_free", free=_gib(free)),
                         t("doctor.fix_disk_warn")))
    else:
        rows.append(_row("disk", t("doctor.title_disk"), OK, t("doctor.disk_free", free=_gib(free))))

    qt = importlib.util.find_spec("PySide6") is not None
    rows.append(_row("pyside6", t("doctor.title_qt"), OK if qt else WARN,
                     t("doctor.qt_ok") if qt else t("doctor.qt_missing"), t("doctor.fix_qt")))
    return rows


def summary(rows):
    n = {k: sum(r["state"] == k for r in rows) for k in (OK, WARN, ERROR, INFO)}
    if n[ERROR]:
        key = {(False, False): "doctor.sum_errors", (True, False): "doctor.sum_errors_n",
               (False, True): "doctor.sum_errors_warn", (True, True): "doctor.sum_errors_n_warn"}[
            (n[ERROR] > 1, bool(n[WARN]))]
        return ERROR, t(key, errors=n[ERROR], warnings=n[WARN])
    if n[WARN]:
        return WARN, t("doctor.sum_warn_n" if n[WARN] > 1 else "doctor.sum_warn", warnings=n[WARN])
    return OK, t("doctor.sum_ok")


def text(rows):
    """Plain-text report for `open2gpu doctor`."""
    mark = {OK: "ok  ", WARN: "warn", ERROR: "FAIL", INFO: "info"}
    out = []
    for r in rows:
        out.append(f"[{mark[r['state']]}] {r['title']}: {r['text']}")
        if r["fix"]:
            out.append("       " + t("doctor.what_to_do", fix=r["fix"]))
    out.append("")
    out.append(summary(rows)[1])
    return "\n".join(out) + "\n"
