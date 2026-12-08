# SPDX-License-Identifier: MIT
"""Overlay data model (docs/overlay-design.md, option C): design-to-code step, no in-game drawing.

The render build writes one record per presented frame to the frame CSV (`frame,present_ns,gpu`, plus
optional columns such as `present_call_ns`, `gpu_done_ns` and a copy time). This module turns that feed
into what an out-of-game overlay panel shows: FPS, frame times with the GPU of each frame, each GPU's
share, the copy time when the build reports one, the GPUs' load when a sampler provides it, and the mode.
Nothing here hooks a game, injects code or loads a Vulkan layer; it reads records and computes numbers.
A field the feed does not carry is None ("not measured"), never a guess.
"""
import collections
import os
import time
from dataclasses import dataclass
from typing import Optional

from . import fileio

WINDOW_S = 5.0            # statistics over the last 5 s, like the Live page
GRAPH_POINTS = 240        # frame intervals kept for the graph (4 s at 60 FPS)
STALE_S = 1.0             # no frame for this long: the feed is stale (game paused, ended or hung)
COPY_COLUMNS = ("copy_ns", "wait_copy_ns")   # copy time across PCIe, when the build writes it
MAX_GPU_INDEX = 64       # GPU indexes above this in a feed are treated as corrupt (no gap fill in the share)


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
            frame, present = self._int(parts, "frame"), self._int(parts, "present_ns")
            if frame is None or present is None:
                return None                   # a row without its frame number or time is broken
            return FrameRecord(frame=frame, present_ns=present,
                               gpu=-1 if gpu is None else gpu,
                               present_call_ns=self._int(parts, "present_call_ns"),
                               gpu_done_ns=self._int(parts, "gpu_done_ns"), copy_ns=copy)
        except (ValueError, TypeError):
            return None


class FeedTail:
    """Follows a growing frame CSV and feeds an OverlayModel.

    Handles what a live file does: a last line still being written (kept until its newline arrives),
    a file truncated in place or replaced by a new one (inode change; reading starts over and the model
    is cleared), and a file that does not exist yet. Reads at most `chunk` bytes per poll.
    """

    def __init__(self, path, model, chunk=4 << 20):
        self.path = path
        self.model = model
        self.chunk = chunk
        self.pos = 0
        self.ino = None
        self.partial = b""
        self.parser = FeedParser()
        self.resets = 0
        self.bad_lines = 0
        self.last_new = None

    def _restart(self):
        self.pos = 0
        self.partial = b""
        self.parser = FeedParser()
        self.model.reset()
        self.resets += 1

    def poll(self):
        """Read what was appended since the last poll; returns the number of new frame records."""
        try:
            st = os.stat(self.path)
        except OSError:
            return 0
        if self.ino is not None and (st.st_ino != self.ino or st.st_size < self.pos):
            self._restart()                       # replaced or truncated: start over
        self.ino = st.st_ino
        if st.st_size == self.pos:
            return 0
        try:
            with fileio.open_regular(self.path) as f:
                f.seek(self.pos)
                data = f.read(self.chunk)
                self.pos = f.tell()
        except OSError:
            return 0
        data = self.partial + data
        lines = data.split(b"\n")
        self.partial = lines.pop()                # no newline yet: maybe half a line, wait for the rest
        if len(self.partial) > self.chunk:        # a whole chunk without a newline is no frame line
            self.partial = b""
            self.bad_lines += 1
        n = 0
        for raw in lines:
            text = raw.decode("utf-8", "replace")
            was_header = self.parser.cols is None and text.strip() != ""
            try:
                rec = self.parser.line(text)
            except ValueError:                    # not a frame feed header
                self.bad_lines += 1
                continue
            if rec is None:
                if text.strip() and not was_header:
                    self.bad_lines += 1           # a broken line is skipped, the feed goes on
                continue
            if self.model.add(rec):
                n += 1
        if n:
            self.last_new = time.monotonic()
        return n

    def idle_s(self, now=None):
        """Seconds since the last new frame arrived (receipt time, not the frame clock); inf if none yet."""
        if self.last_new is None:
            return float("inf")
        return (now if now is not None else time.monotonic()) - self.last_new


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
        self.gpu_note = ""                # why GPU readings are missing (e.g. GPU_STOP is set)

    def reset(self):
        self.frames.clear()
        self.total = 0

    def add(self, rec):
        if self.frames and rec.present_ns <= self.frames[-1].present_ns:
            return False                  # out of order or repeated: ignored, the feed is append-only
        self.frames.append(rec)
        self.total += 1
        cut = rec.present_ns - self.window_ns
        while self.frames and self.frames[0].present_ns < cut:
            self.frames.popleft()
        return True

    def set_gpus(self, rows, note=""):
        """GPU readings from the app's sampler (NVML on its own thread); `note` says why there are none."""
        self.gpu_note = note
        def val(v):
            return None if v is None or v < 0 else v       # the sampler uses -1 for "no reading"
        self.gpus = [{"index": r.get("index"), "util_pct": val(r.get("util_pct")),
                      "vram_used_mib": val(r.get("vram_used_mib", r.get("mem_used_mib"))),
                      "vram_total_mib": val(r.get("vram_total_mib"))}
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
               "share": [], "copy_ms": None, "gpus": self.gpus, "gpu_note": self.gpu_note, "stale": True}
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
            top = max(counts)
            idx = (range(max(self.expected_gpus, top + 1)) if top < MAX_GPU_INDEX
                   else sorted(set(range(self.expected_gpus)) | set(counts)))  # a corrupt index: no huge gap fill
            out["share"] = [{"gpu": g, "pct": round(100.0 * counts.get(g, 0) / n, 1)} for g in idx]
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
