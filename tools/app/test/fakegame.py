#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""A stand-in "game" for screenshots and runner tests: CPU only, no window, no GPU.

Writes the frame CSV the render build would write ($O2G_FRAMES_CSV: frame,present_ns,gpu) at about
60 frames a second, alternating GPUs by $O2G_SPLIT (default 2:3), for the given number of seconds,
then exits with the given code.

    fakegame.py [seconds=5] [exit_code=0|segv|hang|leave]

segv: after the frames it crashes (SIGSEGV, as a game that segfaults). hang: after the frames it stops
writing, ignores SIGTERM and waits forever with one child of its own that ignores SIGTERM too: a stuck game
that only SIGKILL ends. leave: after the frames it exits (code 0) and leaves one child of its own behind
that ends 2 s later, as a launcher that returns before its helpers have finished. The pids of both go to
$FAKEGAME_PIDS when set.
"""
import signal
import os
import sys
import time


def main():
    secs = float(sys.argv[1]) if len(sys.argv) > 1 else 5.0
    mode = sys.argv[2] if len(sys.argv) > 2 else "0"
    rc = int(mode) if mode.lstrip("-").isdigit() else 0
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
    if mode == "segv":
        import resource
        resource.setrlimit(resource.RLIMIT_CORE, (0, 0))     # no core file for a made-up crash
        os.kill(os.getpid(), signal.SIGSEGV)
    if mode in ("hang", "leave"):
        import subprocess
        if mode == "hang":
            signal.signal(signal.SIGTERM, signal.SIG_IGN)
            child = subprocess.Popen([sys.executable, "-c", "import signal, time; signal.signal(signal.SIGTERM, "
                                      "signal.SIG_IGN); time.sleep(600)"])
        else:
            child = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(2)"])
        if os.environ.get("FAKEGAME_PIDS"):
            with open(os.environ["FAKEGAME_PIDS"], "w") as p:
                p.write(f"{os.getpid()} {child.pid}\n")
        if mode == "leave":
            print("fakegame: leaving a child behind", flush=True)
            os._exit(0)                                  # no wait for the child
        print("fakegame: hanging", flush=True)
        while True:
            time.sleep(1)
    return rc


if __name__ == "__main__":
    sys.exit(main())
