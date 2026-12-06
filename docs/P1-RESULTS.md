# P1 results (synthetic AFR)

Status: F1-F3 done (single GPU). F4/F5 (two-GPU AFR vs one GPU) not run yet.
Program: `tools/afrtest` (headless, no window). Format: `specs/METRICS.md`.

## Setup

- 2x RTX 5070 Ti, NVIDIA driver 620.85.02, Vulkan 1.4. GPU0: PCIe Gen5 x16,
  drives the desktop. GPU1: PCIe Gen4 x4 (chipset slot), no display.
- GPUs picked by PCI address (`gpu0` = lower address).
- Scene `raymarch-v1`: one full-screen pass, 2560x1440 RGBA8, fixed-cost
  raymarch (`--steps`), no data from earlier frames, 2 frames in flight,
  30 MiB VRAM.
- Desktop state: GPU0 was 62% busy with desktop apps before the runs. GPU1
  had no other work (0% busy, the LLM server was not on it).
- Frame time = gap between GPU end-of-frame timestamps, mapped to
  `CLOCK_MONOTONIC` via calibrated timestamps. 60 warm-up frames, then 600
  measured frames (about 8 s per run).

## F2: calibrated single-GPU scene

Calibration (`--target-ms 12`, GPU1): cost is linear in the knob,
about 0.0205 ms per step at 2560x1440 (64 steps = 1.32 ms, 512 = 10.52 ms).
Result: **584 steps = 12.0 ms/frame on GPU1.**

| Run | GPU | avg fps | avg ms | p50 / p95 / p99 ms | 1% low fps | interval_cv | runts |
|---|---|---|---|---|---|---|---|
| calibrate + run | GPU1 | 83.37 | 11.995 | 11.990 / 12.032 / 12.033 | 82.99 | 0.0012 | 0 |
| repeat 2 | GPU1 | 83.12 | 12.031 | 12.031 / 12.034 / 12.038 | 82.94 | 0.0004 | 0 |
| repeat 3 | GPU1 | 83.11 | 12.033 | 12.033 / 12.035 / 12.041 | 82.94 | 0.0004 | 0 |
| same steps | GPU0 | 67.68 | 14.775 | 14.126 / 17.687 / 18.124 | 54.41 | 0.1081 | 0 |

- GPU1 is the clean 1-GPU baseline: 12.0 ms, spread 0.3% avg fps over 3 runs.
- GPU0 needs the same GPU time per frame (12.17 ms median on the GPU), but
  frames finish 14.8 ms apart on average with 10.8% interval CV, because the
  desktop's GPU work runs between our frames. Expect AFR to be limited by
  GPU0 unless the router weights the GPUs (see `docs/afr-design.md` §6).

## Checks

- **Clock mapping**: with 1 frame in flight, GPU1 starts a frame 0.06 ms
  (p50) after the CPU submits it and the CPU sees it finish 0.04 ms after the
  GPU end timestamp. Minimums are positive on both GPUs (0.02-0.4 ms), so the
  GPU-to-CPU clock mapping is right. On GPU0 both gaps are larger (1.4 ms
  and 2.0 ms p50): other apps' work runs on GPU0 between ours.
- **Same image on both GPUs**: frames 0, 10, ..., 90 read back and hashed on
  GPU0 and GPU1: all 10 hashes identical, 10 different values. This is the
  basis for the AFR correctness check in F4.
- **Core unit tests** (no GPU, `ctest`): PCI parsing, router, frame stats
  (same definitions as the baseline harness), pacer. Pacer on a simulated
  2 x 20 ms AFR stream with 3 ms phase error: interval CV 0.70 unpaced,
  0.02 paced, 0 runts, no fps loss.

## Not checked

- Two-GPU AFR (F4/F5).
- Per-GPU load and PCIe counters during these runs (afrtest leaves them null;
  the bench runner samples them).
- Validation layer (not installed here).
- Other resolutions, other GPUs or drivers, Windows.
- Long runs; all runs were 1-10 s.

## Reproduce

```sh
cmake -S tools/afrtest -B build/afrtest -G Ninja && cmake --build build/afrtest
build/afrtest/afrtest --gpu gpu1 --target-ms 12 --frames 600 --out build/runs/gpu1-cal
build/afrtest/afrtest --gpu gpu0 --steps 584 --frames 600 --out build/runs/gpu0
build/afrtest/afrtest --gpu gpu1 --steps 584 --frames 100 --warmup 0 --hash-every 10 --out build/runs/hash-gpu1
```
