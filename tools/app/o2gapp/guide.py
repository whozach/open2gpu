# SPDX-License-Identifier: MIT
"""Setup guide (first start, the "Setup guide" page): the steps to get Open2GPU running, each with what
the app can see right now.

Read-only and GPU-free: files and sysfs only, no program started, no NVML, no GPU or driver call.
  - driver: /sys/module/nvidia/version and each card's driver link (kernel data, no device access);
  - GPUs: PCI class and vendor files (cached by the kernel);
  - PCIe link: read from the port each card hangs off (its parent PCI bridge), never from the card,
    and not at all while GPU_STOP is set;
  - GPU1_IN_VM set (GPU1 handed to a virtual machine): no file of GPU1 is read at all;
  - render build, Wine, guard: the Settings checks.
What it cannot know without running something on the GPUs says "not measured".
"""
import os
from pathlib import Path

from . import checks, doctor, profiles
from .strings import t

OK, WARN, ERROR, INFO = checks.OK, checks.WARN, checks.ERROR, checks.INFO
PAUSED = "paused"
NOT_MEASURED = t("common.not_measured")
GEN = {"2.5": 1, "5.0": 2, "5": 2, "8.0": 3, "8": 3, "16.0": 4, "16": 4, "32.0": 5, "32": 5, "64.0": 6, "64": 6}
NARROW = 8                      # a link narrower than x8 gets a note (frame copies cross it)


def _rd(path):
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return f.read(256).strip()
    except OSError:
        return ""


def _gen(speed):
    """'16.0 GT/s PCIe' -> 4; None when unknown."""
    v = speed.split(" ")[0] if speed else ""
    return GEN.get(v)


def _width(w):
    try:
        return int(w.lstrip("x"))
    except ValueError:
        return None


def link_of(sys_pci, addr):
    """The link a card hangs on, read from its upstream port (the parent bridge in sysfs).
    {port, now_gen, now_width, max_gen, max_width}; None values when sysfs has no such file."""
    dev = Path(os.path.realpath(Path(sys_pci, addr)))
    port = dev.parent
    if not (port / "class").exists():            # no PCI bridge above it (or not a sysfs tree)
        return {"port": "", "now_gen": None, "now_width": None, "max_gen": None, "max_width": None}
    return {"port": port.name,
            "now_gen": _gen(_rd(port / "current_link_speed")), "now_width": _width(_rd(port / "current_link_width")),
            "max_gen": _gen(_rd(port / "max_link_speed")), "max_width": _width(_rd(port / "max_link_width"))}


def _fmt(gen, width):
    if gen is None and width is None:
        return t("common.not_measured")
    return f"Gen{gen if gen is not None else '?'} x{width if width is not None else '?'}"


def _step(sid, title, state, text, fix="", action=""):
    return {"id": sid, "title": title, "state": state, "text": text,
            "fix": fix if state in (WARN, ERROR) else "", "action": action}


def _pair_step(gpus, names):
    """Two cards or more (two-GPU mode): say whether they are the one setup tried so far.
    The pair is the first vendor with two cards or more (another card, such as a graphics chip on the CPU,
    is only listed). Identical: two cards of that vendor with the same PCI device ID; an unknown ID is not."""
    by_vendor = {}
    for g in gpus:
        by_vendor.setdefault(g["vendor"], []).append(g)
    pair = next((v for v in by_vendor.values() if len(v) >= 2), None)
    if pair is None:                       # no two cards of one vendor: nothing for Open2GPU to pair
        return _step("gpus", t("guide.title_gpus"), WARN, t("guide.gpus_mixed", count=len(gpus), names=names),
                     t("guide.fix_gpus_mixed"))
    same = len(pair) == 2 and pair[0]["device"] and pair[0]["device"] == pair[1]["device"]
    tried = same and pair[0]["vendor"] == "NVIDIA"
    return _step("gpus", t("guide.title_gpus"), OK,
                 t("guide.gpus_pair_tried" if tried else "guide.gpus_pair_untested", count=len(gpus), names=names))


