#!/usr/bin/env python3
"""Open2GPU: offline analysis of afrtest frame logs (CPU only, reads files).

  submits DETAIL.csv ...   loop iterations whose submit phase ran more than
                           THR ms (default 1.0) over the run's median, the
                           frames submitted in them, and the running count of
                           queue submissions per device at each (AFR: a GPU1
                           frame = render + copy-out on GPU1 and copy-in on
                           GPU0; a GPU0 frame = render on GPU0; one GPU: one
                           per frame). Needs submit_phase_ns (current afrtest).
  late DETAIL.csv          replays the ema pacer (core/afr/pacer.cpp, default
                           options) over the logged ready times and prints how
                           late each present was against its planned show time,
                           the worst ones, and the runts.

DETAIL.csv = an afrtest frames-detail.csv. Usage:
  tools/afrtest/frame_log_analysis.py submits RUN/app/frames-detail.csv ...
  tools/afrtest/frame_log_analysis.py late RUN/app/frames-detail.csv [--warmup N]
SPDX-License-Identifier: MIT
"""
import csv
import os
import statistics
import sys


MAX_GPUS = 64  # a GPU index at or above this is a broken row


class BadLog(Exception):
    """The file is not a readable afrtest frame log (missing, binary, missing columns)."""


def rows_of(path, need, optional=()):
    """Rows of a frame CSV with the `need` (and present `optional`) columns as ints; broken rows
    (empty, non-integer, NaN, bad GPU index) are skipped and counted. Returns (rows, skipped)."""
    try:
        with open(path, newline="", encoding="utf-8", errors="replace") as f:
            rd = csv.DictReader(f)
            cols = rd.fieldnames or []
            miss = [c for c in need if c not in cols]
            if miss:
                raise BadLog(f"{path}: not a frame log with column(s) {', '.join(miss)}")
            rows, skipped = [], 0
            for r in rd:
                try:
                    out = {k: int(r[k]) for k in need}
                    for k in optional:
                        if k in cols and r.get(k) not in (None, ""):
                            out[k] = int(r[k])
                except (TypeError, ValueError):
                    skipped += 1
                    continue
                if "gpu" in out and not 0 <= out["gpu"] < MAX_GPUS:
                    skipped += 1
                    continue
                rows.append(out)
            return rows, skipped
    except csv.Error as e:
        raise BadLog(f"{path}: not a readable CSV ({e})") from None
    except OSError as e:
        raise BadLog(f"{path}: {e.strerror or e}") from None


def submits(paths, thr_ms):
    num = ("frame", "gpu", "submit_ns", "present_ns", "submit_phase_ns", "ready_ns", "wait_render_ns", "wait_copy_ns")
    for p in paths:
        try:
            with open(p, newline="", encoding="utf-8", errors="replace") as f:
                has = "submit_phase_ns" in (csv.DictReader(f).fieldnames or [])
        except (OSError, csv.Error):
            has = True  # let rows_of give the error
        if not has:
            print(f"{p}: no submit_phase_ns column (older afrtest); skipped")
            continue
        rows, skipped = rows_of(p, num)
        if skipped:
            print(f"{p}: {skipped} broken row(s) skipped")
        if not rows:
            print(f"{p}: no frames")
            continue
        afr = len({r["gpu"] for r in rows}) > 1
        n0 = n1 = 0
        count = {}
        for r in sorted(rows, key=lambda r: r["frame"]):
            if r["gpu"] == 0:
                n0 += 1
            else:
                n1 += 2 if afr else 1
                n0 += 1 if afr else 0
            count[r["frame"]] = (n0, n1)
        by = {r["frame"]: r for r in rows}
        med = statistics.median(r["submit_phase_ns"] for r in rows)
        print(f"{p}: {'AFR' if afr else 'one GPU'}, {len(rows)} frames, submit phase median {med / 1e6:.3f} ms")
        print("  iteration | extra ms | frames submitted (GPU) | submissions so far GPU0 / GPU1")
        for r in rows:
            f, extra = r["frame"], (r["submit_phase_ns"] - med) / 1e6
            if extra <= thr_ms or f - 1 not in by:
                continue
            lo = by[f - 1]["present_ns"]  # the phase runs after the previous present ...
            hi = r["ready_ns"] - r["wait_render_ns"] - r["wait_copy_ns"]  # ... and before this frame's waits
            sub = [g for g in sorted(by) if lo <= by[g]["submit_ns"] <= hi]
            desc = ", ".join(f"{g} ({by[g]['gpu']})" for g in sub)
            cnt = ", ".join(f"{count[g][0]} / {count[g][1]}" for g in sub)
            print(f"  {f:9} | {extra:8.2f} | {desc} | {cnt}")


