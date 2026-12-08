#!/usr/bin/env python3
"""Open2GPU: afrtest command-line fuzz (CPU only).

Every run starts with --print-config, so afrtest exits right after parsing (0 = valid,
2 = rejected) and never creates a Vulkan instance. As a second guard the
Vulkan loader is pointed at no driver at all (VK_DRIVER_FILES /
VK_ICD_FILENAMES = a missing file, implicit layers off): if any path did reach
device code it would fail instead of touching a GPU, and the run would count
as a failure here.

Checks:
  1. each option alone (on a valid 2-GPU base) with every valid value -> 0,
     with every invalid value -> 2, with its value missing -> 2;
  2. every pair of options with valid values -> 0 or 2;
  3. N random command lines (1..8 options, valid/invalid/garbage values,
     random order, stray words) -> 0 or 2;
  and for every run: no signal, no 'terminate called', and exit 0 prints the
  config line.

Usage: tools/afrtest/test_args_fuzz.py [AFRTEST] [--random N] [--seed S]
SPDX-License-Identifier: MIT
"""
import itertools
import os
import random
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
args = sys.argv[1:]
B = os.path.join(ROOT, "build", "afrtest", "afrtest")
N_RANDOM, SEED = 3000, 1
i = 0
while i < len(args):
    if args[i] == "--random":
        N_RANDOM = int(args[i + 1]); i += 2
    elif args[i] == "--seed":
        SEED = int(args[i + 1]); i += 2
    else:
        B = args[i]; i += 1

# option -> (valid values, invalid values); None = a flag without a value
OPTS = {
    "--gpu": (["gpu0", "gpu1"], [""]),
    "--gpus": (["gpu0,gpu1", "gpu1,gpu0", "gpu0"], ["", ",", "gpu0,", "gpu0,gpu0", "gpu0,gpu1,gpu2"]),
    "--split": (["2:3", "1:1", "auto", "4:5"], ["", "2", "2:3:4", "0:1", "x:y", "2:-3", "65:1", "99999999999:1", "2:3 ", ":"]),
    "--headroom": (["0.5", "0.85", "1", "1.0"], ["", "0.49", "1.01", "nan", "inf", "x", "0.8x", "-1", "1e999"]),
    "--ramp-s": (["0", "1.5", "10"], ["", "-0.1", "10.1", "nan", "abc", "1,5"]),
    "--snap": (["0", "5", "12"], ["", "13", "-1", "5.0", "x", " 5", "99999999999999999999"]),
    "--max-fps": (["0", "60", "10000"], ["", "-1", "10001", "inf", "nan", "60fps"]),
    "--spin-us": (["0", "200", "5000"], ["", "5001", "-1", "1e3"]),
    "--submit-thread": (None, None),
    "--trace-submit": (None, None),
    "--transport": (["link", "cpu"], ["", "LINK", "pcie", "link "]),
    "--link-sync": (["syncfd", "cpu"], ["", "fence", "SYNCFD"]),
    "--pacer": (["tick", "ema", "off"], ["", "on", "EMA", "tick ", "ring", "x"]),
    "--tick-hz": (["1", "60", "143.856", "165", "1000", "1e2"], ["", "0", "1001", "-60", "nan", "inf", " 60", "60Hz", "0x40", "6e"]),
    "--tick-phase": (["clock", "first"], ["", "Clock", "vblank"]),
    "--tick-div": (["1", "2", "8"], ["", "0", "9", "-1", "2.0", "+2", " 2"]),
    "--unshown": (["0", "2", "16"], ["", "17", "-1", " 2", "2x", "99999999999999999999"]),
    "--latest-ready": (None, None),
    "--fixed-start": (None, None),
    "--size": (["2560x1440", "1x1", "8192x8192", "640x480"], ["", "0x480", "640x0", "8193x10", "640", "640x480x2", "x", "-640x480", "640X480", "640x480 "]),
    "--steps": (["100", "1169", "100000"], ["", "0", "-1", "100001", "1e3", "abc"]),  # 0 = calibrate: one GPU only
    "--target-ms": (["0.1", "12", "1000"], ["", "0", "0.09", "1001", "nan", "-12"]),
    "--frames": (["10", "600", "100000000"], ["", "9", "0", "-600", "100000001", "6e2"]),
    "--warmup": (["0", "30", "10000000"], ["", "-1", "10000001", "x"]),
    "--inflight": (["2", "3", "8"], ["", "1", "9", "0", "-2"]),
    "--hash-every": (["0", "1", "60"], ["", "-1", "x", "100000001"]),
    "--dump-frame": (["-1", "0", "500"], ["", "-2", "x", "1000000001", "--"]),
    "--out": (["out", "/tmp/o2g-fuzz-out-unused", "a b"], [""]),
    "--feed": (["frames.ring", "/tmp/o2g-fuzz-feed-unused.ring"], [""]),
    "--vram-cap-mib": (["64", "1024", "1048576"], ["", "0", "63", "1048577", "-1", "1G"]),
    "--validation": (None, None),
    "--list": (None, None),  # harmless here: --print-config exits first
}
BASE = ["--gpus", "gpu0,gpu1", "--steps", "100"]
GARBAGE = ["", "-", "--", "---", "--bogus", "x", "\t", "-1", "%s%n", "é", "1e999", "nan", "0x10", " "]

