# SPDX-License-Identifier: MIT
"""Live data: per-GPU samples from the bench runner's NVML sampler, and FPS from a run's frame CSV."""
import collections
import os
import sys
import threading
import time

from . import fileio, paths
from .strings import t

sys.path.insert(0, str(paths.repo_tools() / "bench"))
try:
    from o2gbench.nvml import Nvml, NvmlError, check_gpu1_interval, MIN_NVML_INTERVAL_MS   # tools/bench: the bench's own sampler
except ImportError:                             # app copied without the bench folder
    Nvml, NvmlError, check_gpu1_interval, MIN_NVML_INTERVAL_MS = None, RuntimeError, None, 5000


UNREAD = {k: -1 for k in ("util_pct", "mem_used_mib", "pcie_gen", "pcie_width", "pcie_tx_kbs", "pcie_rx_kbs",
                          "power_w", "clk_gr_mhz", "temp_c")}    # a GPU that is listed but not read
STALL_S = 5.0          # an NVML call busy longer than this: the GPU is treated as down
EXPECTED_GPUS = 2


def gpu_health(stop_set, busy_for, error, seen, failed, expected=EXPECTED_GPUS, busy_gpu=None, gpu1_in_vm=False):
    """State of the GPUs for the Live page: (state, text). state: ok | stop | down | nodata | vm.
    vm: GPU1 is handed to a virtual machine (GPU1_IN_VM); only GPU0 is expected then.
    Pure function so it can be tested without a GPU."""
    if stop_set:
        return ("stop", t("gpu.stopped"))
    if busy_for is not None and busy_for > STALL_S:
        if busy_gpu is None:
            return ("down", t("gpu.stalled_any", seconds=int(busy_for)))
        return ("down", t("gpu.stalled", gpu=busy_gpu, seconds=int(busy_for)))
    if failed:
        names = ", ".join(f"GPU{i}" for i in sorted(failed))
        return ("down", t("gpu.no_answer", names=names))
    if gpu1_in_vm:                         # only GPU0 is expected; this outranks "no data" and "only 1 of 2"
        return ("vm", t("gpu.gpu1_in_vm"))
    if error:
        return ("nodata", error)
    if 0 < seen < expected:
        return ("down", t("gpu.missing", seen=seen, expected=expected))
    return ("ok", "")


