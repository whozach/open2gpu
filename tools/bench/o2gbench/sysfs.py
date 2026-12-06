"""GPU data from sysfs only, for `o2g-bench run --no-nvml`: NVML is never loaded, no driver call is made.

Reads PCIe link speed/width and the AER counters of each NVIDIA display device and of its root port
(PCI config space and AER files; no GPU firmware call). Same interface as nvml.Nvml for what the
runner uses; util, VRAM, power, clocks, temperature and PCIe traffic are not measured (None).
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


class SysfsGpus:
    def __init__(self, root="/sys/bus/pci/devices"):
        self.devs = sorted(d for d in glob.glob(os.path.join(root, "*"))
                           if _rd(d + "/vendor") == "0x10de" and _rd(d + "/class").startswith("0x03"))
        self.pcie_source = ["none"] * len(self.devs)

    def count(self):
        return len(self.devs)

    def name(self, i):
        return "NVIDIA GPU (sysfs only)"

    def pci(self, i):
        return os.path.basename(self.devs[i])

    def mem(self, i):
        return None

    def link_max(self, i):
        d = self.devs[i]
        return _gen(_rd(d + "/max_link_speed")), _int(_rd(d + "/max_link_width"))

    def driver_version(self):
        return _rd("/sys/module/nvidia/version") or None

    def aer(self, i):
        d = self.devs[i]
        port = os.path.dirname(os.path.realpath(d))
        return {"aer_cor_dev": _aer(d + "/aer_dev_correctable", "TOTAL_ERR_COR"),
                "aer_cor_port": _aer(port + "/aer_dev_correctable", "TOTAL_ERR_COR"),
                "aer_nonfatal_port": _aer(port + "/aer_dev_nonfatal", "TOTAL_ERR_NONFATAL"),
                "aer_fatal_port": _aer(port + "/aer_dev_fatal", "TOTAL_ERR_FATAL")}

    def sample(self, i):
        d = self.devs[i]
        row = {"t_ns": time.monotonic_ns(), "gpu": i, "util_pct": None, "mem_used_mib": None,
               "pcie_tx_kbs": None, "pcie_rx_kbs": None,
               "pcie_gen": _gen(_rd(d + "/current_link_speed")), "pcie_width": _int(_rd(d + "/current_link_width")),
               "power_w": None, "clk_gr_mhz": None, "temp_c": None}
        row.update(self.aer(i))
        return row
