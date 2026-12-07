#!/usr/bin/env python3
"""Open2GPU: a SIMULATED single-GPU overhead series (G3 + G5 layout of single_report.py) from o2g_simrun,
for rehearsing the report and checking that independent readers give the same numbers. No GPU, no driver.
Every run folder is marked SIMULATED (o2g_simrun writes it); every report refuses it as evidence.

usage: single_rehearsal.py PATH/TO/o2g_simrun OUTDIR
  6ms:  arm B costs about +3.8% (--sim-desktop-pct 9 against 5) with a +-25% jitter: an overhead in noise.
  12ms: arm B costs about +0.5% (--sim-desktop-pct 5.5 against 5): a small overhead.
  24ms: arm B costs the same as A: no overhead.
G5 runs in ABBA order (pair 1 A then B, pair 2 B then A, ...); seeds are fixed, so the series is reproducible.
The guard files and the loader log are written by this script (guard rc 0, no VM, layer inserted in B only):
they stand in for the real runner's files, and the folder is SIMULATED.
SPDX-License-Identifier: MIT
"""
import os
import subprocess
import sys

COSTS = {"6ms": (291, "9", "0.25"), "12ms": (584, "5.5", "0.03"), "24ms": (1169, "5", "0.03")}
FIXED = ["--gpu", "gpu0", "--frames", "2000", "--warmup", "60", "--inflight", "2", "--ramp-s", "1.5"]


def one(sim, run, steps, pct, jit, seed, arm):
    os.makedirs(run, exist_ok=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith(("O2G_", "VK_"))}
    env.update({"VK_DRIVER_FILES": "/nonexistent/none.json", "VK_ICD_FILENAMES": "/nonexistent/none.json",
                "VK_LOADER_LAYERS_DISABLE": "~all~"})
    p = subprocess.run([sim, *FIXED, "--steps", str(steps), "--sim-desktop-pct", pct, "--sim-jitter", jit, "--sim-seed", str(seed),
                        "--out", os.path.join(run, "app")], env=env, capture_output=True, text=True, timeout=120)
    if p.returncode != 0:
        raise SystemExit(f"o2g_simrun failed for {run}: {p.stdout[-400:]}{p.stderr[-400:]}")
    with open(os.path.join(run, "guard.rc"), "w") as f:
        f.write("guard rc=0\n")
    with open(os.path.join(run, "guard.vm_running"), "w") as f:
        f.write("no\n")
    if arm in "ab":
        with open(os.path.join(run, "loader.log"), "w") as f:
            f.write("SIMULATED loader log (written by single_rehearsal.py)\n")
            if arm == "b":
                f.write('LAYER: Insert instance layer "VK_LAYER_OPEN2GPU_afr" (simulated)\n')


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 64
    sim, out = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
    if os.path.exists(out):
        print(f"{out} exists: give a new folder")
        return 64
    for ci, (cost, (steps, b_pct, jit)) in enumerate(COSTS.items()):
        base = os.path.join(out, cost)
        for i in range(1, 11):
            one(sim, os.path.join(base, "g3", f"r{i:02d}"), steps, "5", jit, 1000 * ci + i, "g")
        for i in range(1, 11):
            order = "ab" if i % 2 else "ba"
            for arm in order:
                pct = b_pct if arm == "b" else "5"
                one(sim, os.path.join(base, "g5", f"r{i:02d}-{arm}"), steps, pct, jit, 1000 * ci + 100 + 2 * i + (arm == "b"), arm)
    with open(os.path.join(out, "SIMULATED"), "w") as f:
        f.write("single-GPU overhead rehearsal from o2g_simrun: simulated timings, never evidence\n")
    print(f"wrote {out} (3 costs x 30 runs, SIMULATED)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
