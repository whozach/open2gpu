#!/usr/bin/env python3
"""Open2GPU: the frame CSV format stays readable (CPU only).

Reads the header lines core/metrics/frame_log.cpp writes and checks:
  1. the columns older readers know keep their names and positions
     (frames.csv: frame,present_ns,gpu; frames-detail.csv: the 16 P1b columns),
     new columns only at the end;
  2. the readers in this repository take a log in the current format, with
     copy_ns empty (not measured) and set: the overlay model's FeedParser and
     OverlayModel, the app's FramesTail and whole-run summary, the bench
     runner's frame reader, and Python's csv.DictReader as the reports use it;
  3. the same readers still take the old three-column format.

Usage: tools/afrtest/test_frame_columns.py   SPDX-License-Identifier: MIT
"""
import csv
import io
import os
import re
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.join(ROOT, "tools", "app"))
sys.path.insert(0, os.path.join(ROOT, "tools", "bench"))
sys.dont_write_bytecode = True

OLD_CSV = ["frame", "present_ns", "gpu"]
OLD_DETAIL = ["frame", "present_ns", "gpu", "gpu_begin_ns", "gpu_end_ns", "gpu_ms", "submit_ns", "done_ns", "hash",
              "ready_ns", "wait_render_ns", "wait_copy_ns", "sleep_late_ns", "cost_ns", "share0", "submit_phase_ns"]

fails = checks = 0


def check(ok, what):
    global fails, checks
    checks += 1
    if not ok:
        fails += 1
        print(f"FAIL {what}")


src = open(os.path.join(ROOT, "core", "metrics", "frame_log.cpp")).read()
m_csv = re.search(r'fprintf\(csv_, "(frame,present_ns[^"]*)\\n"\)', src)
m_det = re.search(r'"(frame,present_ns,gpu,gpu_begin_ns[^"]*)"\s*"([^"]*)\\n"', src)
check(m_csv and m_det, "headers found in frame_log.cpp")
if not (m_csv and m_det):
    sys.exit(1)
csv_cols = m_csv.group(1).split(",")
det_cols = (m_det.group(1) + m_det.group(2)).split(",")

# 1. old columns first, in order; new ones appended
check(csv_cols[:len(OLD_CSV)] == OLD_CSV, f"frames.csv starts with {OLD_CSV}: {csv_cols}")
check(det_cols[:len(OLD_DETAIL)] == OLD_DETAIL, f"frames-detail.csv starts with the 16 P1b columns: {det_cols}")
check("copy_ns" in csv_cols and "copy_ns" in det_cols, "copy_ns in both files")
check(len(set(csv_cols)) == len(csv_cols) and len(set(det_cols)) == len(det_cols), "no duplicate column")


def sample(cols, frames=600, copy=True):
    """A 2:3 AFR log at about 137 fps in the given columns; GPU1 frames carry copy_ns when 'copy'."""
    lines = [",".join(cols)]
    t = 1_000_000_000
    for f in range(frames):
        t += 7_300_000
        gpu = 0 if f % 5 in (0, 2) else 1
        val = {"frame": f, "present_ns": t, "gpu": gpu, "copy_ns": (2_600_000 if (copy and gpu == 1) else "")}
        lines.append(",".join(str(val.get(c, 0)) for c in cols))
    return "\n".join(lines) + "\n"


from o2gapp import overlay, live  # noqa: E402
from o2gbench import frames as bench_frames  # noqa: E402

for name, cols, copy in (("current format, copy measured", csv_cols, True),
                         ("current format, copy not measured", csv_cols, False),
                         ("old three-column format", OLD_CSV, False)):
    text = sample(cols, copy=copy)
    # overlay model
    p = overlay.FeedParser()
    recs = [r for r in (p.line(l) for l in text.splitlines()) if r is not None]
    check(len(recs) == 600, f"{name}: overlay parser read {len(recs)} of 600")
    with_copy = sum(1 for r in recs if r.copy_ns is not None)
    want = 360 if (copy and "copy_ns" in cols) else 0
    check(with_copy == want, f"{name}: overlay copy_ns on {with_copy} frames, want {want}")
    model = overlay.OverlayModel(split="2:3", pacer="tick")
    for r in recs:
        model.add(r)
    snap = model.snapshot(now_ns=recs[-1].present_ns)
    check(snap.get("mode") == "afr", f"{name}: overlay mode {snap.get('mode')}")
    cm = snap.get("copy_ms")
    if want:
        check(cm is not None and abs(cm["avg"] - 2.6) < 1e-6 and abs(cm["max"] - 2.6) < 1e-6,
              f"{name}: overlay copy time {cm}")
    else:
        check(cm is None, f"{name}: overlay copy time {cm}, want None (not measured)")
    # app: live tail and whole-run summary
    with tempfile.TemporaryDirectory(prefix="o2g-cols-") as d:
        path = os.path.join(d, "frames.csv")
        open(path, "w").write(text)
        tail = live.FramesTail(path)
        check(tail.poll() == 600, f"{name}: app FramesTail read {tail.total}")
        s = live.frame_summary(path)
        check(s.get("frames") == 600, f"{name}: app run summary frames {s.get('frames')}")
        # bench runner
        bf = bench_frames.read_frames(path)
        check(bf.source == "o2g" and len(bf.present_ns) == 600 and set(bf.gpu) == {0, 1},
              f"{name}: bench reader ({bf.source}, {len(bf.present_ns)} frames)")
    # reports (DictReader by name)
    rows = list(csv.DictReader(io.StringIO(text)))
    check(len(rows) == 600 and all(r["present_ns"].isdigit() for r in rows), f"{name}: csv.DictReader")

print(f"frame columns: frames.csv {','.join(csv_cols)}; detail {len(det_cols)} columns; {checks} checks, {fails} failed")
sys.exit(1 if fails else 0)
