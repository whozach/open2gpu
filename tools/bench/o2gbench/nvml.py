"""NVML access through ctypes (stdlib only) and a 10 Hz two-GPU sampler.

Writes the METRICS.md GPU sample format:
    t_ns,gpu,util_pct,mem_used_mib,pcie_tx_kbs,pcie_rx_kbs,pcie_gen,pcie_width,power_w
plus two extra columns at the end (clk_gr_mhz, temp_c). Readers must use column names, not positions.

t_ns is CLOCK_MONOTONIC (time.monotonic_ns), the same clock our test programs use for present_ns,
so GPU samples and frames line up without conversion.

PCIe tx/rx: preferred source is NVML's cumulative byte counters (field values 197/198,
NVML_FI_DEV_PCIE_COUNT_TX/RX_BYTES). The rate is the byte difference between two samples divided by their
NVML timestamps, so it covers the whole interval. The counters are 32-bit and wrap at 4 GiB; at 10 Hz that is
safe up to ~40 GB/s. Fallback when a driver lacks them: nvmlDeviceGetPcieThroughput, which blocks ~20 ms per
counter and only covers that 20 ms window. Each GPU has its own sampler thread (ctypes releases the GIL), at
nice +10 so it yields to the load.
"""
import ctypes
import os
import threading
import time

METRICS_GPU_COLS = ["t_ns", "gpu", "util_pct", "mem_used_mib", "pcie_tx_kbs", "pcie_rx_kbs",
                    "pcie_gen", "pcie_width", "power_w"]
EXTRA_GPU_COLS = ["clk_gr_mhz", "temp_c", "aer_cor_dev", "aer_cor_port", "aer_nonfatal_port", "aer_fatal_port"]
GPU_COLS = METRICS_GPU_COLS + EXTRA_GPU_COLS


class _Util(ctypes.Structure):
    _fields_ = [("gpu", ctypes.c_uint), ("memory", ctypes.c_uint)]


class _Mem(ctypes.Structure):
    _fields_ = [("total", ctypes.c_ulonglong), ("free", ctypes.c_ulonglong), ("used", ctypes.c_ulonglong)]


class _PciInfo(ctypes.Structure):
    _fields_ = [("busIdLegacy", ctypes.c_char * 16), ("domain", ctypes.c_uint), ("bus", ctypes.c_uint),
                ("device", ctypes.c_uint), ("pciDeviceId", ctypes.c_uint), ("pciSubSystemId", ctypes.c_uint),
                ("busId", ctypes.c_char * 32)]


class _FieldValue(ctypes.Structure):
    class _V(ctypes.Union):
        _fields_ = [("d", ctypes.c_double), ("ui", ctypes.c_uint), ("ull", ctypes.c_ulonglong)]
    _fields_ = [("fieldId", ctypes.c_uint), ("scopeId", ctypes.c_uint), ("timestamp", ctypes.c_longlong),
                ("latencyUsec", ctypes.c_longlong), ("valueType", ctypes.c_int), ("nvmlReturn", ctypes.c_int),
                ("value", _V)]


FI_PCIE_TX_BYTES, FI_PCIE_RX_BYTES = 197, 198
_VT_UINT, _VT_ULONG, _VT_ULL = 1, 2, 3


def counter_rate_kbs(prev, cur, bits):
    """KB/s between two (bytes, timestamp_us) readings of a counter that wraps at 2**bits."""
    if prev is None or cur is None:
        return None
    dt = (cur[1] - prev[1]) / 1e6
    if dt <= 0:
        return None
    d = (cur[0] - prev[0]) % (1 << bits)
    return round(d / 1024.0 / dt)


class NvmlError(RuntimeError):
    pass