class EmaPacer:
    """Same arithmetic as o2g::core::FramePacer with default options."""

    def __init__(self, gpus=2, smoothing=0.1, slack=0.99, drain=0.05, max_hold_ns=33_000_000):
        self.sm, self.slack, self.drain, self.max_hold = smoothing, slack, drain, max_hold_ns
        self.last_ready = [-1] * gpus
        self.ft = [0.0] * gpus
        self.last_shown = -1
        self.holds = [0] * (2 * gpus)
        self.pos = self.cnt = 0

    def target(self):
        rate = 0.0
        for t in self.ft:
            if t <= 0.0:
                return 0
            rate += 1.0 / t
        return int(1.0 / rate) if rate > 0.0 else 0

    def schedule(self, gpu, ready):
        if self.last_ready[gpu] >= 0:
            dt = ready - self.last_ready[gpu]
            if dt > 0:
                self.ft[gpu] = dt if self.ft[gpu] <= 0.0 else self.ft[gpu] + self.sm * (dt - self.ft[gpu])
        self.last_ready[gpu] = ready
        show, t = ready, self.target()
        if t > 0 and self.last_shown >= 0:
            earliest = self.last_shown + int(t * self.slack)
            if self.cnt == len(self.holds):
                mh = min(self.holds)
                if mh > 0:
                    earliest -= min(mh, int(t * self.drain))
            show = max(ready, min(earliest, ready + min(self.max_hold, t)))
        show = max(show, self.last_shown)
        self.last_shown = show
        self.holds[self.pos] = show - ready
        self.pos = (self.pos + 1) % len(self.holds)
        self.cnt = min(self.cnt + 1, len(self.holds))
        return show, t


def late(path, warmup):
    rows, skipped = rows_of(path, ("frame", "gpu", "present_ns", "done_ns"), optional=("ready_ns",))
    if skipped:
        print(f"{path}: {skipped} broken row(s) skipped")
    if not rows:
        print(f"{path}: no frames")
        return
    pacer = EmaPacer(gpus=max(r["gpu"] for r in rows) + 1)
    out = []
    for r in rows:
        ready = r.get("ready_ns") or r["done_ns"]
        show, t = pacer.schedule(r["gpu"], ready)
        pres = r["present_ns"]
        out.append((r["frame"], r["gpu"], (pres - show) / 1e6, t / 1e6, (show - ready) / 1e6, (pres - ready) / 1e6, pres))
    out = [x for x in out if x[0] >= warmup]
    if not out:
        print(f"{path}: no frames after the warm-up")
        return
    lv = sorted(x[2] for x in out)
    q = lambda p: lv[min(len(lv) - 1, int(p * len(lv)))]
    print(f"{path}: {len(out)} frames; present minus planned show (ms): min {lv[0]:.4f} p50 {q(.5):.3f} "
          f"p99 {q(.99):.3f} p99.9 {q(.999):.3f} max {lv[-1]:.3f}")
    if lv[0] < -0.01:
        print("  presents before their planned time: the replay does not match this log (other pacer or options)")
    print("  worst: frame | GPU | late ms | target interval ms | planned hold ms | real hold ms")
    for x in sorted(out, key=lambda x: -x[2])[:8]:
        print(f"    {x[0]} | {x[1]} | {x[2]:.3f} | {x[3]:.3f} | {x[4]:.3f} | {x[5]:.3f}")
    iv = [(b[6] - a[6]) / 1e6 for a, b in zip(out, out[1:])]
    if not iv:
        return
    med = statistics.median(iv)
    for i, v in enumerate(iv):
        if v < 0.5 * med:
            prev = out[i]
            print(f"  runt: frame {out[i + 1][0]} {v:.3f} ms after frame {prev[0]}, which was shown {prev[2]:.3f} ms "
                  f"after its planned time (interval before it {iv[i - 1] if i else float('nan'):.3f} ms)")


def main(argv):
    if len(argv) < 2 or argv[0] not in ("submits", "late"):
        print(__doc__)
        return 2
    try:
        if argv[0] == "submits":
            submits(argv[1:], float(os.environ.get("THR", "1.0")))
        else:
            warm = int(argv[argv.index("--warmup") + 1]) if "--warmup" in argv else 0
            late(argv[1], warm)
    except BadLog as e:
        print(f"cannot read: {e}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
