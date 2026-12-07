#!/usr/bin/env python3
"""Open2GPU: fuzz every frame-log reader with broken input (CPU only).

Inputs: a valid frame CSV, then truncated at random bytes, random binary, NUL bytes, invalid
UTF-8, a 2 MB line without a newline, a 100,000-digit number, NaN / inf / huge / negative /
float values, repeated and backwards timestamps, header only, empty, missing columns, CRLF,
a byte-order mark, 5,000 columns; for the reports also broken summary.json files (truncated,
NaN, wrong types, binary).

Readers and what counts as a crash:
  app overlay model (FeedParser, OverlayModel)     any exception
  app overlay FeedTail (small and large chunks)    any exception, or a partial line held past one chunk
  app live tail and run summary (FramesTail, frame_summary)  any exception
  bench runner frame reader (read_frames)          any exception other than ValueError
  frame feed CSV fallback (tools/framefeed CsvTail, FrameFeed)  any exception
  p1b_report.py (all 6 modes, as a program)        a traceback, or an exit code other than 0/1/2
  frame_log_analysis.py submits / late / trace (as a program)  a traceback (trace: on broken submit-trace.csv files)
Usage: tools/afrtest/test_reader_fuzz.py [--cases N] [--seed S]   SPDX-License-Identifier: MIT
"""
import io
import json
import os
import random
import shutil
import subprocess
import sys
import tempfile
import traceback

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
sys.dont_write_bytecode = True
for p in ("tools/app", "tools/bench", "tools/framefeed"):
    sys.path.insert(0, os.path.join(ROOT, p))
from o2gapp import live, overlay  # noqa: E402
from o2gbench import frames as bench_frames  # noqa: E402
import frame_ring  # noqa: E402

args = sys.argv[1:]
N, SEED = 300, 1
if "--cases" in args:
    N = int(args[args.index("--cases") + 1])
if "--seed" in args:
    SEED = int(args[args.index("--seed") + 1])
rng = random.Random(SEED)

DETAIL_COLS = ("frame,present_ns,gpu,gpu_begin_ns,gpu_end_ns,gpu_ms,submit_ns,done_ns,hash,ready_ns,wait_render_ns,"
               "wait_copy_ns,sleep_late_ns,cost_ns,share0,submit_phase_ns,copy_ns")


def valid_csv(n=300, detail=False):
    out = [DETAIL_COLS if detail else "frame,present_ns,gpu,copy_ns"]
    t = 10**12
    for f in range(n):
        t += 7_200_000 + rng.randint(-300_000, 300_000)
        g = 0 if f % 5 in (0, 2) else 1
        if detail:
            out.append(f"{f},{t},{g},{t-9e6:.0f},{t-1e6:.0f},12.0,{t-2e7:.0f},{t-1000},0,{t-1000},100,100,0,12000000,0.4,50000,"
                       + ("2600000" if g else ""))
        else:
            out.append(f"{f},{t},{g}," + ("2600000" if g else ""))
    return "\n".join(out) + "\n"


def valid_trace(n=200):
    out = ["frame,gpu,thread,call,device,queue,device_submits,queue_submits,start_ns,dur_ns"]
    t, sub = 10**12, [0, 0]
    for f in range(n):
        g = 0 if f % 5 in (0, 2) else 1
        for call in ("cmd_reset", "cmd_record", "queue_submit"):
            t += 20_000
            if call == "queue_submit":
                sub[g] += 1
                out.append(f"{f},{g},0,{call},{g},{g},{sub[g]},{sub[g]},{t},{2_000_000 if sub[g] % 50 == 0 else 30_000}")
            else:
                out.append(f"{f},{g},0,{call},{g},,,,{t},5000")
    return "\n".join(out) + "\n"


BAD_VALUES = ["nan", "NaN", "inf", "-inf", "1e400", "-1", "0", "9" * 40, "-" + "9" * 40, "1.5", "0x10", "", " ",
              "\x00", "é", "--", "1e3", "+5", "9223372036854775808", "-9223372036854775809"]


