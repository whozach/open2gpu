"""Setup guide (first start, the "Setup guide" page): the steps to get Open2GPU running, each with what
the app can see right now.

Read-only and GPU-free: files and sysfs only, no program started, no NVML, no GPU or driver call.
  - driver: /sys/module/nvidia/version and each card's driver link (kernel data, no device access);
  - GPUs: PCI class and vendor files (cached by the kernel);
  - PCIe link: read from the port each card hangs off (its parent PCI bridge), never from the card,
    and not at all while GPU_STOP is set;
  - render build, Wine, guard: the Settings checks.
What it cannot know without running something on the GPUs says "not measured".
"""
import os
from pathlib import Path

from . import checks, doctor, profiles

OK, WARN, ERROR, INFO = checks.OK, checks.WARN, checks.ERROR, checks.INFO
PAUSED = "paused"
NOT_MEASURED = "not measured"
GEN = {"2.5": 1, "5.0": 2, "5": 2, "8.0": 3, "8": 3, "16.0": 4, "16": 4, "32.0": 5, "32": 5, "64.0": 6, "64": 6}
NARROW = 8                      # a link narrower than x8 gets a note (frame copies cross it)


def _rd(path):
    try:
        with open(path) as f:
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
        return NOT_MEASURED
    return f"Gen{gen if gen is not None else '?'} x{width if width is not None else '?'}"


def _step(sid, title, state, text, fix="", action=""):
    return {"id": sid, "title": title, "state": state, "text": text,
            "fix": fix if state in (WARN, ERROR) else "", "action": action}


def steps(s=None, sys_pci=None, sys_module=None):
    """{paused, state, steps: [{id, title, state: ok|warn|error|info|paused, text, fix, action}]}."""
    s = s if s is not None else profiles.load_settings()
    sys_pci = sys_pci or doctor.sys_pci()
    sys_module = sys_module or doctor.sys_module()
    sc = checks.check_settings(s, sys_pci=sys_pci)
    stop = checks.stop_file_state(s)
    paused = bool(stop["set"])
    gpus = doctor.display_gpus(sys_pci)
    out = []

    # 1. driver
    nv = _rd(Path(sys_module, "nvidia", "version"))
    unbound = [g["pci"] for g in gpus if not g["driver"]]
    drivers = sorted({g["driver"] for g in gpus if g["driver"]})
    if not gpus:
        out.append(_step("driver", "GPU driver", ERROR, "No graphics card found in sysfs.",
                         "Install the GPU driver (NVIDIA: the nvidia package) and reboot."))
    elif unbound:
        out.append(_step("driver", "GPU driver", ERROR, "No driver bound to " + ", ".join(unbound) + ".",
                         "Install or load the driver for every card (NVIDIA: the nvidia package)."))
    else:
        ver = f"NVIDIA driver {nv}" if nv else "Driver"
        out.append(_step("driver", "GPU driver", OK, f"{ver} loaded; every card uses {', '.join(drivers)}."))

    # 2. two GPUs
    names = ", ".join(f"{g['pci']} {g['vendor']}" for g in gpus)
    if len(gpus) >= 2:
        out.append(_step("gpus", "Two GPUs seen", OK, f"{len(gpus)} cards: {names}."))
    else:
        out.append(_step("gpus", "Two GPUs seen", ERROR,
                         f"{len(gpus)} card{'s' if len(gpus) != 1 else ''} seen" + (f": {names}." if gpus else "."),
                         "Open2GPU needs two GPUs. Check both cards are seated and powered and the second one "
                         "is enabled in the firmware setup."))

    # 3. PCIe link, from the ports (never while GPU_STOP is set)
    if paused:
        out.append(_step("link", "GPU links (PCIe)", PAUSED,
                         "Not read while GPU_STOP is set: GPU work is paused until it is removed."))
    elif gpus:
        parts, narrow, unknown = [], [], 0
        for i, g in enumerate(gpus):
            ln = link_of(sys_pci, g["pci"])
            if ln["max_gen"] is None and ln["now_gen"] is None:
                unknown += 1
                parts.append(f"GPU{i}: {NOT_MEASURED}")
                continue
            parts.append(f"GPU{i}: slot up to {_fmt(ln['max_gen'], ln['max_width'])}, "
                         f"now {_fmt(ln['now_gen'], ln['now_width'])}")
            w = ln["max_width"] or ln["now_width"]
            if w is not None and w < NARROW:
                narrow.append(f"GPU{i} (x{w})")
        text = "; ".join(parts) + ". Cards slow the link down when idle, so 'now' is often lower than 'up to'."
        if narrow:
            text += " " + ", ".join(narrow) + " sits on a narrow link: frames copied between the cards cross it."
        state = INFO if unknown == len(gpus) else OK
        out.append(_step("link", "GPU links (PCIe)", state, text))

    # 4-5. render build and Wine
    c = sc["dxvk_dlls"]
    out.append(_step("fork", "Open2GPU render build", c["state"], c["text"],
                     "Build it (docs/dxvk-build.md) and set its out/win64/bin folder in Settings.", "settings"))
    c = sc["wine"]
    out.append(_step("wine", "Wine or Proton (Windows games)", c["state"], c["text"],
                     "Install Wine, or set a Proton build's files/bin/wine in Settings.", "settings"))

    # 6. safety
    if paused:
        out.append(_step("stop", "GPU work", PAUSED, "Paused: GPU_STOP is set, so no run starts. "
                         "Only the person in charge of this machine removes it, after the cause is fixed."))
    else:
        g = sc["gpu_guard"]
        out.append(_step("stop", "GPU guard", g["state"], g["text"],
                         "Set Settings → GPU guard to the testers' health-check script.", "settings"))

    # 7. what this page cannot know
    out.append(_step("unknown", "Not measured here", INFO,
                     "Whether the cards copy frames to each other quickly, how fast a game runs on two GPUs, and "
                     "whether a given game works: not measured. They need a run on the GPUs (the smoke test or "
                     "the bench runner)."))

    # 8. first game
    n = len(profiles.load_profiles())
    out.append(_step("games", "Add a game", OK if n else INFO,
                     f"{n} game profile{'s' if n != 1 else ''}." if n else
                     "No game profiles yet: add a Windows game, a Linux command or the smoke test.", "", "games"))

    states = [x["state"] for x in out]
    overall = ERROR if ERROR in states else PAUSED if paused else WARN if WARN in states else OK
    return {"paused": paused, "state": overall, "steps": out}
