"""Live data: per-GPU samples from the bench runner's NVML sampler, and FPS from a run's frame CSV."""
import collections
import os
import sys
import threading
import time

from . import paths

sys.path.insert(0, str(paths.repo_tools() / "bench"))
try:
    from o2gbench.nvml import Nvml, NvmlError   # tools/bench: same sampler the testers use
except ImportError:                             # app copied without the bench folder
    Nvml, NvmlError = None, RuntimeError


STALL_S = 5.0          # an NVML call busy longer than this: the GPU is treated as down
EXPECTED_GPUS = 2


def gpu_health(stop_set, busy_for, error, seen, failed, expected=EXPECTED_GPUS, busy_gpu=None):
    """State of the GPUs for the Live page: (state, text). state: ok | stop | down | nodata.
    Pure function so it can be tested without a GPU."""
    if stop_set:
        return ("stop", "GPU work is stopped: GPU_STOP is set. GPU readings are paused and no run "
                        "starts until it is removed.")
    if busy_for is not None and busy_for > STALL_S:
        who = f"GPU{busy_gpu}" if busy_gpu is not None else "A GPU"
        return ("down", f"{who} stopped answering ({int(busy_for)} s without a reply). It may be down; "
                        "readings are on hold and no run should start.")
    if failed:
        names = ", ".join(f"GPU{i}" for i in sorted(failed))
        return ("down", f"{names} does not answer. It may be down; no run should start.")
    if error:
        return ("nodata", error)
    if 0 < seen < expected:
        return ("down", f"Only {seen} of {expected} GPUs are visible. The other one may be down.")
    return ("ok", "")


class GpuSampler:
    """Background thread: one sample per GPU every `interval` s; calls on_sample(list of dicts).

    Every NVML call (opening it included) happens on this thread, so a GPU stuck in the driver can
    never freeze the window; `busy_for()` tells how long the current call has been waiting. While the
    stop file exists (stop_file() returns its path), no NVML call is made at all."""

    def __init__(self, on_sample, interval=1.0, stop_file=lambda: "", nvml_factory=None):
        self.on_sample = on_sample
        self.interval = interval
        self.stop_file = stop_file
        self.factory = nvml_factory if nvml_factory is not None else Nvml
        self.error = "" if self.factory is not None else "GPU data needs tools/bench next to the app."
        self.static = []
        self.failed = set()
        self.paused = False
        self._busy_since = None
        self.busy_gpu = None
        self._stop = threading.Event()
        self._t = None
        self.nv = None

    def stop_set(self):
        f = self.stop_file()
        return bool(f) and os.path.exists(f)

    def busy_for(self, now=None):
        b = self._busy_since
        return None if b is None else (now or time.monotonic()) - b

    def health(self, now=None):
        return gpu_health(self.stop_set(), self.busy_for(now), self.error, len(self.static), self.failed,
                          busy_gpu=self.busy_gpu)

    def start(self):
        if self.factory is not None and not self._t:
            self._t = threading.Thread(target=self._loop, daemon=True, name="gpu-sampler")
            self._t.start()

    def stop(self):
        self._stop.set()

    def _call(self, fn, *a):
        self._busy_since = time.monotonic()
        try:
            return fn(*a)
        finally:
            self._busy_since = None

    def _open(self):
        try:
            self.nv = self._call(self.factory)
            static = []
            for i in range(self._call(self.nv.count)):
                m = self._call(self.nv.mem, i) or {}
                gen, width = self._call(self.nv.link_max, i)
                static.append({"index": i, "name": self._call(self.nv.name, i), "pci": self._call(self.nv.pci, i),
                               "vram_total_mib": round(m.get("total_mib", 0)),
                               "max_gen": gen or 0, "max_width": width or 0})
            self.static, self.error = static, ""
            self.on_sample([dict(st, util_pct=-1, mem_used_mib=-1) for st in static])   # cards show at once
        except Exception as e:
            self.nv, self.error = None, f"No NVIDIA GPU data ({e})."

    def _loop(self):
        try:
            os.nice(10)
        except OSError:
            pass
        while not self._stop.is_set():
            t0 = time.monotonic()
            if self.stop_set():
                if not self.paused:
                    self.paused = True
                    self.on_sample([dict(st, util_pct=-1, mem_used_mib=-1, paused=True) for st in self.static])
                self._stop.wait(self.interval)
                continue
            self.paused = False
            if self.nv is None:
                self._open()
                if self.nv is None:
                    self._stop.wait(5.0)
                    continue
            rows, failed = [], set()
            for st in self.static:
                try:
                    self.busy_gpu = st["index"]
                    s = self._call(self.nv.sample, st["index"])
                    self.busy_gpu = None
                    rows.append({**st, **{k: (v if v is not None else -1) for k, v in s.items()}})
                except Exception:          # one bad read must not stop the sampler; the card says so
                    self.busy_gpu = None
                    failed.add(st["index"])
                    rows.append(dict(st, util_pct=-1, mem_used_mib=-1, down=True))
            self.failed = failed
            self.on_sample(rows)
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
            with open(self.path, "rb") as f:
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
                t = int(parts[self.cols.index("present_ns")])
                g = int(parts[self.cols.index("gpu")]) if "gpu" in self.cols else -1
            except (ValueError, IndexError):
                continue
            self.frames.append((t, g))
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
        win1 = [t for t, _ in fr if t >= last - 1_000_000_000]
        recent = [(t, g) for t, g in fr if t >= last - 5_000_000_000]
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


def _summary_from_file(path, limit):
    import array
    try:
        f = open(path, "r", errors="replace")
    except OSError:
        return {}
    iv, counts = array.array("d"), collections.Counter()
    first = last = None
    cols = None
    with f:
        for line in f:
            line = line.strip()
            if not line:
                continue
            parts = line.split(",")
            if cols is None:
                if "present_ns" not in parts:
                    return {}
                cols = (parts.index("present_ns"), parts.index("gpu") if "gpu" in parts else -1)
                continue
            try:
                ts = int(parts[cols[0]])
                g = int(parts[cols[1]]) if cols[1] >= 0 else -1
            except (ValueError, IndexError):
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
