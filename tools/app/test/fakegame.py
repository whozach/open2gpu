#!/usr/bin/env python3
"""A stand-in "game" for screenshots and runner tests: CPU only, no window, no GPU.

Writes the frame CSV the render build would write ($O2G_FRAMES_CSV: frame,present_ns,gpu) at about
60 frames a second, alternating GPUs by $O2G_SPLIT (default 2:3), for the given number of seconds,
then exits with the given code.

    fakegame.py [seconds=5] [exit_code=0]
"""
import os
import sys
import time


def main():
    secs = float(sys.argv[1]) if len(sys.argv) > 1 else 5.0
    rc = int(sys.argv[2]) if len(sys.argv) > 2 else 0
    path = os.environ.get("O2G_FRAMES_CSV", "")
    a, b = (int(x) for x in (os.environ.get("O2G_SPLIT", "2:3") or "2:3").split(":"))
    pattern = [0] * a + [1] * b
    print(f"fakegame: {secs:g} s, split {a}:{b}, frames to {path or 'nowhere'}", flush=True)
    f = open(path, "w", buffering=1) if path else None
    if f:
        f.write("frame,present_ns,gpu\n")
    end = time.monotonic() + secs
    n = 0
    while time.monotonic() < end:
        jitter = 0.002 if n % 37 == 0 else 0.0        # an occasional slow frame, so the graph is not flat
        time.sleep(1 / 60 + jitter)
        if f:
            f.write(f"{n},{time.clock_gettime_ns(time.CLOCK_MONOTONIC)},{pattern[n % len(pattern)]}\n")
        n += 1
    if f:
        f.close()
    print(f"fakegame: {n} frames", flush=True)
    return rc


if __name__ == "__main__":
    sys.exit(main())
