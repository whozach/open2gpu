# P1b results (AFR robustness on the test PC)

Status: P1b-3 (latency) done on an idle GPU pair. P1b-1 (automatic split),
P1b-2 (low-cost case) and P1b-4 (repeats) are waiting for a clean rerun:
their first idle-pair runs overlapped another test on the same GPUs.
Program: `tools/afrtest` (headless). Scripts: `tools/afrtest/run_p1b_*.sh`,
report helper `tools/afrtest/p1b_report.py`.

## Setup (all P1b runs)

- 2x RTX 5070 Ti, NVIDIA driver 620.85.02. GPU0: PCIe Gen5 x16, drives the
  desktop. GPU1: PCIe Gen4 x4 (chipset slot), no display.
- Scene `raymarch-v1`, 2560x1440 RGBA8, cost knob `--steps` (0.0205 ms per
  step on GPU1), no data from earlier frames.
- Every run goes through the bench runner (`tools/bench`), which samples both
  GPUs at 10 Hz and records 3 s of GPU load before launch.
- **Desktop load on GPU0 was much higher than in P1/F5**: 87-90% busy before
  each run (desktop compositor 56-71% of the GPU, plus desktop apps and a
  video encoder), versus 62-69% in F5. GPU1 had no other work (0%).
- "Shown" (`present_ns`) = the paced time after a frame is complete on GPU0,
  the same for 1 and 2 GPUs (see `docs/P1-RESULTS.md`, F4).

## P1b-3: latency (done, idle pair)

Latency = from the CPU submitting a frame's GPU work to the frame being shown,
per frame. `q` = frames queued per GPU (`--inflight`). 600 / 900 / 300
measured frames at 12 / 6 / 24 ms. 21 runs, 2026-12-06, one at a time.

| Cost | Run | avg fps | 1% low | runts | latency p50 / p95 / p99 ms | pacer hold p50 ms | GPU0 load before / during % |
|---|---|---|---|---|---|---|---|
| 6 ms | GPU1 alone, q2 | 166.5 | 163.8 | 0 | 12.01 / 12.02 / 12.04 | - | 87 / 87 |
| 6 ms | GPU1 alone, q3 | 166.4 | 164.5 | 0 | 18.02 / 18.04 / 18.06 | - | 88 / 88 |
| 6 ms | AFR 2:3, q2 | 271.8 | 215.4 | 0 | 14.37 / 14.99 / 15.27 | 2.13 | 88 / 98 |
| 6 ms | AFR 2:3, q3 | 271.4 | 222.5 | 0 | 18.74 / 22.34 / 22.61 | 2.33 | 90 / 96 |
| 6 ms | AFR 2:3, q2, pacer off | 271.3 | 149.5 | 330 | 12.36 / 14.45 / 15.67 | 0 | 88 / 98 |
| 12 ms | GPU1 alone, q2 | 83.1 | 82.8 | 0 | 24.06 / 24.07 / 24.09 | - | 89 / 88 |
| 12 ms | GPU1 alone, q3 | 83.1 | 81.7 | 0 | 36.09 / 36.11 / 36.14 | - | 88 / 89 |
| 12 ms | AFR 2:3, q2 | 137.0 | 122.6 | 0 | 28.88 / 29.41 / 29.57 | 4.59 | 88 / 98 |
| 12 ms | AFR 2:3, q3 | 137.0 | 117.6 | 0 | 36.87 / 44.04 / 44.30 | 4.79 | 88 / 98 |
| 12 ms | AFR 2:3, q2, pacer off | 137.2 | 79.6 | 240 | 24.32 / 24.70 / 25.05 | 0 | 89 / 98 |
| 24 ms | GPU1 alone, q2 | 41.6 | 41.5 | 0 | 48.11 / 48.13 / 48.15 | - | 88 / 88 |
| 24 ms | GPU1 alone, q3 | 41.6 | 41.5 | 0 | 72.17 / 72.20 / 72.23 | - | 88 / 88 |
| 24 ms | AFR 2:3, q2 | 68.9 | 60.3 | 0 | 57.50 / 58.46 / 58.79 | 9.02 | 88 / 96 |
| 24 ms | AFR 2:3, q3 | 68.9 | 60.2 | 0 | 72.93 / 87.20 / 87.42 | 9.33 | 88 / 96 |
| 24 ms | AFR 2:3, q2, pacer off | 69.0 | 40.6 | 120 | 48.38 / 48.86 / 49.10 | 0 | 87 / 96 |

