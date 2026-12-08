# P1 results (synthetic AFR)

Measured 2026-12-05 and 2026-12-06 on one Linux PC with two identical NVIDIA cards (cards, driver and
slots in [P0-RESULTS.md](P0-RESULTS.md)). Not repeated since.

Pacer in all runs below: `ema` (`FramePacer`; then called "pacer on"), or `off` where a
run says so. The default is now `tick` (docs/afr-design.md section 5); it has no two-GPU measurement yet.

Status: F1-F5 done. Two-GPU AFR on the synthetic scene (split 2:3, measured
with the `ema` pacer; the default `tick` pacer has no two-GPU measurement yet) is 1.63-1.66x faster
than the clean GPU alone and 1.87-2.25x faster than the GPU that also drives
the desktop, with better 1% lows and no runts, from 6 to 24 ms per frame.
Below that (3 ms per frame) the 1% lows get worse.
Program: `tools/afrtest` (headless, no window). Format: [metrics.md](metrics.md).

## Setup

- 2x RTX 5070 Ti, NVIDIA driver 620.85.02, Vulkan 1.4. GPU0: PCIe Gen5 x16,
  drives the desktop. GPU1: PCIe Gen4 x4 (chipset slot), no display.
- GPUs picked by PCI address (`gpu0` = lower address).
- Scene `raymarch-v1`: one full-screen pass, 2560x1440 RGBA8, fixed-cost
  raymarch (`--steps`), no data from earlier frames, 2 frames in flight,
  30 MiB VRAM.
- Desktop state: GPU0 was 62% busy with desktop apps before the runs. GPU1
  had no other work (0% busy, the LLM server was not on it).
- F2 frame time = gap between GPU end-of-frame timestamps, mapped to
  `CLOCK_MONOTONIC` via calibrated timestamps. 60 warm-up frames, then 600
  measured frames (about 8 s per run). F4/F5 use a different "present" time,
  the same for 1 and 2 GPUs (see F4).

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

## F4: two-GPU AFR mode

`afrtest --gpus gpu0,gpu1 --steps N [--split a:b] [--transport link|cpu]`

- **Routing**: `core::FrameRouter` sends frames to GPUs in a fixed pattern.
  `--split 2:3` = GPU0 renders 2 of every 5 frames, spread evenly (never two
  GPU0 frames in a row). GPU0 is the display GPU.
- **Copy**: each GPU1 frame goes to an image on GPU0 through a
  `core::FrameTransport` (`core/afr/transport.h`):
  - `link` (default): the core/link `FrameLink`. A ring of 3 pinned host
    slots imported into both GPUs, copy engines on both sides, sync_fd hand-off
    (`--link-sync cpu` = CPU-wait fallback).
  - `cpu`: `core::CpuCopyTransport`, a stand-in. GPU1 copies into its own host
    buffer, a worker thread memcpys into GPU0's host buffer, and GPU0 copies it in.
- **Present (headless)**: frames are shown strictly in order. A frame is
  "ready" when the CPU sees it complete on GPU0 (render done for GPU0 frames;
  copy-in done for GPU1 frames). `FramePacer` then picks the show time (at
  most one frame interval of hold) and the loop sleeps until then;
  `present_ns` = that time. Single-GPU runs use the same loop with the pacer
  off, so 1-GPU and 2-GPU numbers are measured the same way.
- **Ring**: 3 frames in flight per GPU, plus 3 receive images on GPU0. A slot is
  reused only after its frame was shown.
- **VRAM**: about 45 MiB on GPU1 and 90 MiB on GPU0. The link ring uses
  44 MiB of pinned host memory.

## F5: 1 GPU vs 2-GPU AFR

All runs: 2560x1440, scene `raymarch-v1`, through the bench runner
(`tools/bench/o2g-bench run`), which samples both GPUs at 10 Hz (NVML).
Script: `tools/afrtest/run_f5.sh`. 30 warm-up frames, then 900 / 600 / 300
measured frames at 6 / 12 / 24 ms. GPU0 was 64-69% busy with desktop apps
before each run, and GPU1 had no other work. Transport: `link` (sync_fd), pacer on.

Baselines: **GPU1 alone** (no desktop, the clean 1-GPU number) and **GPU0
alone** (with the desktop, as a single-GPU game would run on this PC).

