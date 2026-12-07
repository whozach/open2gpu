# SPDX-License-Identifier: MIT
"""Frame-time readers. Everything is turned into one shape: Frames(present_ns, gpu, absolute, source).

Supported inputs (auto-detected from the header):
  o2g       METRICS.md frame CSV `frame,present_ns,gpu[,extra...]` written by our test programs (afrtest,
            linktest, the DXVK fork). present_ns is CLOCK_MONOTONIC, so it lines up with GPU samples.
  gpuload   the baseline harness CSV `frame,t_ms,frame_ms[,gpu_ms]` (per-frame ms).
  mangohud  MangoHud log (`fps,frametime,...` table after a system-info header; frametime in ms).
  plain     one frame time in ms per line.
For per-frame-ms sources the timestamps are rebuilt from a cumulative sum, so they are relative
(absolute=False) and the GPU column is unknown (-1) unless the caller passes the pinned GPU.
"""
import csv
import io


class Frames:
    def __init__(self, present_ns, gpu, absolute, source):
        self.present_ns = present_ns
        self.gpu = gpu
        self.absolute = absolute
        self.source = source

    def __len__(self):
        return len(self.present_ns)

    def intervals_ms(self):
        p = self.present_ns
        return [(p[i] - p[i - 1]) / 1e6 for i in range(1, len(p))]

    def window(self, t0_ns=None, t1_ns=None):
        """Keep frames with t0 <= present_ns <= t1 (None = open end)."""
        keep = [i for i, t in enumerate(self.present_ns)
                if (t0_ns is None or t >= t0_ns) and (t1_ns is None or t <= t1_ns)]
        return Frames([self.present_ns[i] for i in keep], [self.gpu[i] for i in keep], self.absolute, self.source)

    def skip_seconds(self, s):
        if not self.present_ns or s <= 0:
            return self
        return self.window(self.present_ns[0] + int(s * 1e9), None)

    def write_metrics_csv(self, path):
        with open(path, "w") as f:
            f.write("frame,present_ns,gpu\n")
            for i, (t, g) in enumerate(zip(self.present_ns, self.gpu)):
                f.write(f"{i},{t},{g}\n")


def detect_format(lines):
    head = [l.strip() for l in lines[:6]]
    if head and head[0].startswith("frame,present_ns"):
        return "o2g"
    if head and head[0].startswith("frame,t_ms,frame_ms"):
        return "gpuload"
    if any(l.startswith("fps,frametime") for l in head):
        return "mangohud"
    return "plain"


def _from_ms(ms, gpu, source):
    t, out = 0, [0]
    for v in ms:
        t += int(round(v * 1e6))
        out.append(t)
    return Frames(out, [gpu] * len(out), False, source)


def parse_text(text, fmt="auto", gpu=-1):
    """Frames from a frame log's text; ValueError for input that is not a readable frame log."""
    try:
        return _parse_text(text, fmt, gpu)
    except (csv.Error, OverflowError) as e:   # e.g. a field past the csv module's limit, an inf frame time
        raise ValueError(f"not a readable frame log: {e}") from None


def _parse_text(text, fmt, gpu):
    lines = text.splitlines()
    if fmt == "auto":
        fmt = detect_format(lines)
    if fmt == "o2g":
        rows = list(csv.DictReader(io.StringIO(text)))
        pairs = []
        for r in rows:
            try:
                pairs.append((int(r["present_ns"]), int(r.get("gpu") or -1), int(r["frame"])))
            except (TypeError, ValueError):
                continue
        pairs.sort(key=lambda x: (x[0], x[2]))
        return Frames([p[0] for p in pairs], [p[1] for p in pairs], True, "o2g")
    if fmt == "gpuload":
        rows = csv.DictReader(io.StringIO(text))
        return _from_ms([float(r["frame_ms"]) for r in rows if r.get("frame_ms")], gpu, "gpuload")
    if fmt == "mangohud":
        start = next(i for i, l in enumerate(lines) if l.startswith("fps,frametime"))
        rows = csv.DictReader(io.StringIO("\n".join(lines[start:])))
        ms = []
        for r in rows:
            try:
                v = float(r["frametime"])
            except (TypeError, ValueError, KeyError):
                continue
            if v > 0:
                ms.append(v)
        return _from_ms(ms, gpu, "mangohud")
    if fmt == "plain":
        ms = []
        for l in lines:
            l = l.strip()
            if not l or not (l[0].isdigit() or l[0] == "."):
                continue
            try:
                ms.append(float(l.split(",")[-1]))
            except ValueError:
                continue
        return _from_ms(ms, gpu, "plain")
    raise ValueError(f"unknown frame format {fmt}")


def read_frames(path, fmt="auto", gpu=-1):
    with open(path, newline="") as f:
        return parse_text(f.read(), fmt, gpu)
