"""A fake NVML for tests and offscreen screenshots: no driver call, no GPU touched.

mode: ok (two GPUs), one (only GPU0 visible), down (GPU1 raises on every sample),
      stall (GPU1's sample blocks until release() is called).
"""
import threading


class FakeNvml:
    mode = "ok"
    opened = 0
    _gate = threading.Event()

    def __init__(self):
        FakeNvml.opened += 1

    @classmethod
    def release(cls):
        cls._gate.set()

    def count(self):
        return 1 if self.mode == "one" else 2

    def mem(self, i):
        return {"total_mib": 16303, "used_mib": 900 + 300 * i, "free_mib": 15000}

    def link_max(self, i):
        return (5, 16) if i == 0 else (4, 4)

    def name(self, i):
        return "Example GPU"

    def pci(self, i):
        return ["0000:01:00.0", "0000:07:00.0"][i]

    def sample(self, i):
        if i == 1 and self.mode == "down":
            raise RuntimeError("GPU is lost")
        if i == 1 and self.mode == "stall":
            FakeNvml._gate.wait(30)
        return {"t_ns": 0, "gpu": i, "util_pct": 41 if i == 0 else 0, "mem_used_mib": 900 + 300 * i,
                "pcie_tx_kbs": 1200, "pcie_rx_kbs": 800, "pcie_gen": 4, "pcie_width": 16 if i == 0 else 4,
                "power_w": 60.0, "clk_gr_mhz": 1200, "temp_c": 45, "counter": True}