| Cost | Run | avg fps | vs GPU1 | vs GPU0 | 1% low | interval_cv | runts | util GPU0 / GPU1 % | PCIe GPU1 TX / GPU0 RX MB/s | GPU1 link | copy p50 / wait p95 ms | pacer hold p50 ms |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| 6 ms | GPU0 alone | 120.7 | 0.72x | 1.00x | 86.6 | 0.148 | 0 | 100 / 0 | - / 278 | (idle) | - | - |
| 6 ms | GPU1 alone | 167.0 | 1.00x | 1.38x | 165.8 | 0.002 | 0 | 66 / 98 | 1 / 384 | Gen4 x4 | - | - |
| 6 ms | AFR 1:1 | 239.5 | 1.43x | 1.99x | 151.9 | 0.114 | 0 | 99 / 91 | 1848 / 2354 | Gen4 x4 | 2.58 / 16.59 | 3.41 |
| 6 ms | **AFR 2:3** | **271.8** | **1.63x** | **2.25x** | **238.9** | **0.031** | **0** | 100 / 97 | 2514 / 3117 | Gen4 x4 | 2.59 / 2.78 | 2.25 |
| 6 ms | AFR 4:5 | 268.9 | 1.61x | 2.23x | 149.9 | 0.122 | 0 | 98 / 93 | 2308 / 2864 | Gen4 x4 | 2.59 / 12.21 | 3.43 |
| 12 ms | GPU0 alone | 68.0 | 0.82x | 1.00x | 55.0 | 0.091 | 0 | 100 / 0 | - / 203 | (idle) | - | - |
| 12 ms | GPU1 alone | 83.4 | 1.00x | 1.23x | 83.1 | 0.001 | 0 | 66 / 100 | 1 / 384 | Gen4 x4 | - | - |
| 12 ms | AFR 1:1 | 136.6 | 1.64x | 2.01x | 95.4 | 0.093 | 0 | 100 / 95 | 1055 / 1390 | Gen4 x4 | 2.55 / 26.85 | 5.68 |
| 12 ms | **AFR 2:3** | **137.5** | **1.65x** | **2.02x** | **125.7** | **0.023** | **0** | 97 / 100 | 1277 / 1716 | Gen4 x4 | 2.58 / 2.81 | 4.73 |
| 12 ms | AFR 4:5 | 148.6 | 1.78x | 2.18x | 110.0 | 0.103 | 0 | 99 / 99 | 1275 / 1646 | Gen4 x4 | 2.58 / 2.76 | 3.58 |
| 24 ms | GPU0 alone | 37.0 | 0.89x | 1.00x | 32.7 | 0.050 | 0 | 100 / 0 | - / 116 | (idle) | - | - |
| 24 ms | GPU1 alone | 41.7 | 1.00x | 1.13x | 41.6 | 0.001 | 0 | 67 / 100 | 1 / 384 | Gen4 x4 | - | - |
| 24 ms | AFR 1:1 | 73.7 | 1.77x | 1.99x | 59.3 | 0.058 | 0 | 100 / 96 | 573 / 770 | Gen4 x4 | 2.55 / 46.25 | 7.71 |
| 24 ms | **AFR 2:3** | **69.2** | **1.66x** | **1.87x** | **60.4** | **0.029** | **0** | 95 / 100 | 643 / 978 | Gen4 x4 | 2.56 / 2.76 | 9.15 |
| 24 ms | AFR 4:5 | 74.7 | 1.79x | 2.02x | 56.3 | 0.104 | 0 | 97 / 100 | 644 / 881 | Gen4 x4 | 2.58 / 2.75 | 7.02 |

Extra run outside the runner (`afrtest` alone, same settings), 3 ms per frame:
GPU1 alone 331.1 fps (1% low 325.2, cv 0.005); AFR 2:3 485.3 fps (1.47x) but
1% low 208.6, interval_cv 0.194, 3.5% stutter, 0 runts. GPU0's desktop load was not recorded for this
run (62-69% in the F5 runs). The same case measured again under the runner (P1b-2, GPU0 84-90% busy)
gave 1.37x (454.7 vs 331.0 fps), and 1.00x at 1.5 ms.

Columns:
- `copy p50` = the link's own GPU timing, from GPU1 copy-out start to GPU0
  copy-in end. `wait p95` = from GPU1 render end until the frame is ready on GPU0.
  That includes time queued behind earlier frames.
- PCIe numbers are NVML bus counters, about 1.0-1.4x the payload (P0). In the
  single-GPU rows, GPU0's RX is desktop traffic. GPU0 stayed at Gen5 x16 in all runs.
- `pacer hold` = how long the pacer delayed a ready frame to even out spacing.
  It adds latency.

### Reading it

- **Speed**: every AFR run is faster than either GPU alone. The 2:3 split
  gives 1.63x / 1.65x / 1.66x the clean GPU1 at 6 / 12 / 24 ms, and 1.87-2.25x
  GPU0 with the desktop. It doesn't reach 2x because GPU0 loses about 20-30%
  of its time to the desktop (68.0 vs 83.4 fps at 12 ms), not because of the link.
- **Split**: 1:1 lets the desktop-slowed GPU0 set the pace. Frames from GPU1
  then wait up to 27-46 ms (p95), and at 6 ms it drops to 1.43x. 4:5 has the
  highest average fps at 12 and 24 ms, but GPU0 is then near its limit, and
  desktop noise makes spacing uneven (cv 0.10). **2:3 is the recommended
  split on this PC**: GPU1 sets the pace, GPU0 has slack for the desktop, and
  spacing stays even (cv 0.023-0.031 in these runs, up to 0.042 in the repeats).