class GpuSampler:
    """Background thread: one sample per GPU every `interval` s; calls on_sample(list of dicts).

    Every NVML call (opening it included) happens on this thread, so a GPU stuck in the driver can
    never freeze the window; `busy_for()` tells how long the current call has been waiting. While the
    stop file exists (stop_file() returns its path), no NVML call is made at all.

    NVML policy (docs/nvml-policy.md): GPU0 through NVML; GPU1 gets no NVML call unless gpu1_nvml_ms is
    given (at least the bench's MIN_NVML_INTERVAL_MS, 5 s), and then at most once per that interval. Without
    it GPU1's card shows "not measured" (-1); by default nothing of it is read at all (see "No polling" below), and
    rest; its rows say nvml=False.

    While the GPU1_IN_VM file exists (vm_file() returns its path), GPU1 belongs to a virtual machine: the
    sampler drops what it had open and opens again for GPU0 alone (factory(gpu0_only=True)): GPU1 is not
    listed, no file of it in sysfs is read, no NVML call names it. When the file goes, it opens both again.
    One-GPU mode (one_gpu() true) opens for GPU0 alone the same way, and one GPU is then all that is expected.

    No polling of GPU1 (gpu1_poll False, the default): a GPU other than GPU0 without NVML is listed when the
    sampler opens (its class and vendor files) and then not read again: no link, AER or other device file of
    it, every round or ever, until the sampler opens again. Its rows say polled=False. The GPU guard is
    the only thing that checks it. gpu1_poll=True ($O2G_GPU1_SYSFS=1) brings back the old link-only reading
    from sysfs, once per round."""

    def __init__(self, on_sample, interval=1.0, stop_file=lambda: "", nvml_factory=None, gpu1_nvml_ms=0,
                 vm_file=lambda: "", one_gpu=lambda: False, gpu1_poll=False):
        self.on_sample = on_sample
        self.interval = interval
        self.stop_file = stop_file
        self.vm_file = vm_file
        self.one_gpu = one_gpu     # one-GPU mode (Settings): GPU0 alone, as with GPU1_IN_VM but no "vm" state
        self.gpu1_poll = bool(gpu1_poll)
        self._vm = False
        why = check_gpu1_interval(gpu1_nvml_ms) if check_gpu1_interval else None
        if why:
            raise ValueError(why)
        self.gpu1_nvml_ms = gpu1_nvml_ms or 0
        if nvml_factory is not None:
            self.factory = nvml_factory
        elif Nvml is not None and self.gpu1_nvml_ms:
            self.factory = lambda **kw: Nvml(gpu1_nvml=True, **kw)
        else:
            self.factory = Nvml
        self.error = "" if self.factory is not None else t("gpu.no_bench")
        self.static = []
        self.failed = set()
        self.paused = False
        self._busy_since = None
        self.busy_gpu = None
        self._stop = threading.Event()
        self._emitting = threading.RLock()  # held while a sample is handed over; stop() waits for it
        self._t = None
        self.nv = None
        self._next = {}    # GPU index -> monotonic time of its next NVML sample (GPUs other than GPU0)
        self._last = {}    # GPU index -> its last row, shown between its NVML samples

    def nvml_calls(self):
        """NVML functions called so far, per GPU: {"0": n, "1": n, ..., "system": n} (system: calls that name
        no GPU, such as init). None while NVML has not been loaded. Reads the wrapper's counters only."""
        f = getattr(self.nv, "nvml_calls", None)
        return dict(f()) if f else None

    def stop_set(self):
        return fileio.marker_set(self.stop_file())

    def vm_set(self):
        return fileio.marker_set(self.vm_file())

    def busy_for(self, now=None):
        b = self._busy_since
        return None if b is None else (now or time.monotonic()) - b

    def gpu0_only(self):
        return self.vm_set() or bool(self.one_gpu())

    def health(self, now=None):
        vm = self.vm_set()
        one = bool(self.one_gpu())
        # GPU1_IN_VM just removed: the GPUs listed are still GPU0 alone until the thread opens both again (one
        # round); that is not "only 1 of 2 GPUs", so no false "GPU down" alert meanwhile
        seen = 0 if self._vm and not self.gpu0_only() else len(self.static)
        return gpu_health(self.stop_set(), self.busy_for(now), self.error, seen, self.failed,
                          expected=1 if one else EXPECTED_GPUS, busy_gpu=self.busy_gpu, gpu1_in_vm=vm)

    def start(self):
        if self.factory is not None and not self._t:
            self._t = threading.Thread(target=self._loop, daemon=True, name="gpu-sampler")
            self._t.start()

    def stop(self):
        """After this returns, on_sample is not running and will not be called again, so its receiver can be
        deleted at once. (on_sample is a queued signal's emit: it only posts an event, never waits for the
        caller's thread, so waiting for it here cannot hang.)"""
        self._stop.set()
        with self._emitting:
            pass

    def _emit(self, rows):
        """Hand rows to on_sample, unless the sampler was stopped: its receiver (the app's backend) may be
        deleted right after stop(), while this thread still finishes its last read."""
        with self._emitting:                 # checked and handed over in one step: stop() cannot slip in between
            if self._stop.is_set():
                return
            self.on_sample(rows)

    def _call(self, fn, *a):
        self._busy_since = time.monotonic()
        try:
            return fn(*a)
        finally:
            self._busy_since = None

    def _open(self):
        try:
            vm = self._vm
            self.nv = self._call(lambda: self.factory(gpu0_only=True) if vm else self.factory())
            static = []
            n = self._call(self.nv.count)
            for i in range(min(n, 1) if vm else n):         # GPU1 in a VM: never asked, even by a factory that lists it
                has = getattr(self.nv, "has_nvml", None)
                nvml = bool(has(i)) if has else True
                if i != 0 and not nvml and not self.gpu1_poll:
                    # not polled: the listing only (address, from the GPU list), no file or call about it
                    static.append({"index": i, "name": "", "pci": self._call(self.nv.pci, i), "vram_total_mib": 0,
                                   "max_gen": 0, "max_width": 0, "nvml": False, "polled": False})
                    continue
                m = self._call(self.nv.mem, i) or {}
                gen, width = self._call(self.nv.link_max, i)
                static.append({"index": i, "name": self._call(self.nv.name, i), "pci": self._call(self.nv.pci, i),
                               "vram_total_mib": round(m.get("total_mib", 0)),
                               "max_gen": gen or 0, "max_width": width or 0,
                               "nvml": nvml, "polled": True})
            self.static, self.error = static, ""
            self._emit([dict(st, util_pct=-1, mem_used_mib=-1) for st in static])   # cards show at once
        except Exception as e:
            self.nv, self.error = None, t("gpu.no_nvml", reason=e)

    def _loop(self):
        try:
            os.nice(10)
        except (OSError, AttributeError):      # Windows has no os.nice: the thread runs at normal priority
            pass
        while not self._stop.is_set():
            t0 = time.monotonic()
            if self.stop_set():
                if not self.paused:
                    self.paused = True
                    self._emit([dict(st, util_pct=-1, mem_used_mib=-1, paused=True) for st in self.static])
                self._stop.wait(self.interval)
                continue
            self.paused = False
            vm = self.gpu0_only()
            if vm != self._vm:                     # GPU0 alone (GPU1 in a VM, one-GPU mode), or back: open again
                self._vm = vm
                self.nv, self.static, self._last, self._next, self.failed = None, [], {}, {}, set()
                self._emit([])
            if self.nv is None:
                self._open()
                if self.nv is None:
                    self._stop.wait(5.0)
                    continue
            rows, failed = [], set()
            now = time.monotonic()
            for st in self.static:
                i = st["index"]
                if st.get("polled") is False:          # GPU1 not polled: shown from its listing only
                    rows.append(dict(st, **UNREAD))
                    continue
                if i != 0 and st["nvml"] and i in self._last and now < self._next.get(i, 0):
                    rows.append(self._last[i])     # GPU1's NVML interval has not passed: its last reading
                    continue
                if i != 0 and st["nvml"]:
                    self._next[i] = now + max(self.gpu1_nvml_ms / 1000.0, self.interval)
                try:
                    self.busy_gpu = st["index"]
                    s = self._call(self.nv.sample, st["index"])
                    self.busy_gpu = None
                    rows.append({**st, **{k: (v if v is not None else -1) for k, v in s.items()}})
                    self._last[i] = rows[-1]
                except Exception:          # one bad read must not stop the sampler; the card says so
                    self.busy_gpu = None
                    failed.add(st["index"])
                    rows.append(dict(st, util_pct=-1, mem_used_mib=-1, down=True))
            self.failed = failed
            self._emit(rows)
            self._stop.wait(max(0.05, self.interval - (time.monotonic() - t0)))