class Nvml:
    def __init__(self, libname="libnvidia-ml.so.1"):
        try:
            self.lib = ctypes.CDLL(libname)
        except OSError as e:
            raise NvmlError(f"cannot load {libname}: {e}") from e
        self._call("nvmlInit_v2")
        n = ctypes.c_uint()
        self._call("nvmlDeviceGetCount_v2", ctypes.byref(n))
        self.handles = []
        for i in range(n.value):
            h = ctypes.c_void_p()
            self._call("nvmlDeviceGetHandleByIndex_v2", i, ctypes.byref(h))
            self.handles.append(h)
        self._prev_ctr = [None] * len(self.handles)
        self.pcie_source = ["counter" if self._read_counters(i) else "window" for i in range(len(self.handles))]

    def _read_counters(self, i):
        """((tx_bytes, ts_us), (rx_bytes, ts_us), bits) or None if the driver lacks the fields."""
        arr = (_FieldValue * 2)()
        arr[0].fieldId, arr[1].fieldId = FI_PCIE_TX_BYTES, FI_PCIE_RX_BYTES
        try:
            if self.lib.nvmlDeviceGetFieldValues(self.handles[i], 2, arr) != 0:
                return None
        except AttributeError:
            return None
        out = []
        for a in arr:
            if a.nvmlReturn != 0:
                return None
            if a.valueType == _VT_UINT:
                out.append((a.value.ui, a.timestamp)); bits = 32
            elif a.valueType in (_VT_ULONG, _VT_ULL):
                out.append((a.value.ull, a.timestamp)); bits = 64
            else:
                return None
        return out[0], out[1], bits

    def _call(self, name, *args):
        rc = getattr(self.lib, name)(*args)
        if rc != 0:
            raise NvmlError(f"{name} returned {rc}")

    def _uint(self, name, h, *extra):
        v = ctypes.c_uint()
        try:
            self._call(name, h, *extra, ctypes.byref(v))
            return v.value
        except Exception:
            return None

    def count(self):
        return len(self.handles)

    def driver_version(self):
        buf = ctypes.create_string_buffer(96)
        try:
            self._call("nvmlSystemGetDriverVersion", buf, ctypes.c_uint(96))
            return buf.value.decode()
        except Exception:
            return ""

    def name(self, i):
        buf = ctypes.create_string_buffer(96)
        try:
            self._call("nvmlDeviceGetName", self.handles[i], buf, ctypes.c_uint(96))
            return buf.value.decode()
        except Exception:
            return ""

    def pci(self, i):
        """PCI address like 0000:07:00.0 (domain shortened to 4 digits)."""
        p = _PciInfo()
        try:
            self._call("nvmlDeviceGetPciInfo_v3", self.handles[i], ctypes.byref(p))
        except Exception:
            return ""
        return normalize_pci(p.busId.decode())

    def mem(self, i):
        m = _Mem()
        try:
            self._call("nvmlDeviceGetMemoryInfo", self.handles[i], ctypes.byref(m))
            return {"total_mib": m.total / 1048576, "free_mib": m.free / 1048576, "used_mib": m.used / 1048576}
        except Exception:
            return None

    def link_max(self, i):
        h = self.handles[i]
        return (self._uint("nvmlDeviceGetMaxPcieLinkGeneration", h), self._uint("nvmlDeviceGetMaxPcieLinkWidth", h))

    def sample(self, i):
        """One METRICS row for GPU i (t_ns is taken in the middle of the reads)."""
        h = self.handles[i]
        u = _Util()
        try:
            self._call("nvmlDeviceGetUtilizationRates", h, ctypes.byref(u))
            util = u.gpu
        except Exception:
            util = None
        m = self.mem(i)
        t_ns = time.monotonic_ns()
        if self.pcie_source[i] == "counter":
            c = self._read_counters(i)
            p = self._prev_ctr[i]
            self._prev_ctr[i] = c
            tx = counter_rate_kbs(p[0], c[0], c[2]) if (p and c) else None
            rx = counter_rate_kbs(p[1], c[1], c[2]) if (p and c) else None
        else:
            tx = self._uint("nvmlDeviceGetPcieThroughput", h, ctypes.c_int(0))  # KB/s, ~20 ms window
            rx = self._uint("nvmlDeviceGetPcieThroughput", h, ctypes.c_int(1))
        gen = self._uint("nvmlDeviceGetCurrPcieLinkGeneration", h)
        width = self._uint("nvmlDeviceGetCurrPcieLinkWidth", h)
        pw = self._uint("nvmlDeviceGetPowerUsage", h)
        clk = self._uint("nvmlDeviceGetClockInfo", h, ctypes.c_int(0))
        temp = self._uint("nvmlDeviceGetTemperature", h, ctypes.c_int(0))
        return {
            "t_ns": t_ns, "gpu": i, "util_pct": util,
            "mem_used_mib": round(m["used_mib"], 1) if m else None,
            "pcie_tx_kbs": tx, "pcie_rx_kbs": rx, "pcie_gen": gen, "pcie_width": width,
            "power_w": round(pw / 1000.0, 2) if pw is not None else None,
            "clk_gr_mhz": clk, "temp_c": temp,
        }


def normalize_pci(bus_id):
    """'00000000:07:00.0' -> '0000:07:00.0' (lower case)."""
    s = bus_id.strip().lower()
    if ":" not in s:
        return s
    dom, rest = s.split(":", 1)
    return f"{int(dom, 16):04x}:{rest}"


def dri_prime_value(pci):
    """'0000:07:00.0' -> 'pci-0000_07_00_0' (format Mesa's device-select layer expects)."""
    return "pci-" + pci.replace(":", "_").replace(".", "_")


class Sampler:
    """Samples every GPU in one thread per GPU until stop(): GPU0 at `hz`; the others every
    `other_period_s` if given (GPU1 rate limit, after-reboot sequence), else at `hz` too."""

    def __init__(self, nvml, hz=10.0, nice=10, other_period_s=None):
        self.nv = nvml
        self.period_ns = int(1e9 / hz)
        self.periods_ns = [self.period_ns if (i == 0 or not other_period_s) else int(other_period_s * 1e9)
                           for i in range(nvml.count())]
        self.nice = nice
        self.rows = []
        self._lock = threading.Lock()
        self._stop = threading.Event()
        self._threads = []
        self.cpu_s = [0.0] * nvml.count()
        self.overruns = [0] * nvml.count()

    def _loop(self, i):
        if self.nice:
            try:  # per-thread nice on Linux; raising nice needs no privileges
                os.setpriority(os.PRIO_PROCESS, threading.get_native_id(), self.nice)
            except Exception:
                pass
        c0 = time.thread_time()
        nxt = time.monotonic_ns()
        while not self._stop.is_set():
            r = self.nv.sample(i)
            with self._lock:
                self.rows.append(r)
            nxt += self.periods_ns[i]
            wait = nxt - time.monotonic_ns()
            if wait > 0:
                self._stop.wait(wait / 1e9)
            else:
                self.overruns[i] += 1
                nxt = time.monotonic_ns()
        self.cpu_s[i] = time.thread_time() - c0

    def start(self):
        for i in range(self.nv.count()):
            t = threading.Thread(target=self._loop, args=(i,), daemon=True, name=f"nvml-gpu{i}")
            t.start()
            self._threads.append(t)

    def stop(self):
        self._stop.set()
        for t in self._threads:
            t.join(timeout=2)

    def sorted_rows(self):
        with self._lock:
            return sorted(self.rows, key=lambda r: (r["t_ns"], r["gpu"]))


def write_gpu_csv(path, rows):
    with open(path, "w") as f:
        f.write(",".join(GPU_COLS) + "\n")
        for r in rows:
            f.write(",".join("" if r.get(c) is None else str(r[c]) for c in GPU_COLS) + "\n")