- **1% lows**: with the 2:3 split better than both single-GPU baselines at every
  cost (e.g. 12 ms: 125.7 vs 83.1 on GPU1 alone); 1:1 and 4:5 are worse than
  GPU1 alone at 6 ms (151.9 and 149.9 vs 165.8).
- **Pacing**: 0 runts and 0 stutter frames in all 9 AFR runs. AFR spacing
  (cv 0.02-0.03 with 2:3) is far smoother than GPU0 alone (cv 0.05-0.15), but
  not as perfectly regular as the idle GPU1 alone (cv 0.001-0.002).
- **Link**: 2.55-2.59 ms per frame copy (p50), the same as P0. 0 slow copies
  (> 6 ms). GPU1 stayed at Gen4 x4 in every sample, so no Gen2 dips with
  GPU1 rendering. Peak load was 2.5 GB/s from GPU1 at 6 ms, well under the
  ~6 GB/s measured.
- **Where it stops scaling**: at 3 ms per frame (485 fps shown) AFR is still
  1.47x but 1% lows fall to 64% of GPU1 alone. The cost per shown frame on
  the CPU side (one loop, in-order waits, sleep timing) and on the GPU0 side
  (copy-in plus desktop) no longer fits in 2 ms reliably. Scaling holds from
  6 ms per frame (about 270 fps shown) upward.
- **Transports**: the CPU-memcpy stand-in gave the same fps as the link at
  12 ms 1:1 (136.9 vs 137.0) at the cost of about 1 ms of CPU per frame.
  The link needs no CPU copy.

### Verdict against the P1 success criteria

| Criterion | Result | Pass |
|---|---|---|
| Clearly above 1.5x one GPU | 2:3 split: 1.63-1.66x GPU1 alone, 1.87-2.25x GPU0 alone, at 6-24 ms | ✓ |
| 1% lows not worse | Better than both baselines at 6-24 ms (e.g. 125.7 vs 83.1 fps at 12 ms) | ✓ |
| No runts | 0 runts in all 9 AFR runs (and in the 3 ms run) | ✓ |

Caveat: at 3 ms per frame the 1% lows are worse than one GPU.

### Correctness (hash check)

Every shown frame 0-119 was read back from GPU0 and hashed (FNV-1a of the
whole RGBA8 image), at 12 ms cost:

| Run | Equal to single-GPU (GPU1) hash | GPU1-rendered frames equal |
|---|---|---|
| GPU0 alone | 120 / 120 | - |
| AFR 1:1, link sync_fd | 120 / 120 | 60 / 60 |
| AFR 2:3, link sync_fd | 120 / 120 | 72 / 72 |
| AFR 2:3, link CPU-wait | 120 / 120 | 72 / 72 |
| AFR 2:3, CPU-memcpy transport | 120 / 120 | 72 / 72 |

120 different hashes (every frame differs), none blank. A GPU1 frame dumped
after the copy looks correct.

## Not checked

- A real swapchain present on GPU0 (all runs headless; present = paced
  completion time on GPU0).
- Latency from input to screen. The pacer hold (2-9 ms p50) and the GPU1
  queue add latency; not measured end to end.
- A split chosen automatically from measured GPU speed (the split is a flag).
- Splits other than 1:1, 2:3, 4:5 and 3:5 (3:5 at 12 ms only, outside the runner:
  132.1 fps, cv 0.087).
- Repeats: the table above is one run per configuration. Repeats are in
  P1b-4 (3 runs each, [P1b-RESULTS.md](P1b-RESULTS.md)) and in an independent
  36-run repeat of the F5 settings (raw files not in this repository): 2:3 over
  GPU1 alone 1.63 / 1.65 / 1.65x at 6 / 12 / 24 ms. F2 shows 0.3% spread on
  GPU1; GPU0 with the desktop is noisier.
- The Gen2 keep-alive helper (not needed: GPU1 rendered >= 3 ms per frame).
- Validation layer (not installed here), other resolutions, FP16 frames,
  other GPUs or drivers, Windows, long runs (all runs 2-10 s).

## Reproduce

```sh
cmake -S tools/afrtest -B build/afrtest -G Ninja && cmake --build build/afrtest
build/afrtest/afrtest --gpu gpu1 --target-ms 12 --frames 600 --out build/runs/gpu1-cal
build/afrtest/afrtest --gpu gpu0 --steps 584 --frames 600 --out build/runs/gpu0
build/afrtest/afrtest --gpu gpu1 --steps 584 --frames 100 --warmup 0 --hash-every 10 --out build/runs/hash-gpu1
# F4/F5
build/afrtest/afrtest --gpus gpu0,gpu1 --split 2:3 --steps 584 --frames 600 --out build/runs/afr
tools/afrtest/run_f5.sh build/f5          # the whole F5 table through the bench runner
build/afrtest/afrtest --gpus gpu0,gpu1 --split 2:3 --steps 584 --frames 120 --warmup 0 --hash-every 1 --out build/runs/afr-hash
```
