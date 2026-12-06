"""Overlay data model (docs/overlay-design.md, option C): design-to-code step, no in-game drawing.

The render build writes one record per presented frame to the frame CSV (`frame,present_ns,gpu`, plus
optional columns such as `present_call_ns`, `gpu_done_ns` and a copy time). This module turns that feed
into what an out-of-game overlay panel shows: FPS, frame times with the GPU of each frame, each GPU's
share, the copy time when the build reports one, the GPUs' load when a sampler provides it, and the mode.
Nothing here hooks a game, injects code or loads a Vulkan layer; it reads records and computes numbers.
A field the feed does not carry is None ("not measured"), never a guess.
"""
import collections
from dataclasses import dataclass
from typing import Optional

WINDOW_S = 5.0            # statistics over the last 5 s, like the Live page
GRAPH_POINTS = 240        # frame intervals kept for the graph (4 s at 60 FPS)
STALE_S = 1.0             # no frame for this long: the feed is stale (game paused, ended or hung)
COPY_COLUMNS = ("copy_ns", "wait_copy_ns")   # copy time across PCIe, when the build writes it


@dataclass
class FrameRecord:
    frame: int
    present_ns: int
    gpu: int = -1                         # -1: the feed has no GPU column
    present_call_ns: Optional[int] = None
    gpu_done_ns: Optional[int] = None
    copy_ns: Optional[int] = None


class FeedParser:
    """Reads frame CSV lines (header first) into FrameRecords; unknown columns are ignored."""

    def __init__(self):
        self.cols = None

    def header(self, line):
        cols = [c.strip() for c in line.strip().split(",")]
        if "frame" not in cols or "present_ns" not in cols:
            raise ValueError("not a frame feed: needs frame and present_ns columns")
        self.cols = {c: i for i, c in enumerate(cols)}

    def _int(self, parts, name):
        i = self.cols.get(name)
        if i is None or i >= len(parts) or parts[i].strip() == "":
            return None
        return int(parts[i])

    def line(self, line):
        """A FrameRecord, or None for a blank or broken line."""
        line = line.strip()
        if not line:
            return None
        if self.cols is None:
            self.header(line)
            return None
        parts = line.split(",")
        try:
            copy = None
            for c in COPY_COLUMNS:
                copy = self._int(parts, c) if copy is None else copy
            gpu = self._int(parts, "gpu")
            return FrameRecord(frame=self._int(parts, "frame"), present_ns=self._int(parts, "present_ns"),
                               gpu=-1 if gpu is None else gpu,
                               present_call_ns=self._int(parts, "present_call_ns"),
                               gpu_done_ns=self._int(parts, "gpu_done_ns"), copy_ns=copy)
        except (ValueError, TypeError):
            return None


def _pct(sorted_vals, p):
    return sorted_vals[min(len(sorted_vals) - 1, int(len(sorted_vals) * p))]


class OverlayModel:
    """Rolling state for one run. add() frames as they arrive; snapshot() gives what the panel draws."""

    def __init__(self, enabled=True, split="", pacer="", window_s=WINDOW_S, expected_gpus=2):
        self.enabled = enabled
        self.split = split
        self.pacer = pacer
        self.window_ns = int(window_s * 1e9)
        self.expected_gpus = expected_gpus
        self.frames = collections.deque()
        self.total = 0
        self.gpus = []                    # [{index, util_pct, vram_used_mib, vram_total_mib}] from a sampler

    def add(self, rec):
        if self.frames and rec.present_ns <= self.frames[-1].present_ns:
            return False                  # out of order or repeated: ignored, the feed is append-only
        self.frames.append(rec)
        self.total += 1
        cut = rec.present_ns - self.window_ns
        while self.frames and self.frames[0].present_ns < cut:
            self.frames.popleft()
        return True

    def set_gpus(self, rows):
        """GPU readings from the app's sampler (NVML on its own thread) or None when not available."""
        self.gpus = [{"index": r.get("index"), "util_pct": r.get("util_pct"),
                      "vram_used_mib": r.get("vram_used_mib"), "vram_total_mib": r.get("vram_total_mib")}
                     for r in (rows or [])]

    def mode(self):
        if not self.enabled:
            return "off"
        if len(self.frames) < 2:
            return "waiting"              # on, but too few frames to tell one GPU from two
        seen = {f.gpu for f in self.frames if f.gpu >= 0}
        return "afr" if len(seen) >= 2 else "single"

    def snapshot(self, now_ns=None):
        fr = list(self.frames)
        out = {"mode": self.mode(), "split": self.split, "pacer": self.pacer, "frames_total": self.total,
               "fps": None, "frame_ms": None, "low1_fps": None, "worst_ms": None, "graph": [],
               "share": [], "copy_ms": None, "gpus": self.gpus, "stale": True}
        if now_ns is not None and fr:
            out["stale"] = now_ns - fr[-1].present_ns > STALE_S * 1e9
        elif fr:
            out["stale"] = False
        if len(fr) < 2:
            return out
        iv = [(b.present_ns - a.present_ns) / 1e6 for a, b in zip(fr, fr[1:])]
        span_s = (fr[-1].present_ns - fr[0].present_ns) / 1e9
        srt = sorted(iv)
        p99 = _pct(srt, 0.99)
        out["fps"] = round((len(fr) - 1) / span_s, 1) if span_s > 0 else None
        out["frame_ms"] = round(sum(iv) / len(iv), 2)
        out["low1_fps"] = round(1000.0 / p99, 1) if p99 > 0 else None
        out["worst_ms"] = round(srt[-1], 2)
        tail = list(zip(iv, fr[1:]))[-GRAPH_POINTS:]
        out["graph"] = [{"ms": round(ms, 3), "gpu": f.gpu} for ms, f in tail]
        counts = collections.Counter(f.gpu for f in fr if f.gpu >= 0)
        n = sum(counts.values())
        if n:
            out["share"] = [{"gpu": g, "pct": round(100.0 * counts.get(g, 0) / n, 1)}
                            for g in range(max(self.expected_gpus, max(counts) + 1))]
        copies = [f.copy_ns / 1e6 for f in fr if f.copy_ns is not None]
        if copies:
            out["copy_ms"] = {"avg": round(sum(copies) / len(copies), 3), "max": round(max(copies), 3)}
        return out


def fake_frames(n, fps=60.0, split=(2, 3), start_ns=1_000_000_000, spike_every=0, spike_ms=0.0, copy_ms=None):
    """Deterministic synthetic frames for tests and previews: GPUs alternate by `split`, an optional
    slow frame every `spike_every` frames, an optional constant copy time. CPU only."""
    pattern = [0] * split[0] + [1] * split[1]
    step = int(1e9 / fps)
    t, out = start_ns, []
    for i in range(n):
        t += step + (int(spike_ms * 1e6) if spike_every and i and i % spike_every == 0 else 0)
        out.append(FrameRecord(frame=i, present_ns=t, gpu=pattern[i % len(pattern)],
                               copy_ns=int(copy_ms * 1e6) if copy_ms is not None else None))
    return out
