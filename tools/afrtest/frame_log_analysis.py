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

  trace TRACE.csv          (afrtest --trace-submit) per call: count, median, p99
                           and max; every call more than THR ms over its
                           call's median, with its frame, device and the
                           running queue-submission count on that device and
                           queue; per device, the submission numbers of the
                           slow submissions and the gaps between them.

DETAIL.csv = an afrtest frames-detail.csv; TRACE.csv = its submit-trace.csv. Usage:
  tools/afrtest/frame_log_analysis.py submits RUN/app/frames-detail.csv ...
  tools/afrtest/frame_log_analysis.py late RUN/app/frames-detail.csv [--warmup N]
  tools/afrtest/frame_log_analysis.py trace RUN/app/submit-trace.csv
A file from a simulated run (a SIMULATED file next to it, docs/rehearsal.md) is refused (exit 7)
unless --allow-simulated is given; the output then starts with a SIMULATED line.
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


TRACE_COLS = ("frame", "gpu", "thread", "call", "device", "queue", "device_submits", "queue_submits", "start_ns", "dur_ns")


def trace(path, thr_ms):
    try:
        with open(path, newline="", encoding="utf-8", errors="replace") as f:
            rd = csv.DictReader(f)
            miss = [c for c in TRACE_COLS if c not in (rd.fieldnames or [])]
            if miss:
                raise BadLog(f"{path}: not a submit trace (missing {', '.join(miss)})")
            ev, skipped = [], 0

            def opt(v):
                return int(v) if v not in (None, "") else None
            for r in rd:
                try:
                    e = {k: opt(r[k]) for k in TRACE_COLS if k != "call"}
                    e["call"] = (r["call"] or "").strip()
                    if e["dur_ns"] is None or e["start_ns"] is None or not e["call"]:
                        raise ValueError
                except (TypeError, ValueError):
                    skipped += 1
                    continue
                ev.append(e)
    except csv.Error as e:
        raise BadLog(f"{path}: not a readable CSV ({e})") from None
    except OSError as e:
        raise BadLog(f"{path}: {e.strerror or e}") from None
    if skipped:
        print(f"{path}: {skipped} broken row(s) skipped")
    if not ev:
        print(f"{path}: no calls")
        return
    by_call = {}
    for e in ev:
        by_call.setdefault(e["call"], []).append(e["dur_ns"])
    med = {c: statistics.median(v) for c, v in by_call.items()}
    print(f"{path}: {len(ev)} calls; per call (ms): count | median | p99 | max")
    for c in sorted(by_call, key=lambda c: -max(by_call[c])):
        v = sorted(by_call[c])
        print(f"  {c:16} {len(v):8} | {med[c] / 1e6:7.3f} | {v[min(len(v) - 1, int(0.99 * len(v)))] / 1e6:7.3f} | {v[-1] / 1e6:7.3f}")
    slow = [e for e in ev if (e["dur_ns"] - med[e["call"]]) / 1e6 > thr_ms]
    print(f"calls more than {thr_ms:g} ms over their call's median: {len(slow)}")
    if not slow:
        return
    def s(v):
        return "-" if v is None else str(v)
    print("  frame | GPU | thread | call | device | queue | device submission | queue submission | ms")
    for e in slow[:200]:
        print(f"  {s(e['frame'])} | {s(e['gpu'])} | {s(e['thread'])} | {e['call']} | {s(e['device'])} | {s(e['queue'])} | "
              f"{s(e['device_submits'])} | {s(e['queue_submits'])} | {e['dur_ns'] / 1e6:.3f}")
    if len(slow) > 200:
        print(f"  ... {len(slow) - 200} more")
    dev = {}
    for e in slow:
        if e["device_submits"] is not None and e["device"] is not None:
            dev.setdefault(e["device"], []).append(e["device_submits"])
    for d in sorted(dev):
        n = dev[d]
        gaps = [b - a for a, b in zip(n, n[1:])]
        g = (f"; gaps {', '.join(str(x) for x in gaps[:20])}" + (" ..." if len(gaps) > 20 else "")
             + (f" (median {statistics.median(gaps):g})" if gaps else "")) if gaps else ""
        print(f"device {d}: slow submissions at submission {', '.join(str(x) for x in n[:20])}"
              + (" ..." if len(n) > 20 else "") + g)
    other = sorted({e["call"] for e in slow if e["device_submits"] is None})
    if other:
        print("slow calls that are not queue submissions: " + ", ".join(
            f"{c} x{sum(1 for e in slow if e['call'] == c)}" for c in other))


def _simulated(path):
    """A SIMULATED marker next to the file or in a folder above it (up to 3 levels: run/app/file)."""
    d = os.path.dirname(os.path.abspath(path))
    for _ in range(4):
        if os.path.lexists(os.path.join(d, "SIMULATED")):
            return True
        d = os.path.dirname(d)
    return False


def main(argv):
    allow = "--allow-simulated" in argv
    argv = [a for a in argv if a != "--allow-simulated"]
    if len(argv) < 2 or argv[0] not in ("submits", "late", "trace"):
        print(__doc__)
        return 2
    files = [a for a in argv[1:] if not a.startswith("--") and a.endswith(".csv")]
    if any(_simulated(f) for f in files):
        if not allow:
            print("REFUSED - simulated input (o2g_simrun), not a measurement; --allow-simulated reads it for a "
                  "rehearsal (docs/rehearsal.md)", file=sys.stderr)
            return 7
        print("SIMULATED INPUT - a rehearsal, not a measurement; nothing below is a result.")
    try:
        if argv[0] == "submits":
            submits(argv[1:], float(os.environ.get("THR", "1.0")))
        elif argv[0] == "trace":
            trace(argv[1], float(os.environ.get("THR", "1.0")))
        else:
            warm = int(argv[argv.index("--warmup") + 1]) if "--warmup" in argv else 0
            late(argv[1], warm)
    except BadLog as e:
        print(f"cannot read: {e}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