class FramesTail:
    """Reads new rows of a frame CSV (frame,present_ns,gpu,...) from where it stopped last time."""

    def __init__(self, path, keep=4000):
        self.path = path
        self.pos = 0
        self.cols = None
        self.partial = ""
        self.frames = collections.deque(maxlen=keep)   # (present_ns, gpu)
        self.total = 0

    def poll(self):
        try:
            with fileio.open_regular(self.path) as f:
                f.seek(self.pos)
                chunk = f.read(4 << 20)
                self.pos = f.tell()
        except OSError:
            return 0
        if not chunk:
            return 0
        text = self.partial + chunk.decode(errors="replace")
        lines = text.split("\n")
        self.partial = lines.pop()
        n = 0
        for line in lines:
            line = line.strip()
            if not line:
                continue
            if self.cols is None:
                self.cols = line.split(",")
                if "present_ns" not in self.cols:
                    self.cols = None
                    return n
                continue
            parts = line.split(",")
            try:
                ts = int(parts[self.cols.index("present_ns")])
                g = int(parts[self.cols.index("gpu")]) if "gpu" in self.cols else -1
            except (ValueError, IndexError):
                continue
            self.frames.append((ts, g))
            self.total += 1
            n += 1
        return n

    def stats(self, graph_points=240):
        """FPS over the last 1 s, average and 1 % low over the last 5 s (ending at the newest frame)."""
        fr = self.frames
        out = {"frames": self.total, "fps": 0.0, "avg_ms": 0.0, "low1_fps": 0.0, "max_ms": 0.0,
               "graph": [], "share": [], "has_frames": len(fr) > 1}
        if len(fr) < 2:
            return out
        last = fr[-1][0]
        win1 = [ts for ts, _ in fr if ts >= last - 1_000_000_000]
        recent = [(ts, g) for ts, g in fr if ts >= last - 5_000_000_000]
        if len(win1) > 1:
            out["fps"] = (len(win1) - 1) / ((win1[-1] - win1[0]) / 1e9) if win1[-1] > win1[0] else 0.0
        iv = [(recent[i][0] - recent[i - 1][0]) / 1e6 for i in range(1, len(recent))]
        if iv:
            out["avg_ms"] = sum(iv) / len(iv)
            srt = sorted(iv)
            p99 = srt[min(len(srt) - 1, int(len(srt) * 0.99))]
            out["low1_fps"] = 1000.0 / p99 if p99 > 0 else 0.0
            out["max_ms"] = srt[-1]
        allv = [(fr[i][0] - fr[i - 1][0]) / 1e6 for i in range(max(1, len(fr) - graph_points), len(fr))]
        out["graph"] = [round(v, 3) for v in allv]
        counts = collections.Counter(g for _, g in recent)
        tot = sum(counts.values())
        out["share"] = [{"gpu": g, "pct": 100.0 * c / tot} for g, c in sorted(counts.items())]
        return out


