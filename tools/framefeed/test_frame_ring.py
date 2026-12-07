#!/usr/bin/env python3
"""Open2GPU: the Python frame-ring reader against rings the C++ writer makes (CPU only).

Usage: tools/framefeed/test_frame_ring.py RING_TOOL [--in-place]
  RING_TOOL = build/afrtest/core/o2g_frame_ring_tool (core/tests/frame_ring_tool.cpp), or a
              script that runs its Windows build under Wine (tools/ci/win-cross-check.sh)
  --in-place = the writer restarts by re-initialising the file in place (the Windows way)
Checks: records read intact and in order; wrap (only the newest `slots` remain, the rest
counted lost); a slow reader; writer restart (the reader follows the new file, or the new
generation in place); a header being set up is waited out; torn and
half-written slots are skipped and counted; invalid files (empty, random, short, wrong
version) are refused; FrameFeed falls back to the CSV (old and new column sets) when there
is no valid ring and switches to the ring once one appears, without repeating frames.
SPDX-License-Identifier: MIT
"""
import os
import random
import shutil
import struct
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import frame_ring as fr  # noqa: E402

TOOL = sys.argv[1] if len(sys.argv) > 1 else "build/afrtest/core/o2g_frame_ring_tool"
IN_PLACE = "--in-place" in sys.argv[2:]
fails = checks = 0


def check(ok, what):
    global fails, checks
    checks += 1
    if not ok:
        fails += 1
        print(f"FAIL {what}")


def write(path, count, slots=4096, first=0):
    subprocess.run([TOOL] + (["--in-place"] if IN_PLACE else []) + [path, str(count), str(slots), str(first)],
                   check=True)


def consistent(r):
    p = r.frame * 7_000_003 + 11
    gpu = r.frame % 2
    return (r.present_ns == p and r.gpu == gpu and r.present_call_ns == p - 5 and r.gpu_done_ns == p - 9
            and r.copy_ns == (2_500_000 + r.frame % 1000 if gpu else None))


if not os.access(TOOL, os.X_OK):
    print(f"ring tool not found: {TOOL}")
    sys.exit(1)

