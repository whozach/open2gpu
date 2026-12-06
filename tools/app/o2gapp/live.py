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


class GpuSampler:
    """Background thread: one sample per GPU every `interval` s; calls on_sample(list of dicts)."""

    def __init__(self, on_sample, interval=1.0):
        self.on_sample = on_sample
        self.interval = interval
        self.error = ""
        self.static = []
        self._stop = threading.Event()
        self._t = None
        self.nv = None
        if Nvml is None:
            self.error = "GPU data needs tools/bench next to the app."
            return
        try:
            self.nv = Nvml()
        except NvmlError as e:
            self.error = f"No NVIDIA GPU data ({e})."
            return
        for i in range(self.nv.count()):
            m = self.nv.mem(i) or {}
            gen, width = self.nv.link_max(i)
            self.static.append({"index": i, "name": self.nv.name(i), "pci": self.nv.pci(i),
                                "vram_total_mib": round(m.get("total_mib", 0)),
                                "max_gen": gen or 0, "max_width": width or 0})

    def start(self):
        if self.nv and not self._t:
            self._t = threading.Thread(target=self._loop, daemon=True, name="gpu-sampler")
            self._t.start()

    def stop(self):
        self._stop.set()

    def _loop(self):
        try:
            os.nice(10)
        except OSError:
            pass
        while not self._stop.is_set():
            t0 = time.monotonic()
            rows = []
            for st in self.static:
                try:
                    s = self.nv.sample(st["index"])
                except Exception:          # one bad read must not stop the sampler
                    continue
                rows.append({**st, **{k: (v if v is not None else -1) for k, v in s.items()}})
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
