#!/usr/bin/env python3
"""Open2GPU: a SIMULATED single-GPU overhead series, written by the real runner (run_single_gpu.sh) with the fake
team tools and the fake afrtest of single_fakes/ (o2g_simrun underneath). Used to rehearse the runner and the
report, and to check that independent readers give the same numbers. No GPU, no driver, no real guard.
Every run folder is marked SIMULATED (o2g_simrun writes it), and so is the series; every report refuses it.

usage: single_rehearsal.py PATH/TO/o2g_simrun OUTDIR
  6ms:  arm B costs about +3.8% (--sim-desktop-pct 9 against 5) with a +-25% jitter: an overhead in noise.
  12ms: arm B costs about +0.5% (--sim-desktop-pct 5.5 against 5): a small overhead.
  24ms: arm B costs the same as A: no overhead.
Seeds come from the run folder names (single_fakes/afrtest), so the series is reproducible.
SPDX-License-Identifier: MIT
"""
import os
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
FAKES = os.path.join(HERE, "single_fakes")


def fake_testing(tmp):
    """A testing folder with the fake team tools and a layer folder with one manifest."""
    t = os.path.join(tmp, "testing")
    shutil.copytree(os.path.join(FAKES, "tools"), os.path.join(t, "tools"))
    layer = os.path.join(tmp, "layer")
    os.makedirs(layer)
    with open(os.path.join(layer, "o2g_layer.json"), "w") as f:
        f.write('{"file_format_version": "1.0.0", "layer": {"name": "VK_LAYER_OPEN2GPU_afr", '
                '"library_path": "libo2g_afr_layer.so"}}\n')
    with open(os.path.join(layer, "libo2g_afr_layer.so"), "w") as f:
        f.write("SIMULATED layer library stand-in\n")
    return t, layer


def runner_env(t, layer, sim, **extra):
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("O2G_", "VK_", "OPEN2GPU_", "DISABLE_OPEN2GPU", "GPU_SAMPLING", "GUARD_"))}
    env.update({"O2G_TESTING": t, "O2G_SLOT_OWNER": "rehearsal", "O2G_LAYER_PATH": layer,
                "O2G_AFRTEST": os.path.join(FAKES, "afrtest"), "O2G_FAKE_SIMRUN": sim, "O2G_FAKE_T": t,
                "IDLE_GAP": "0", "VK_DRIVER_FILES": "/nonexistent/none.json", "VK_ICD_FILENAMES": "/nonexistent/none.json"})
    env.update(extra)
    return env


def main():
    if len(sys.argv) != 3:
        print(__doc__)
        return 64
    sim, out = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
    if os.path.exists(out):
        print(f"{out} exists: give a new folder")
        return 64
    with tempfile.TemporaryDirectory() as tmp:
        t, layer = fake_testing(tmp)
        env = runner_env(t, layer, sim)
        for cost in ("6ms", "12ms", "24ms"):
            p = subprocess.run(["bash", os.path.join(HERE, "run_single_gpu.sh"), "--cost", cost, "--stage", "both",
                                "--out", out], env=env, capture_output=True, text=True, timeout=900)
            if p.returncode != 0:
                print(f"run_single_gpu.sh {cost} failed (exit {p.returncode}):\n{p.stdout[-1500:]}{p.stderr[-800:]}")
                return 1
    with open(os.path.join(out, "SIMULATED"), "w") as f:
        f.write("single-GPU overhead rehearsal: run_single_gpu.sh with fake team tools and o2g_simrun; never evidence\n")
    print(f"wrote {out} (3 costs x 30 runs through run_single_gpu.sh, SIMULATED)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