d = tempfile.mkdtemp(prefix="o2g-ring-py-")
try:
    ring = os.path.join(d, "frames.ring")

    # basic
    write(ring, 1000)
    rr = fr.RingReader(ring)
    got = rr.poll()
    check(rr.state == "ok" and len(got) == 1000 and all(consistent(r) for r in got)
          and [r.frame for r in got] == list(range(1000)) and rr.lost == 0, "basic: 1000 records intact, in order")

    # wrap: only the newest 64 remain
    write(ring, 10_000, slots=64)
    rr2 = fr.RingReader(ring)
    got = rr2.poll()
    check(len(got) == 64 and got[0].frame == 9936 and all(consistent(r) for r in got), "wrap: newest 64 of 10000")
    # the first reader saw a restart (new file) and lost what was overwritten before it looked
    got = rr.poll()
    check(rr.restarts == 1 and len(got) == 64 and rr.lost == 9936, f"restart + wrap: restarts {rr.restarts}, lost {rr.lost}")

    # slow reader: 10 per poll from a 64-slot ring that holds 64
    write(ring, 64, slots=64)
    rs = fr.RingReader(ring)
    n = 0
    while True:
        g = rs.poll(10)
        if not g:
            break
        n += len(g)
    check(n == 64 and rs.lost == 0, "slow reader: 64 in polls of 10")

    # writer restart: new run with other frame numbers
    write(ring, 5, slots=16, first=500)
    g = rs.poll()
    check(rs.restarts == 1 and [r.frame for r in g] == [500, 501, 502, 503, 504], "writer restart followed")

    # header being set up (magic 0, as during an in-place restart): nothing read or counted, then on
    write(ring, 6, slots=16, first=700)
    rh = fr.RingReader(ring)
    with open(ring, "r+b") as f:
        magic = f.read(8)
        f.seek(0)
        f.write(bytes(8))
    check(rh.poll() == [] and rh.lost == 0 and rh.restarts == 0, "header being set up: wait")
    check(fr.RingReader(ring).state == "invalid", "header being set up: a new reader waits too")
    with open(ring, "r+b") as f:
        f.write(magic)
    g = rh.poll()
    check([r.frame for r in g] == list(range(700, 706)) and rh.restarts == 0, "header complete again: read on")
    # a new generation in place (same file): a restart from record 0
    with open(ring, "r+b") as f:
        f.seek(24)
        gen = struct.unpack("<Q", f.read(8))[0]
        f.seek(24)
        f.write(struct.pack("<Q", gen + 1))
    g = rh.poll()
    check(rh.restarts == 1 and [r.frame for r in g] == list(range(700, 706)), "new generation in place followed")

    # torn and half-written slots (edited copy of a ring)
    write(ring, 8, slots=8)
    torn = os.path.join(d, "torn.ring")
    shutil.copy(ring, torn)
    with open(torn, "r+b") as f:
        f.seek(fr.HEADER_SIZE + 2 * fr.RECORD_SIZE)       # record 2: half-written (odd seq)
        f.write(struct.pack("<Q", 2 * 2 + 1))
        f.seek(fr.HEADER_SIZE + 5 * fr.RECORD_SIZE)       # record 5: slot already reused by record 13
        f.write(struct.pack("<Q", 2 * 13 + 2))
    rt = fr.RingReader(torn)
    g = rt.poll()
    check([r.frame for r in g] == [0, 1, 3, 4, 6, 7] and rt.lost == 2 and all(consistent(r) for r in g),
          f"torn / half-written skipped: {[r.frame for r in g]}, lost {rt.lost}")

    # invalid files
    bad = os.path.join(d, "bad.ring")
    rnd = random.Random(3)
    head_ok = struct.pack("<QQQQQ", fr.MAGIC, 1 | (64 << 32), 4, 0, 0)
    cases = {
        "empty": b"",
        "random": bytes(rnd.getrandbits(8) for _ in range(4096)),
        "zero header": bytes(64),
        "short for its slot count": struct.pack("<QQQQQ", fr.MAGIC, 1 | (64 << 32), 4096, 0, 0) + bytes(64 * 4),
        "version 2": struct.pack("<QQQQQ", fr.MAGIC, 2 | (64 << 32), 4, 0, 0) + bytes(64 * 5 - 40),
        "record size 32": struct.pack("<QQQQQ", fr.MAGIC, 1 | (32 << 32), 4, 0, 0) + bytes(64 * 5 - 40),
        "huge slot count": struct.pack("<QQQQQ", fr.MAGIC, 1 | (64 << 32), 2 ** 63, 0, 0) + bytes(64 * 5 - 40),
    }
    for name, data in cases.items():
        with open(bad, "wb") as f:
            f.write(data)
        rb = fr.RingReader(bad)
        check(rb.state == "invalid" and rb.poll() == [], f"invalid ring refused: {name}")
    with open(bad, "wb") as f:
        f.write(head_ok + bytes(64 * 5 - 40))
    check(fr.RingReader(bad).state == "ok", "valid empty ring accepted")
    check(fr.RingReader(os.path.join(d, "none.ring")).state == "missing", "missing ring")

    # FrameFeed: CSV fallback (old and new columns), then the ring
    for cols, rows in (("frame,present_ns,gpu", ["0,100,0", "1,200,1", "2,300,0"]),
                       ("frame,present_ns,gpu,copy_ns", ["0,100,0,", "1,200,1,2600000", "2,300,0,"])):
        csvp = os.path.join(d, "frames.csv")
        with open(csvp, "w") as f:
            f.write(cols + "\n" + "\n".join(rows) + "\n")
        live = os.path.join(d, "live.ring")
        if os.path.exists(live):
            os.unlink(live)
        feed = fr.FrameFeed(live, csvp)
        g = feed.poll()
        check(feed.source == "csv" and [r.frame for r in g] == [0, 1, 2], f"CSV fallback ({cols})")
        if "copy_ns" in cols:
            check(g[1].copy_ns == 2_600_000 and g[0].copy_ns is None, "CSV copy_ns")
        with open(csvp, "a") as f:
            f.write("3,400,1")                # no newline yet: not returned
        check(feed.poll() == [], "partial CSV line held back")
        with open(csvp, "a") as f:
            f.write("\n")
        check([r.frame for r in feed.poll()] == [3], "partial CSV line completed")
        write(live, 6, first=0)               # the ring appears: frames 0..5, of which 0..3 came by CSV
        g = feed.poll()
        check(feed.source == "ring" and [r.frame for r in g] == [4, 5], f"switch to ring without repeats: {[r.frame for r in g]}")
    # a broken ring next to a good CSV: the CSV is used
    with open(bad, "wb") as f:
        f.write(b"\x00garbage")
    feed = fr.FrameFeed(bad, csvp)
    check(feed.poll() and feed.source == "csv", "invalid ring -> CSV")
finally:
    shutil.rmtree(d)

print(f"frame ring (python): {checks} checks, {fails} failed")
sys.exit(1 if fails else 0)