The same AFR runs with a separate submit thread (`--submit-thread`) gave the
same numbers: latency within 0.1 ms, avg fps within 0.4%, 1% low within 3%
(e.g. 12 ms q2: 28.90 ms, 137.0 fps, 1% low 121.5). GPU0 load is the mean of
the bench runner's samples over the 3 s before launch / over the whole run.

### Reading it

- **One GPU**: latency is the queue depth times the frame time (q2 = 2.0
  frames, q3 = 3.0 frames), as expected for a GPU-bound loop.
- **AFR with q2 and the pacer** adds +2.4 / +4.8 / +9.4 ms over one GPU with
  q2, at 6 / 12 / 24 ms. That is about 0.4 frame times, and it is almost all
  pacer hold (2.1 / 4.6 / 9.0 ms p50). Submit to ready-on-GPU0 (render +
  copy) is 11.2 / 22.0 / 43.8 ms p50, shorter than one GPU's 12.0 / 24.1 /
  48.1 ms; the hold then adds the rest.
- **AFR with q3** has about the same latency as one GPU with q3 at 12 ms
  (36.9 vs 36.1 ms), with a longer tail (p95 44 vs 36 ms). It is no smoother
  than q2 (1% low 117.6 vs 122.6 at 12 ms).
- **Pacer off** gives one-GPU q2 latency (24.3 vs 24.1 ms at 12 ms) but
  brings back AFR micro-stutter: 240 runts in 600 frames, 1% low 79.6
  instead of 122.6. The pacer's hold is the price of even spacing.

### Recommendation

- **2 frames queued per GPU, pacer on**, as the default for AFR. It is as
  smooth as 3 (same 1% lows within noise), and 4-15 ms quicker. Compared to
  a single GPU with the usual 3-frame queue, AFR q2 is lower latency at every
  cost (14.4 vs 18.0, 28.9 vs 36.1, 57.5 vs 72.2 ms) while giving 1.63-1.66x
  the frame rate.
- Keep the pacer on. Its hold (about 0.4 frame times) is what buys runt-free
  output.
- Latency-sensitive later work: the hold could shrink by letting the pacer aim
  for 1 x the target interval instead of holding the early frame (fewer ms,
  slightly more uneven); not tested.

Not checked: input-to-photon latency (no display, no input path in a headless
test); latency with a real swapchain on GPU0; the automatic split (runs used
2:3).

## P1b-1, P1b-2, P1b-4: waiting for a clean rerun

Code and scripts are in place: `--split auto` (`core/afr/split.h`),
`--submit-thread`, per-frame wait/sleep/submit columns in `frames-detail.csv`.
The first runs (one series shared with a game on GPU1, one series on an idle
pair that overlapped another test) are not used for results. Preliminary
observations, to be checked by the rerun:

- The automatic split moves the display GPU's share in the right direction
  when either GPU gets extra load (e.g. GPU0 share 0.48 -> 0.34 during a
  burn on GPU0, then back up after it; up to 0.66 when GPU1 was loaded).
- At 3 ms per frame the slow 1% of intervals are GPU0 frames still rendering:
  desktop work runs between them (GPU0 cost per frame about 9 ms p99 for a
  3 ms frame). CPU sleep overshoot (0.06 ms p99) and copy waits (0 ms)
  are not the cause on an idle pair. Under CPU load (a game running) the
  sleep overshoot grew to 3.5-9.7 ms p99.
- One run with a game on GPU1 showed a 93 ms freeze of the frame loop inside
  one submit call to GPU1; `--submit-thread` keeps such a stall away from the
  pacing of already finished frames.