def mutate(text):
    """One broken variant of a frame CSV."""
    k = rng.randrange(19)
    b = text.encode()
    if k == 0:
        return b[:rng.randrange(len(b))]                                  # truncated anywhere
    if k == 1:
        return bytes(rng.getrandbits(8) for _ in range(rng.choice([1, 64, 5000])))  # random binary
    if k == 2:
        return b.replace(b",", b"\x00", rng.randint(1, 50))               # NUL bytes
    if k == 3:
        i = rng.randrange(len(b))
        return b[:i] + b"\xff\xfe\xc3" + b[i:]                            # invalid UTF-8
    if k == 4:
        return b + b"7" * (2 << 20)                                       # 2 MB line, no newline
    if k == 5:
        return text.splitlines()[0].encode() + b"\n1," + b"9" * 100_000 + b",1\n"  # 100,000-digit number
    if k == 6 or k == 7:                                                  # bad values in random cells
        lines = text.splitlines()
        for _ in range(rng.randint(1, 30)):
            i = rng.randrange(1, len(lines))
            parts = lines[i].split(",")
            parts[rng.randrange(len(parts))] = rng.choice(BAD_VALUES)
            lines[i] = ",".join(parts)
        return ("\n".join(lines) + "\n").encode()
    if k == 8:                                                            # every timestamp the same
        lines = text.splitlines()
        return ("\n".join([lines[0]] + [",".join([l.split(",")[0], "1000"] + l.split(",")[2:]) for l in lines[1:]]) + "\n").encode()
    if k == 9:                                                            # time runs backwards
        lines = text.splitlines()
        return ("\n".join([lines[0]] + list(reversed(lines[1:]))) + "\n").encode()
    if k == 10:
        return text.splitlines()[0].encode() + b"\n"                      # header only
    if k == 11:
        return b""                                                        # empty
    if k == 12:                                                           # a column missing from the header
        lines = text.splitlines()
        cols = lines[0].split(",")
        drop = rng.randrange(len(cols))
        return ("\n".join(",".join(c for j, c in enumerate(l.split(",")) if j != drop) for l in lines) + "\n").encode()
    if k == 13:
        return text.replace("\n", "\r\n").encode()                       # CRLF
    if k == 14:
        return b"\xef\xbb\xbf" + b                                        # byte-order mark
    if k == 15:
        return (",".join(f"c{i}" for i in range(5000)) + ",frame,present_ns,gpu\n1," * 2 + "\n").encode()
    if k == 16:                                                           # rows shorter / longer than the header
        lines = text.splitlines()
        for _ in range(20):
            i = rng.randrange(1, len(lines))
            lines[i] = lines[i].rsplit(",", rng.randint(1, 3))[0] if rng.random() < 0.5 else lines[i] + ",1,2,3"
        return ("\n".join(lines) + "\n").encode()
    if k == 17:
        return text.splitlines()[0].encode() + b"\n" + b"1,5,0\n"         # a single row
    return b"\n" * 1000 + b                                               # many blank lines


crashes = {}
runs = 0


def crash(reader, kind, exc_text):
    crashes.setdefault(reader, []).append((kind, exc_text))


