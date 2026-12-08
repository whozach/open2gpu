# SPDX-License-Identifier: MIT
"""GPU data from sysfs only: NVML is never loaded, no driver call is made. Used for every GPU with
`o2g-bench run --no-nvml`, and for every GPU that NVML may not ask (GPU1 by default; docs/nvml-policy.md).

Reads the PCIe link state and the AER counters of each NVIDIA display device and of the port above it
(no GPU firmware call). The current link speed/width come from the PORT above the GPU (the same link seen
from the upstream side, so the kernel's config read never crosses the link), at most once a second per
GPU; the maximum is the GPU's max_link_* capped by the port's, read once. The GPU's own current_link_*
are never read. GPU1 and later: port files only. Their own max_link_* and aer_dev_correctable (reads of the
GPU itself) are not read unless $O2G_GPU1_DEV_FILES=1; the maximum is then the port's alone and the GPU's
own AER count is None. Finding the GPUs reads vendor and class of each PCI device (values the kernel keeps;
no read of the device). Same interface as nvml.Nvml for what the runner uses; util, VRAM, power, clocks,
temperature and PCIe traffic are not measured (None).
GPU order: PCI address order, which is NVML's default order (same rule as the baseline harness).
"""
import glob
import os
import time

SPEED_GEN = {"2.5": 1, "5.0": 2, "8.0": 3, "16.0": 4, "32.0": 5, "64.0": 6}
NOT_MEASURED = ("util", "vram", "power", "clocks", "temperature", "pcie_traffic")


def _rd(path):
    try:
        with open(path) as f:
            return f.read().strip()
    except OSError:
        return ""


def _aer(path, key):
    for line in _rd(path).splitlines():
        if line.startswith(key):
            try:
                return int(line.split()[-1])
            except ValueError:
                return None
    return None


def _gen(speed):
    s = speed.split()
    return SPEED_GEN.get(s[0]) if s else None


def _int(v):
    try:
        return int(v)
    except (TypeError, ValueError):
        return None


LINK_EVERY_S = 1.0    # at most one read of a port's current link state per GPU per second


def default_root():
    """The PCI device folder: $O2G_SYS_PCI (tests use a made-up tree), else sysfs."""
    return os.environ.get("O2G_SYS_PCI") or "/sys/bus/pci/devices"


def port_above(dev):
    """The sysfs folder of the port above a device, or None (a device on the root bus has none)."""
    port = os.path.dirname(os.path.realpath(dev))
    return port if _rd(port + "/current_link_speed") else None


def gpu1_dev_files():
    """$O2G_GPU1_DEV_FILES=1: also read GPU1's own max_link_* and aer_dev_correctable (default: port only)."""
    return os.environ.get("O2G_GPU1_DEV_FILES") == "1"


def is_nvidia_display(d):
    return _rd(d + "/vendor") == "0x10de" and _rd(d + "/class").startswith("0x03")


class SysfsGpus:
    """first_only: only GPU0, the first NVIDIA display device in PCI address order. The scan stops there, so
    no file of a later device is read (GPU1_IN_VM: GPU1 belongs to a virtual machine and nothing touches it).
    gpu1_dev: also read the own files of GPU1 and later (default: $O2G_GPU1_DEV_FILES=1, else port only)."""

    def __init__(self, root=None, clock=time.monotonic, first_only=False, gpu1_dev=None):
        root = root or default_root()
        self.gpu1_dev = gpu1_dev_files() if gpu1_dev is None else bool(gpu1_dev)
        if first_only:
            first = next((d for d in sorted(glob.glob(os.path.join(root, "*"))) if is_nvidia_display(d)), None)
            self.devs = [first] if first else []
        else:
            self.devs = sorted(d for d in glob.glob(os.path.join(root, "*")) if is_nvidia_display(d))
        self.pcie_source = ["none"] * len(self.devs)
        self.clock = clock
        self._ports = {}      # i -> port folder or None, found once
        self._max = {}        # i -> (gen, width), read once
        self._link = {}       # i -> (time, gen, width), the last port reading
        self.link_reads = 0   # current-link reads of a port (2 files each)

    def port(self, i):
        if i not in self._ports:
            self._ports[i] = port_above(self.devs[i])
        return self._ports[i]

    def link_now(self, i):
        """(gen, width) of GPU i's link from the port above, at most once per LINK_EVERY_S; (None, None)
        without a port."""
        now = self.clock()
        last = self._link.get(i)
        if last and now - last[0] < LINK_EVERY_S:
            return last[1], last[2]
        p = self.port(i)
        if p is None:
            gen = width = None
        else:
            self.link_reads += 1
            gen, width = _gen(_rd(p + "/current_link_speed")), _int(_rd(p + "/current_link_width"))
        self._link[i] = (now, gen, width)
        return gen, width

    def count(self):
        return len(self.devs)

    def name(self, i):
        return "NVIDIA GPU (sysfs only)"

    def pci(self, i):
        return os.path.basename(self.devs[i])

    def mem(self, i):
        return None

    def own_files(self, i):
        """May GPU i's own files (max_link_*, aer_dev_correctable) be read? GPU0 always; later GPUs only with
        gpu1_dev."""
        return i == 0 or self.gpu1_dev

    def link_max(self, i):
        """The link's maximum: the GPU's max_link_* capped by the port's (read once per GPU); for GPU1 and
        later the port's alone unless gpu1_dev."""
        if i not in self._max:
            d, p = self.devs[i], self.port(i)
            gen = width = None
            if self.own_files(i):
                gen, width = _gen(_rd(d + "/max_link_speed")), _int(_rd(d + "/max_link_width"))
            if p:
                pg, pw = _gen(_rd(p + "/max_link_speed")), _int(_rd(p + "/max_link_width"))
                gen = min(x for x in (gen, pg) if x) if (gen or pg) else None
                width = min(x for x in (width, pw) if x) if (width or pw) else None
            self._max[i] = (gen, width)
        return self._max[i]

    def driver_version(self):
        return _rd("/sys/module/nvidia/version") or None

    def aer(self, i):
        d = self.devs[i]
        port = os.path.dirname(os.path.realpath(d))
        return {"aer_cor_dev": _aer(d + "/aer_dev_correctable", "TOTAL_ERR_COR") if self.own_files(i) else None,
                "aer_cor_port": _aer(port + "/aer_dev_correctable", "TOTAL_ERR_COR"),
                "aer_nonfatal_port": _aer(port + "/aer_dev_nonfatal", "TOTAL_ERR_NONFATAL"),
                "aer_fatal_port": _aer(port + "/aer_dev_fatal", "TOTAL_ERR_FATAL")}

    def sample(self, i):
        gen, width = self.link_now(i)
        row = {"t_ns": time.monotonic_ns(), "gpu": i, "util_pct": None, "mem_used_mib": None,
               "pcie_tx_kbs": None, "pcie_rx_kbs": None, "pcie_gen": gen, "pcie_width": width,
               "power_w": None, "clk_gr_mhz": None, "temp_c": None}
        row.update(self.aer(i))
        return row
