# SPDX-License-Identifier: MIT
"""A fake NVML for tests and offscreen screenshots: no driver call, no GPU touched.

mode: ok (two GPUs), one (only GPU0 visible), down (GPU1 raises on every sample),
      stall (GPU1's sample blocks until release() is called).
"""
import threading


class FakeNvml:
    mode = "ok"
    opened = 0
    _gate = threading.Event()

    def __init__(self, gpu0_only=False):
        FakeNvml.opened += 1
        self.gpu0_only = gpu0_only        # like o2gbench.nvml.Nvml(gpu0_only=True): GPU1 in a VM, not listed
        self.calls = [0, 0]               # like o2gbench.nvml: NVML functions asked per GPU

    def _ask(self, i):
        if self.has_nvml(i):
            self.calls[i] += 1

    def nvml_calls(self):
        return {"0": self.calls[0], "1": self.calls[1], "system": 1}

    @classmethod
    def release(cls):
        cls._gate.set()

    def count(self):
        return 1 if self.mode == "one" or self.gpu0_only else 2

    def has_nvml(self, i):
        """mode "sysfs1": GPU1 is not asked through NVML, as o2gbench.nvml does by default."""
        return not (i == 1 and self.mode == "sysfs1")

    def mem(self, i):
        self._ask(i)
        if not self.has_nvml(i):
            return None
        return {"total_mib": 16303, "used_mib": 900 + 300 * i, "free_mib": 15000}

    def link_max(self, i):
        return (5, 16) if i == 0 else (4, 4)

    def name(self, i):
        self._ask(i)
        return "Example GPU" if self.has_nvml(i) else "NVIDIA GPU (sysfs only)"

    def pci(self, i):
        return ["0000:01:00.0", "0000:07:00.0"][i]

    def sample(self, i):
        self._ask(i)
        if i == 1 and self.mode == "down":
            raise RuntimeError("GPU is lost")
        if i == 1 and self.mode == "stall":
            FakeNvml._gate.wait(30)
        if not self.has_nvml(i):           # the link from sysfs only, everything else not measured
            return {"t_ns": 0, "gpu": i, "util_pct": None, "mem_used_mib": None, "pcie_tx_kbs": None,
                    "pcie_rx_kbs": None, "pcie_gen": 1, "pcie_width": 4, "power_w": None, "clk_gr_mhz": None,
                    "temp_c": None, "counter": False}
        return {"t_ns": 0, "gpu": i, "util_pct": 41 if i == 0 else 0, "mem_used_mib": 900 + 300 * i,
                "pcie_tx_kbs": 1200, "pcie_rx_kbs": 800, "pcie_gen": 4, "pcie_width": 16 if i == 0 else 4,
                "power_w": 60.0, "clk_gr_mhz": 1200, "temp_c": 45, "counter": True}


# ---------- a made-up sysfs tree (PCI devices and the nvidia module), for the health check and the guide ----------
SYSFS_GPUS = (
    # card, its upstream port, port link now (speed, width), port link max (speed, width)
    ("0000:01:00.0", "0000:00:01.1", ("2.5 GT/s PCIe", "16"), ("32.0 GT/s PCIe", "16")),
    ("0000:07:00.0", "0000:00:02.2", ("2.5 GT/s PCIe", "4"), ("16.0 GT/s PCIe", "4")),
)


def make_sysfs(root, gpus=2, driver="nvidia", ports=True, module_version="590.48.01", devices=("0x1234", "0x1234")):
    """Build <root>/bus/pci/devices -> <root>/devices/... and <root>/module; returns (sys_pci, sys_module).
    devices: each card's PCI device ID (the same twice: an identical pair; made up, in no PCI ID list; None: no file).
    Nothing real is read: tests and screenshots point O2G_SYS_PCI / O2G_SYS_MODULE here."""
    import os
    from pathlib import Path
    root = Path(root)
    bus = root / "bus" / "pci" / "devices"
    bus.mkdir(parents=True, exist_ok=True)
    (root / "bus" / "pci" / "drivers" / driver).mkdir(parents=True, exist_ok=True)
    for i, (card, port, now, mx) in enumerate(SYSFS_GPUS[:gpus]):
        pdir = root / "devices" / "pci0000:00" / port
        cdir = pdir / card
        cdir.mkdir(parents=True, exist_ok=True)
        if ports:
            (pdir / "class").write_text("0x060400\n")
            (pdir / "vendor").write_text("0x1022\n")
            (pdir / "current_link_speed").write_text(now[0] + "\n")
            (pdir / "current_link_width").write_text(now[1] + "\n")
            (pdir / "max_link_speed").write_text(mx[0] + "\n")
            (pdir / "max_link_width").write_text(mx[1] + "\n")
            os.symlink(pdir, bus / port)
        (cdir / "class").write_text("0x030000\n")
        (cdir / "vendor").write_text("0x10de\n")
        if i < len(devices) and devices[i]:
            (cdir / "device").write_text(devices[i] + "\n")
        if driver:
            os.symlink(root / "bus" / "pci" / "drivers" / driver, cdir / "driver")
        os.symlink(cdir, bus / card)
    mod = root / "module" / "nvidia"
    mod.mkdir(parents=True, exist_ok=True)
    if module_version:
        (mod / "version").write_text(module_version + "\n")
    return str(bus), str(root / "module")