def fuzz_in_process(data, kind, d):
    """The library readers on one input file."""
    global runs
    path = os.path.join(d, "frames.csv")
    with open(path, "wb") as f:
        f.write(data)
    text = data.decode("utf-8", errors="replace")
    # overlay model
    runs += 1
    try:
        p = overlay.FeedParser()
        m = overlay.OverlayModel(split="2:3", pacer="tick")
        last = None
        for line in text.splitlines():
            try:
                r = p.line(line)
            except ValueError:  # a header without frame/present_ns: documented
                continue
            if r is not None:
                m.add(r)
                last = r
        m.snapshot(now_ns=last.present_ns if last else None)
        m.snapshot()
    except Exception:
        crash("overlay FeedParser/OverlayModel", kind, traceback.format_exc(limit=3))
    # app overlay FeedTail: the file read in small chunks (lines split across polls), then whole
    runs += 1
    try:
        for chunk in (4096, 4 << 20):
            m = overlay.OverlayModel(split="2:3", pacer="tick")
            t = overlay.FeedTail(path, m, chunk=chunk)
            for _ in range(len(data) // chunk + 3):
                t.poll()
            if len(t.partial) > chunk:
                raise AssertionError(f"FeedTail holds {len(t.partial)} bytes of partial line (chunk {chunk})")
            m.snapshot()
    except Exception:
        crash("overlay FeedTail", kind, traceback.format_exc(limit=3))
    # app live tail + run summary
    runs += 1
    try:
        t = live.FramesTail(path)
        while t.poll():
            pass
        t.stats()
        live.frame_summary(path)
    except Exception:
        crash("app FramesTail / frame_summary", kind, traceback.format_exc(limit=3))
    # bench reader
    runs += 1
    try:
        bench_frames.read_frames(path)
    except ValueError:
        pass
    except Exception:
        crash("bench read_frames", kind, traceback.format_exc(limit=3))
    # frame feed CSV fallback
    runs += 1
    try:
        feed = frame_ring.FrameFeed(os.path.join(d, "no.ring"), path)
        while feed.poll():
            pass
        frame_ring.RingReader(path).poll()  # a CSV (or junk) handed to the ring reader
    except Exception:
        crash("framefeed CsvTail / FrameFeed / RingReader", kind, traceback.format_exc(limit=3))


def bad_json():
    k = rng.randrange(8)
    good = {"avg_fps": 137.0, "fps_1pct_low": 120.0, "interval_cv": 0.03, "runts": 0,
            "config": {"pacer": "tick", "tick_hz": "165", "tick_div": "1", "warmup": "30"},
            "latency_ms_p50": 18.0, "latency_ms_p99": 20.0}
    if k == 0:
        return json.dumps(good)[:rng.randrange(5, 60)]
    if k == 1:
        return json.dumps(dict(good, avg_fps=float("nan"), fps_1pct_low=float("inf")))
    if k == 2:
        return json.dumps(dict(good, avg_fps="fast", runts=None, config=[]))
    if k == 3:
        return ""
    if k == 4:
        return bytes(rng.getrandbits(8) for _ in range(200)).decode("latin-1")
    if k == 5:
        return json.dumps([1, 2, 3])
    if k == 6:
        return json.dumps(dict(good, config={"tick_hz": "0", "tick_div": "0", "warmup": "-5"}))
    return json.dumps(good)


def fuzz_reports(d, cases):
    """p1b_report.py and frame_log_analysis.py on run folders with broken files."""
    global runs
    report = os.path.join(HERE, "p1b_report.py")
    analysis = os.path.join(HERE, "frame_log_analysis.py")
    names = {"pacer": ["check/check-gpu1", "check/check-afr-2-3-tick", "repeat/12ms-afr-2-3-tick-r1",
                       "repeat/12ms-afr-2-3-ema-r1", "burn/burn-12ms-afr-2-3-tick"],
             "accept": ["repeat/12ms-afr-2-3-r1", "repeat/12ms-afr-auto-r1", "lowcost/3ms-afr-auto-r1"],
             "repeat": ["12ms-afr-2-3-r1", "12ms-gpu1-r1"], "lowcost": ["3ms-afr-2-3", "3ms-gpu1"],
             "latency": ["12ms-afr-2-3-q2"], "split": ["12ms-afr-2-3", "12ms-afr-auto"]}
    for c in range(cases):
        mode = list(names)[c % len(names)]
        out = os.path.join(d, f"r{c}")
        for run in names[mode]:
            app = os.path.join(out, run, "app")
            os.makedirs(app, exist_ok=True)
            for path, content in ((os.path.join(out, run, "summary.json"), bad_json()),
                                  (os.path.join(app, "summary.json"), bad_json())):
                with open(path, "w", errors="replace") as f:
                    f.write(content)
            det = valid_csv(200, detail=True)
            with open(os.path.join(app, "frames-detail.csv"), "wb") as f:
                f.write(mutate(det) if rng.random() < 0.7 else det.encode())
            with open(os.path.join(app, "frames.csv"), "wb") as f:
                f.write(mutate(valid_csv(200)) if rng.random() < 0.5 else valid_csv(200).encode())
        runs += 1
        p = subprocess.run([sys.executable, report, mode, out], capture_output=True, timeout=60)
        err = p.stderr.decode(errors="replace")
        if "Traceback" in err or p.returncode not in (0, 1, 2):
            crash(f"p1b_report {mode}", f"case {c}", err.strip().splitlines()[-1] if err.strip() else f"rc {p.returncode}")
        runs += 1
        detp = os.path.join(out, names[mode][0], "app", "frames-detail.csv")
        for sub in ("submits", "late"):
            p = subprocess.run([sys.executable, analysis, sub, detp], capture_output=True, timeout=60)
            err = p.stderr.decode(errors="replace")
            if "Traceback" in err:
                crash(f"frame_log_analysis {sub}", f"case {c}", err.strip().splitlines()[-1])
        runs += 1
        tp = os.path.join(out, "submit-trace.csv")
        with open(tp, "wb") as f:
            f.write(mutate(valid_trace()))
        p = subprocess.run([sys.executable, analysis, "trace", tp], capture_output=True, timeout=60)
        err = p.stderr.decode(errors="replace")
        if "Traceback" in err or p.returncode not in (0, 2):
            crash("frame_log_analysis trace", f"case {c}", err.strip().splitlines()[-1] if err.strip() else f"rc {p.returncode}")
        shutil.rmtree(out)


d = tempfile.mkdtemp(prefix="o2g-reader-fuzz-")
try:
    base, detail_base = valid_csv(), valid_csv(detail=True)
    for i in range(N):
        src = base if i % 2 == 0 else detail_base
        fuzz_in_process(mutate(src), f"input {i}", d)
    fuzz_in_process(base.encode(), "valid", d)
    fuzz_reports(d, max(12, N // 10))
finally:
    shutil.rmtree(d)

for reader, items in sorted(crashes.items()):
    print(f"CRASH {reader}: {len(items)} input(s); first: {items[0][0]}\n    {items[0][1].strip().splitlines()[-1]}")
    if "--verbose" in args:
        seen = set()
        for kind, text in items:
            last = text.strip().splitlines()[-1]
            if last not in seen:
                seen.add(last)
                print(f"  --- {kind}\n{text.rstrip()}")
print(f"reader fuzz: {runs} reader runs on {N} broken inputs (seed {SEED}) + {max(12, N // 10)} broken report folders; "
      f"{sum(len(v) for v in crashes.values())} crashes in {len(crashes)} reader(s)")
sys.exit(1 if crashes else 0)
