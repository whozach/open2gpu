# SPDX-License-Identifier: MIT
"""NVML access through ctypes (stdlib only) and a 10 Hz two-GPU sampler.

NVML policy (docs/nvml-policy.md, the same rule as core/link's GpuMonitor): GPUs are listed from sysfs in
PCI order (GPU0 = lowest address), never from NVML handles by index. NVML handles are looked up by PCI
address, only for the GPUs NVML may ask: GPU0, and the other GPUs only when asked (gpu1_nvml=True), at an
interval of at least MIN_NVML_INTERVAL_MS (the caller's sampler enforces the interval). Every other
reading of those GPUs (link state, AER) comes from sysfs (sysfs.SysfsGpus: the port above the GPU, at most
once a second). Every NVML function called for a GPU is counted per GPU (`calls`).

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

from . import sysfs

MIN_NVML_INTERVAL_MS = 5000   # GPU1's NVML interval until the bring-up clears a shorter one (docs/nvml-policy.md)


def check_gpu1_interval(ms, minimum=MIN_NVML_INTERVAL_MS):
    """None if `ms` (0 = no NVML for GPU1) is allowed, else the reason it is refused."""
    if ms is None or ms == 0:
        return None
    if ms < 0 or ms < minimum:
        return f"GPU1 NVML interval {ms:g} ms is below the minimum of {minimum:g} ms (docs/nvml-policy.md)"
    return None

METRICS_GPU_COLS = ["t_ns", "gpu", "util_pct", "mem_used_mib", "pcie_tx_kbs", "pcie_rx_kbs",
                    "pcie_gen", "pcie_width", "power_w"]
EXTRA_GPU_COLS = ["clk_gr_mhz", "temp_c", "aer_cor_dev", "aer_cor_port", "aer_nonfatal_port", "aer_fatal_port"]
GPU_COLS = METRICS_GPU_COLS + EXTRA_GPU_COLS


class _Util(ctypes.Structure):
    _fields_ = [("gpu", ctypes.c_uint), ("memory", ctypes.c_uint)]


class _Mem(ctypes.Structure):
    _fields_ = [("total", ctypes.c_ulonglong), ("free", ctypes.c_ulonglong), ("used", ctypes.c_ulonglong)]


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
    """NVML for the GPUs it may ask; sysfs for the rest (and for every GPU's link state).

    gpu1_nvml: NVML also for every GPU except GPU0 (only when asked; the caller keeps those GPUs at an
    interval of at least MIN_NVML_INTERVAL_MS). pcie_gpu1: also NVML's PCIe traffic counters for them.
    No GPU allowed (no NVIDIA GPU in sysfs): NVML is not loaded. libname: default $O2G_NVML_LIBRARY (a
    test's fake) or libnvidia-ml.so.1. gpu0_only: GPU0 alone (GPU1_IN_VM is set): the other GPUs are not
    listed, their sysfs files are not read and NVML is asked about GPU0 only, whatever gpu1_nvml says."""

    def __init__(self, libname=None, gpu1_nvml=False, sys_pci=None, pcie_gpu1=False, gpu0_only=False):
        self.sys = sysfs.SysfsGpus(sys_pci, first_only=gpu0_only)
        n = self.sys.count()
        self.allowed = [i == 0 or (gpu1_nvml and not gpu0_only) for i in range(n)]
        self.pcie_allowed = [i == 0 or pcie_gpu1 for i in range(n)]
        self.calls = [0] * n          # NVML functions called for each GPU (handle lookups included)
        self.system_calls = 0         # NVML functions that name no GPU (init, driver version)
        self.handles = [None] * n
        self.lib = None
        if any(self.allowed):
            libname = libname or os.environ.get("O2G_NVML_LIBRARY") or "libnvidia-ml.so.1"
            try:
                self.lib = ctypes.CDLL(libname)
            except OSError as e:
                raise NvmlError(f"cannot load {libname}: {e}") from e
            self.system_calls += 1
            self._call("nvmlInit_v2")
            for i in range(n):
                if self.allowed[i]:
                    h = ctypes.c_void_p()
                    self.calls[i] += 1
                    self._call("nvmlDeviceGetHandleByPciBusId_v2", ("0000" + self.sys.pci(i)).encode(),
                               ctypes.byref(h))
                    self.handles[i] = h
        self._prev_ctr = [None] * n
        self.pcie_source = []
        for i in range(n):
            if not self.has_nvml(i) or not self.pcie_allowed[i]:
                self.pcie_source.append("none")
            else:
                self.pcie_source.append("counter" if self._read_counters(i) else "window")

    def has_nvml(self, i):
        return self.handles[i] is not None

    def _read_counters(self, i):
        """((tx_bytes, ts_us), (rx_bytes, ts_us), bits) or None if the driver lacks the fields."""
        arr = (_FieldValue * 2)()
        arr[0].fieldId, arr[1].fieldId = FI_PCIE_TX_BYTES, FI_PCIE_RX_BYTES
        try:
            f = self.lib.nvmlDeviceGetFieldValues
        except AttributeError:
            return None
        self.calls[i] += 1
        if f(self.handles[i], 2, arr) != 0:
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

    def _dev(self, name, i, *args):
        """An NVML call for GPU i (counted); only for a GPU NVML may ask."""
        if not self.has_nvml(i):
            raise NvmlError(f"GPU{i}: no NVML for this GPU (docs/nvml-policy.md)")
        self.calls[i] += 1
        self._call(name, self.handles[i], *args)

    def _uint(self, name, i, *extra):
        v = ctypes.c_uint()
        try:
            self._dev(name, i, *extra, ctypes.byref(v))
            return v.value
        except Exception:
            return None

    def nvml_calls(self):
        """{"0": n, "1": n, ..., "system": n}: what NVML was asked, per GPU."""
        d = {str(i): c for i, c in enumerate(self.calls)}
        d["system"] = self.system_calls
        return d

    def count(self):
        return self.sys.count()

    def driver_version(self):
        if self.lib is None:
            return self.sys.driver_version() or ""
        buf = ctypes.create_string_buffer(96)
        try:
            self.system_calls += 1
            self._call("nvmlSystemGetDriverVersion", buf, ctypes.c_uint(96))
            return buf.value.decode()
        except Exception:
            return ""

    def name(self, i):
        if not self.has_nvml(i):
            return self.sys.name(i)
        buf = ctypes.create_string_buffer(96)
        try:
            self._dev("nvmlDeviceGetName", i, buf, ctypes.c_uint(96))
            return buf.value.decode()
        except Exception:
            return ""

    def pci(self, i):
        """PCI address like 0000:0b:00.0, from sysfs (the GPU list's own order)."""
        return self.sys.pci(i)

    def mem(self, i):
        if not self.has_nvml(i):
            return None
        m = _Mem()
        try:
            self._dev("nvmlDeviceGetMemoryInfo", i, ctypes.byref(m))
            return {"total_mib": m.total / 1048576, "free_mib": m.free / 1048576, "used_mib": m.used / 1048576}
        except Exception:
            return None

    def link_max(self, i):
        """From sysfs (the GPU's maximum capped by the port's, read once); NVML only where sysfs has none."""
        gen, width = self.sys.link_max(i)
        if (gen is None or width is None) and self.has_nvml(i):
            gen = gen or self._uint("nvmlDeviceGetMaxPcieLinkGeneration", i)
            width = width or self._uint("nvmlDeviceGetMaxPcieLinkWidth", i)
        return gen, width

    def sample(self, i):
        """One METRICS row for GPU i (t_ns is taken in the middle of the reads). The link state and AER
        come from sysfs for every GPU; NVML adds util, memory, power, clock, temperature (and PCIe
        traffic where allowed) for the GPUs it may ask."""
        row = self.sys.sample(i)
        if not self.has_nvml(i):
            return row
        u = _Util()
        try:
            self._dev("nvmlDeviceGetUtilizationRates", i, ctypes.byref(u))
            util = u.gpu
        except Exception:
            util = None
        m = self.mem(i)
        t_ns = time.monotonic_ns()
        tx = rx = None
        if self.pcie_source[i] == "counter":
            c = self._read_counters(i)
            p = self._prev_ctr[i]
            self._prev_ctr[i] = c
            tx = counter_rate_kbs(p[0], c[0], c[2]) if (p and c) else None
            rx = counter_rate_kbs(p[1], c[1], c[2]) if (p and c) else None
        elif self.pcie_source[i] == "window":
            tx = self._uint("nvmlDeviceGetPcieThroughput", i, ctypes.c_int(0))  # KB/s, ~20 ms window
            rx = self._uint("nvmlDeviceGetPcieThroughput", i, ctypes.c_int(1))
        gen, width = row["pcie_gen"], row["pcie_width"]
        if gen is None or width is None:          # no sysfs answer: NVML's view of the link
            gen = self._uint("nvmlDeviceGetCurrPcieLinkGeneration", i)
            width = self._uint("nvmlDeviceGetCurrPcieLinkWidth", i)
        pw = self._uint("nvmlDeviceGetPowerUsage", i)
        clk = self._uint("nvmlDeviceGetClockInfo", i, ctypes.c_int(0))
        temp = self._uint("nvmlDeviceGetTemperature", i, ctypes.c_int(0))
        row.update({
            "t_ns": t_ns, "util_pct": util,
            "mem_used_mib": round(m["used_mib"], 1) if m else None,
            "pcie_tx_kbs": tx, "pcie_rx_kbs": rx, "pcie_gen": gen, "pcie_width": width,
            "power_w": round(pw / 1000.0, 2) if pw is not None else None,
            "clk_gr_mhz": clk, "temp_c": temp,
        })
        return row


def normalize_pci(bus_id):
    """'00000000:0b:00.0' -> '0000:0b:00.0' (lower case)."""
    s = bus_id.strip().lower()
    if ":" not in s:
        return s
    dom, rest = s.split(":", 1)
    return f"{int(dom, 16):04x}:{rest}"


def dri_prime_value(pci):
    """'0000:0b:00.0' -> 'pci-0000_0b_00_0' (format Mesa's device-select layer expects)."""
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
