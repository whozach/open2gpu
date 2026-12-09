#!/usr/bin/env python3
"""Open2GPU: a SIMULATED single-GPU overhead series, written by the real runner (run_single_gpu.sh) with the fake
testing-folder tools and the fake afrtest of single_fakes/ (o2g_simrun underneath). Used to rehearse the runner and the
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


FAKE_BOOT = "0f0f0f0f-1111-2222-3333-444444444444"


def fake_testing(tmp):
    """A testing folder with the fake testing-folder tools and a layer folder with one manifest."""
    t = os.path.join(tmp, "testing")
    shutil.copytree(os.path.join(FAKES, "tools"), os.path.join(t, "tools"))
    layer = os.path.join(tmp, "layer")
    os.makedirs(layer)
    with open(os.path.join(layer, "VkLayer_open2gpu_afr.json"), "w") as f:   # the real manifest's file name
        f.write('{"file_format_version": "1.0.0", "layer": {"name": "VK_LAYER_OPEN2GPU_afr", '
                '"library_path": "./libVkLayer_open2gpu_afr.so"}}\n')
    with open(os.path.join(layer, "libVkLayer_open2gpu_afr.so"), "w") as f:
        f.write("SIMULATED layer library stand-in\n")
    with open(os.path.join(tmp, "boot_id"), "w") as f:   # a fake boot id (O2G_BOOT_ID_FILE) and its first-touch file
        f.write(FAKE_BOOT + "\n")
    with open(os.path.join(t, "GPU1_TOUCH_OK"), "w") as f:
        f.write(f"boot_id={FAKE_BOOT}\n")
    return t, layer


def runner_env(t, layer, sim, **extra):
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("O2G_", "VK_", "OPEN2GPU_", "DISABLE_OPEN2GPU", "GPU_SAMPLING", "GUARD_"))}
    env.update({"O2G_BOOT_ID_FILE": os.path.join(os.path.dirname(t), "boot_id"),
                "O2G_TESTING": t, "O2G_SLOT_OWNER": "rehearsal", "O2G_LAYER_PATH": layer,
                "O2G_AFRTEST": os.path.join(FAKES, "afrtest"), "O2G_FAKE_SIMRUN": sim, "O2G_FAKE_T": t,
                "IDLE_GAP": "0", "O2G_PRERUN": "true",   # stands for the quiet gate (run-queue.sh --quiet)
                "VK_DRIVER_FILES": "/nonexistent/none.json", "VK_ICD_FILENAMES": "/nonexistent/none.json"})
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
            for stage in ("c0", "both"):   # C0' (G4) and the timing runs (G3 then G5)
                p = subprocess.run(["bash", os.path.join(HERE, "run_single_gpu.sh"), "--cost", cost, "--stage", stage,
                                    "--out", out], env=env, capture_output=True, text=True, timeout=900)
                if p.returncode != 0:
                    print(f"run_single_gpu.sh {cost} {stage} failed (exit {p.returncode}):\n{p.stdout[-1500:]}{p.stderr[-800:]}")
                    return 1
    with open(os.path.join(out, "SIMULATED"), "w") as f:
        f.write("single-GPU overhead rehearsal: run_single_gpu.sh with fake testing-folder tools and o2g_simrun; never evidence\n")
    print(f"wrote {out} (3 costs x (2 C0' + 30 timing) runs through run_single_gpu.sh, SIMULATED)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