def frame_summary(path, limit=2_000_000):
    """Whole-run frame figures from a frame CSV (frame,present_ns,gpu,...): frames, average FPS,
    1 % low FPS (from the 99th-percentile frame time, as on the Live page), worst frame time and
    each GPU's share of frames. Empty dict when there is no usable file."""
    return _summary_from_file(path, limit)


LINE_MAX = 4096                 # a frame line is a few dozen bytes; a longer one is not a frame line
SUMMARY_MAX_BYTES = 1 << 30     # 1 GiB of frame log is many hours of frames; past that, the summary is not made


def _summary_from_file(path, limit):
    """Only whole, well-formed lines count: a line cut off at the end of the file (a run that was killed), a line
    with another number of columns than the header, and a time that does not move forward are left out, so a
    damaged frame log gives fewer frames, never made-up ones. A file that is not a regular file, or larger than
    SUMMARY_MAX_BYTES, gives no summary."""
    import array
    try:
        f = fileio.open_regular(path)
    except OSError:
        return {}
    iv, counts = array.array("d"), collections.Counter()
    first = last = None
    cols = None
    with f:
        try:
            if os.fstat(f.fileno()).st_size > SUMMARY_MAX_BYTES:
                return {}
        except OSError:
            return {}
        while True:
            raw = f.readline(LINE_MAX + 1)
            if not raw:
                break
            if not raw.endswith(b"\n"):
                if len(raw) > LINE_MAX:                   # an overlong line: skip the rest of it
                    while raw and not raw.endswith(b"\n"):
                        raw = f.readline(LINE_MAX + 1)
                continue                                  # (or the last line, cut off)
            line = raw.decode("utf-8", "replace").strip()
            if not line:
                continue
            parts = line.split(",")
            if cols is None:
                if "present_ns" not in parts:
                    return {}
                cols = (parts.index("present_ns"), parts.index("gpu") if "gpu" in parts else -1, len(parts))
                continue
            if len(parts) != cols[2]:
                continue
            try:
                ts = int(parts[cols[0]])
                g = int(parts[cols[1]]) if cols[1] >= 0 else -1
            except (ValueError, IndexError):
                continue
            if not 0 <= ts < 1 << 63 or (last is not None and ts <= last) or g < -1 or g > 64:
                continue
            if last is not None and len(iv) < limit:
                iv.append((ts - last) / 1e6)
            first = ts if first is None else first
            last = ts
            counts[g] += 1
    n = sum(counts.values())
    if n < 2 or last <= first:
        return {"frames": n} if n else {}
    srt = sorted(iv)
    p99 = srt[min(len(srt) - 1, int(len(srt) * 0.99))]
    return {"frames": n, "avg_fps": round((n - 1) / ((last - first) / 1e9), 2),
            "low1_fps": round(1000.0 / p99, 2) if p99 > 0 else 0.0, "max_ms": round(srt[-1], 3),
            "share": [{"gpu": g, "pct": round(100.0 * c / n, 1)} for g, c in sorted(counts.items()) if g >= 0]}