def steps(s=None, sys_pci=None, sys_module=None):
    """{paused, state, steps: [{id, title, state: ok|warn|error|info|paused, text, fix, action}]}."""
    s = s if s is not None else profiles.load_settings()
    sys_pci = sys_pci or doctor.sys_pci()
    sys_module = sys_module or doctor.sys_module()
    sc = checks.check_settings(s, sys_pci=sys_pci)
    stop = checks.stop_file_state(s)
    paused = bool(stop["set"])
    vm = checks.gpu1_vm_state(s)
    one = profiles.one_gpu(s)
    gpus = doctor.display_gpus(sys_pci, gpu0_only=vm["set"] or one)
    out = []

    # 1. driver
    nv = _rd(Path(sys_module, "nvidia", "version"))
    unbound = [g["pci"] for g in gpus if not g["driver"]]
    drivers = sorted({g["driver"] for g in gpus if g["driver"]})
    if not gpus:
        out.append(_step("driver", t("doctor.title_driver"), ERROR, t("guide.no_cards"), t("guide.fix_no_cards")))
    elif unbound:
        out.append(_step("driver", t("doctor.title_driver"), ERROR, t("doctor.no_driver", cards=", ".join(unbound)),
                         t("guide.fix_unbound")))
    else:
        text = (t("guide.driver_nvidia", version=nv, drivers=", ".join(drivers)) if nv
                else t("guide.driver_other", drivers=", ".join(drivers)))
        out.append(_step("driver", t("doctor.title_driver"), OK, text))

    # 2. two GPUs
    names = ", ".join(f"{g['pci']} {g['model'] or g['vendor']}" for g in gpus)
    if one and gpus:
        out.append(_step("gpus", t("guide.title_gpus_one"), OK, t("guide.gpus_one_mode", names=names), "", "settings"))
    elif vm["set"]:
        out.append(_step("gpus", t("guide.title_gpus"), PAUSED, t("guide.gpus_vm", names=names or "-")))
    elif len(gpus) >= 2:
        out.append(_pair_step(gpus, names))
    elif len(gpus) == 1:                   # one GPU here: one-GPU mode is the way to use it (Settings)
        out.append(_step("gpus", t("guide.title_gpus"), WARN, t("guide.gpus_one", names=names),
                         t("guide.fix_gpus_one_mode"), "settings"))
    else:
        out.append(_step("gpus", t("guide.title_gpus"), ERROR,
                         t("guide.gpus_zero") if not gpus else t("guide.gpus_one", names=names),
                         t("guide.fix_gpus")))

    # 3. PCIe link, from the ports (never while GPU_STOP is set)
    if paused:
        out.append(_step("link", t("guide.title_link"), PAUSED, t("guide.link_paused")))
    elif gpus:
        parts, narrow, unknown = [], [], 0
        for i, g in enumerate(gpus):
            ln = link_of(sys_pci, g["pci"])
            if ln["max_gen"] is None and ln["now_gen"] is None:
                unknown += 1
                parts.append(t("guide.link_unknown", gpu=i))
                continue
            parts.append(t("guide.link_gpu", gpu=i, max=_fmt(ln["max_gen"], ln["max_width"]),
                           now=_fmt(ln["now_gen"], ln["now_width"])))
            w = ln["max_width"] or ln["now_width"]
            if w is not None and w < NARROW:
                narrow.append(t("guide.link_narrow_card", gpu=i, width=w))
        text = t("guide.link_text", links="; ".join(parts))
        if narrow:
            text += " " + t("guide.link_narrow", cards=", ".join(narrow))
        state = INFO if unknown == len(gpus) else OK
        out.append(_step("link", t("guide.title_link"), state, text))

    # 4-5. render build and Wine
    c = sc["dxvk_dlls"]
    if one and c["state"] != OK:            # one-GPU mode: the render build is not used, nothing to fix
        out.append(_step("fork", t("doctor.title_dlls"), INFO, t("guide.fork_one_mode")))
    else:
        out.append(_step("fork", t("doctor.title_dlls"), c["state"], c["text"], t("guide.fix_dlls"), "settings"))
    c = sc["wine"]
    out.append(_step("wine", t("guide.title_wine"), c["state"], c["text"], t("guide.fix_wine"), "settings"))

    # 6. safety
    if paused:
        out.append(_step("stop", t("guide.title_work"), PAUSED, t("guide.paused")))
    else:
        g = sc["gpu_guard"]
        out.append(_step("stop", t("doctor.title_guard"), g["state"], g["text"], t("guide.fix_guard"), "settings"))

    # 7. what this page cannot know (two-GPU questions); with one card, what one card can do instead
    if one:
        out.append(_step("one_card", t("guide.title_one_card"), INFO, t("guide.one_card")))
    elif len(gpus) == 1 and not vm["set"]:
        out.append(_step("unknown", t("guide.title_unknown"), INFO, t("guide.unknown_one_card")))
    else:
        out.append(_step("unknown", t("guide.title_unknown"), INFO, t("guide.unknown")))

    # 8. first game
    n = len(profiles.load_profiles())
    text = (t("guide.games_n", count=n) if n > 1 else t("guide.games_one") if n
            else t("guide.games_none_one") if one else t("guide.games_none"))
    out.append(_step("games", t("guide.title_games"), OK if n else INFO, text, "", "games"))

    states = [x["state"] for x in out]
    overall = ERROR if ERROR in states else PAUSED if paused or vm["set"] else WARN if WARN in states else OK
    return {"paused": paused, "gpu1_in_vm": bool(vm["set"]), "one_gpu": one, "state": overall, "steps": out}