ENV = {k: v for k, v in os.environ.items() if not k.startswith("O2G_")}
ENV.update({"VK_DRIVER_FILES": "/nonexistent/o2g-none.json", "VK_ICD_FILENAMES": "/nonexistent/o2g-none.json",
            "VK_LOADER_LAYERS_DISABLE": "~all~", "VK_INSTANCE_LAYERS": "", "DISABLE_LAYER_NV_OPTIMUS_1": "1"})

runs = fails = 0
counts = {0: 0, 2: 0}


def run(argv, want=None, what=""):
    """Runs afrtest --print-config + argv; want = 0, 2 or None (0 or 2)."""
    global runs, fails
    runs += 1
    # --print-config goes first, so no option can take it as its value.
    p = subprocess.run([B, "--print-config"] + argv, env=ENV, capture_output=True, timeout=10)
    out, err, rc = p.stdout.decode(errors="replace"), p.stderr.decode(errors="replace"), p.returncode
    ok = rc in (0, 2) and "terminate called" not in err and "Assertion" not in err
    if rc == 0:
        ok = ok and out.startswith("pacer ")
    if want is not None:
        ok = ok and rc == want
    if rc in counts:
        counts[rc] += 1
    if not ok:
        fails += 1
        if fails <= 25:
            print(f"FAIL {what}: rc {rc} (want {want if want is not None else '0|2'}) argv {argv!r}\n     {err.strip()[:200]}")
    return rc


if not os.access(B, os.X_OK):
    print(f"afrtest not found: {B}")
    sys.exit(1)

# 1. singles
for opt, (good, bad) in OPTS.items():
    if good is None:
        run(BASE + [opt], 0, f"{opt}")
        continue
    for v in good:
        want = 0
        if opt in ("--gpu",) or (opt == "--gpus" and "," not in v):
            want = 0  # one GPU with no --split: fine
        run(BASE + [opt, v], want, f"{opt} {v!r}")
    for v in bad:
        run(BASE + [opt, v], 2, f"{opt} {v!r} (invalid)")
    run(BASE + [opt], 2, f"{opt} (value missing)")
singles = runs

# 2. every pair of options with valid values (first valid value of each)
first = {o: (g[0] if g else None) for o, (g, _) in OPTS.items()}
for a, b in itertools.combinations(OPTS, 2):
    argv = list(BASE)
    for o in (a, b):
        argv += [o] if first[o] is None else [o, first[o]]
    run(argv, None, f"pair {a} {b}")
pairs = runs - singles

# 3. random command lines
rng = random.Random(SEED)
names = list(OPTS)
for n in range(N_RANDOM):
    argv = [] if rng.random() < 0.2 else list(BASE)
    for _ in range(rng.randint(1, 8)):
        o = rng.choice(names)
        good, bad = OPTS[o]
        argv.append(o)
        if good is None:
            continue
        r = rng.random()
        argv.append(rng.choice(good) if r < 0.6 else rng.choice(bad) if r < 0.85 else rng.choice(GARBAGE))
    if rng.random() < 0.1:
        argv.insert(rng.randint(0, len(argv)), rng.choice(GARBAGE))
    if rng.random() < 0.05 and argv:
        argv.pop()  # drop the last value: missing-value path
    run(argv, None, f"random {n}")
rand = runs - singles - pairs

print(f"afrtest args fuzz: {runs} runs ({singles} single-option, {pairs} pairs, {rand} random, seed {SEED}); "
      f"exit 0: {counts[0]}, exit 2: {counts[2]}; {fails} failed")
sys.exit(1 if fails else 0)
