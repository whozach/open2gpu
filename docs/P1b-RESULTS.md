# P1b results (AFR robustness on the test PC)

Pacer in all runs below: `ema` (`FramePacer`; then called "pacer on"), or `off` where a
run says so. The default is now `tick` (docs/afr-design.md section 5); it has no two-GPU measurement yet.

Status: all four parts measured on an idle GPU pair (GPU1 0% other load,
GPU0 84-90% busy with desktop work), one run at a time with no other test on
the GPUs, 2026-12-06. Earlier runs shared with a game on GPU1, or overlapping
another test, are not used. Open item: the automatic split loses 1% lows
against a fixed 2:3 split (P1b-1); a fix (snap to short patterns) is proposed,
not built.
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

## P1b-2: the low-cost case (done, idle pair)

Question: why are AFR's 1% lows below GPU1 alone at 3 ms per frame, and from
what frame cost on does AFR pay off? 28 runs, 2026-12-06 00:17-00:21, one at
a time under the GPU lock, GPU1 idle (0%) before each run, GPU0 desktop load
86-89% before / 95-100% during. Folder `build/p1b-idle2-lowcost`, report
`tools/afrtest/p1b_report.py lowcost`.

| Cost | GPU1 alone fps / 1% low | GPU0 alone fps / 1% low | AFR 2:3 fps / 1% low | AFR auto fps / 1% low | AFR 2:3 vs GPU1: fps / 1% low |
|---|---|---|---|---|---|
| 1.5 ms | 653.8 / 604.2 | 275.3 / 136.7 | 653.8 / 237.7 | 665.4 / 272.3 | 1.00x / 0.39x |
| 3 ms | 331.0 / 325.2 | 187.9 / 111.0 | 454.7 / 202.2 | 482.1 / 275.3 | 1.37x / 0.62x |
| 4.5 ms | 220.5 / 217.4 | 141.7 / 95.6 | 347.7 / 177.2 | 343.4 / 258.8 | 1.58x / 0.82x |
| 6 ms | 166.8 / 165.0 | 115.4 / 79.3 | 271.3 / 225.2 | 270.0 / 196.8 | 1.63x / 1.36x |
| 12 ms (P1b-1 runs) | 83.1 / 82.8 | - | 137.1 / 120.5 | 143.4 / 103.8 | 1.65x / 1.46x |

### Cause

- **All of the slowest 1% of intervals are GPU0 frames still rendering**
  (0% from GPU1 frames at 1.5-4.5 ms with 2:3). The frame loop is waiting for
  GPU0's own render (4.9 ms at 3 ms cost) while copy waits are 0.
- **GPU0 is shared with the desktop**: a 3 ms frame costs GPU0 5.1 ms median
  and 9.6 ms p99 of GPU time (desktop work runs between our frames); GPU1
  needs 3.2 ms. GPU0 alone at 3 ms only reaches 1% low 111 fps (8.95 ms slow
  intervals). At low cost a GPU0 frame is due every few ms, so each desktop
  burst on GPU0 becomes a visible slow interval.
- **Not the cause** (measured): CPU wake-up lateness (sleep late p99
  0.06 ms), copy waits (0 ms in the slow intervals), submit blocking (separate
  submit thread: 1% low within 7%), frames in flight (2 / 3 / 4: 1% low
  201.8 / 202.2 / 223.2), busy-wait timing (`--spin-us 300`: 201.9).
- **Pacer off is much worse**: 1% low 110 fps, 408 runts in 1000 frames.

### Where AFR stops paying off (this PC, this desktop load)

- **Average fps**: AFR pays from ~3 ms per frame (1.37x); at 1.5 ms it is
  1.00x (no gain).
- **1% lows with a fixed 2:3 split**: AFR is worse than GPU1 alone below
  ~5 ms per frame (GPU1 alone above ~200 fps) and better from 6 ms (1.36x).
- **1% lows with the automatic split**: AFR is better from ~4 ms (4.5 ms:
  258.8 vs 217.4, 1.19x), still worse at 3 ms (275.3 vs 325.2). It gives GPU0
  fewer frames when GPU0's measured cost is high.

### What to do (proposal)

- Use GPU1 alone (AFR off) when GPU1's own frame time is under ~4 ms
  (> 250 fps); AFR with the automatic split from ~4 ms; both thresholds
  measured with GPU0 85-90% busy with desktop work and will move with it.
  Not built yet: needs a switch that watches GPU1's frame cost (the split
  controller already measures it).
- Keep the pacer on in all cases.

## P1b-1: automatic split (measured; needs one more change)

`--split auto` (`core/afr/split.h`): per-GPU median busy time per frame over
the last 48 frames; every 24 frames the display GPU's share moves (at most
0.02) toward the share that keeps GPU1 the pacesetter and GPU0 loaded to
`--headroom` (default 0.85), fractional shares routed by credit. 17 runs
00:13-00:17 (`build/p1b-idle2-split`) + 7 runs 00:33-00:35 with other headroom
values (`build/p1b-idle2-hr-split`). GPU0 load before each run 87-90%.

| Cost | Split | avg fps | 1% low | interval cv | final GPU0 share | GPU0 / GPU1 cost per frame ms |
|---|---|---|---|---|---|---|
| 6 ms | 1:1 | 229.9 | 139.9 | 0.123 | 0.500 | 8.44 / 6.00 |
| 6 ms | **2:3** | **271.2** | **223.1** | 0.039 | 0.400 | 7.85 / 6.22 |
| 6 ms | 4:5 | 257.8 | 146.8 | 0.128 | 0.444 | 8.51 / 6.25 |
| 6 ms | auto (0.85) | 269.2 | 202.7 | 0.072 | 0.404 | 7.94 / 6.14 |
| 6 ms | auto 0.75 | 263.8 | 197.7 | 0.080 | 0.383 | 7.83 / 6.20 |
| 6 ms | auto 0.70 | 256.2 | 179.2 | 0.084 | 0.363 | 7.16 / 6.20 |
| 12 ms | 1:1 | 132.5 | 93.2 | 0.091 | 0.500 | 14.68 / 12.05 |
| 12 ms | **2:3** | 137.1 | **120.5** | 0.027 | 0.400 | 13.79 / 12.10 |
| 12 ms | 4:5 | **147.9** | 106.9 | 0.105 | 0.444 | 14.75 / 12.24 |
| 12 ms | auto (0.85) | 143.4 | 103.8 | 0.082 | 0.425 | 13.89 / 12.24 |
| 12 ms | auto 0.75 | 139.3 | 106.5 | 0.058 | 0.416 | 12.84 / 12.20 |
| 12 ms | auto 0.70 | 135.1 | 98.5 | 0.099 | 0.384 | 12.86 / 12.24 |
| 24 ms | 1:1 | 72.6 | 58.1 | 0.065 | 0.500 | 27.25 / 24.11 |
| 24 ms | **2:3** | 68.9 | **60.0** | 0.029 | 0.400 | 25.41 / 24.25 |
| 24 ms | 4:5 | 74.4 | 54.3 | 0.106 | 0.444 | 26.66 / 24.26 |
| 24 ms | auto (0.85) | **75.0** | 47.8 | 0.112 | 0.440 | 26.73 / 24.26 |
| 24 ms | auto 0.75 | 71.7 | 47.3 | 0.096 | 0.416 | 25.43 / 24.26 |
| 24 ms | auto 0.70 | 70.2 | 45.3 | 0.129 | 0.385 | 25.54 / 24.27 |

A separate submit thread (`auto+st`) changed nothing (within 1% avg fps; 1%
lows within run-to-run spread, see P1b-4).

Load change: 12 ms scene, a second headless program renders 6 ms frames at
60 fps on GPU0 only for 4 s in the middle of the run.

| Split | before: fps / 1% low | during the burn (after 1 s): fps / 1% low | GPU0 share during | after: fps / 1% low |
|---|---|---|---|---|
| 2:3 (fixed) | 137.1 / 120.4 | 117.3 / 76.0 | 0.400 | 137.2 / 120.5 |
| auto (0.85) | 143.0 / 111.8 | 126.3 / 94.4 | 0.426 -> 0.345 | 145.4 / 111.0 |
| auto 0.75 | 139.9 / 104.6 | 123.3 / 82.2 | 0.410 -> 0.337 | 139.9 / 112.2 |

Reading it:

- **The controller works as a controller**: it finds GPU0's capacity (shares
  final shares 0.39-0.44 over the 18 automatic runs of P1b-4, 3-9 moves per
  run, starting from 0.50) and moves GPU0's share
  down within ~1 s when GPU0 gets extra load (0.43 -> 0.35), back up after.
  During the burn it keeps 1% lows 24% higher than the fixed 2:3 split.
- **It gains average fps** at 12 / 24 ms (+5% / +9% over 2:3) by giving GPU0
  more frames, **but loses 1% lows** (-14% / -20%). Lowering the target load
  does not bring the lows back (0.70: share 0.38, below 2:3's 0.40, still
  98.5 vs 120.5 at 12 ms). The 1% lows follow the shape of the frame order:
  2:3 is a fixed 5-frame pattern; a fractional share such as 0.416 gives an
  irregular order, and the pacer's per-GPU timing then shows uneven gaps
  (interval cv 0.06-0.13 vs 0.03). 4:5 is regular but loads GPU0 ~97%
  (0.444 x 147.9 fps x 14.75 ms), which also costs lows.
- **Proposal (not built)**: let the controller pick only short patterns
  (1:1, 2:3, 1:2, 1:3, ... share = a/b with b <= 5), the largest one whose
  load on GPU0 stays under the headroom, and switch with hysteresis. On an
  idle desktop that is 2:3 (best measured); under GPU0 load it would step to
  1:2. Needs one short GPU slot to check.

## P1b-4: F5 configurations, 3 repeats each

45 runs 00:21-00:33 (`build/p1b-idle2-repeat`), configurations interleaved
(each pass runs every configuration once, 5 s pause between runs). Mean ±
sample stddev (min-max) over 3 runs. GPU0 desktop load before each run
84-89% (F5 had 62-69%, so compare only with care); GPU1 idle (0%).

| Config | avg fps | 1% low | interval cv | runts |
|---|---|---|---|---|
| 6 ms GPU1 alone | 166.8 ± 0.3 (166.4-167.0) | 164.1 ± 1.3 (162.7-165.4) | 0.005 | 0 |
| 6 ms GPU0 alone | 115.6 ± 0.7 (114.7-116.0) | 79.8 ± 0.4 (79.4-80.2) | 0.169 | 1 |
| 6 ms AFR 2:3 | 271.7 ± 0.8 (270.8-272.2) | 223.9 ± 3.1 (221.2-227.3) | 0.041 | 0 |
| 6 ms AFR auto | 270.2 ± 0.6 (269.7-270.8) | 190.5 ± 8.6 (183.3-200.0) | 0.073 | 0 |
| 6 ms AFR auto + submit thread | 269.4 ± 1.3 (267.9-270.3) | 201.1 ± 16.6 (190.2-220.2) | 0.067 | 0 |
| 12 ms GPU1 alone | 83.2 ± 0.0 (83.2-83.3) | 82.7 ± 0.1 (82.6-82.8) | 0.002 | 0 |
| 12 ms GPU0 alone | 66.6 ± 0.2 (66.3-66.7) | 53.8 ± 0.2 (53.6-54.0) | 0.099 | 0 |
| 12 ms AFR 2:3 | 137.1 ± 0.2 (136.9-137.2) | 119.8 ± 1.9 (117.7-121.3) | 0.030 | 0 |
| 12 ms AFR auto | 143.4 ± 0.3 (143.0-143.6) | 103.8 ± 1.3 (102.9-105.3) | 0.082 | 0 |
| 12 ms AFR auto + submit thread | 143.5 ± 0.6 (142.8-144.0) | 104.6 ± 2.4 (102.6-107.3) | 0.077 | 0 |
| 24 ms GPU1 alone | 41.7 ± 0.0 (41.7-41.7) | 41.5 ± 0.0 (41.5-41.6) | 0.001 | 0 |
| 24 ms GPU0 alone | 36.6 ± 0.0 (36.5-36.6) | 32.0 ± 0.2 (31.8-32.2) | 0.058 | 0 |
| 24 ms AFR 2:3 | 69.2 ± 0.0 (69.1-69.2) | 60.2 ± 1.1 (59.3-61.5) | 0.030 | 0 |
| 24 ms AFR auto | 75.1 ± 0.1 (75.0-75.2) | 47.0 ± 0.6 (46.7-47.7) | 0.113 | 0 |
| 24 ms AFR auto + submit thread | 75.1 ± 0.1 (75.1-75.2) | 47.2 ± 0.7 (46.4-47.7) | 0.113 | 0 |

AFR 2:3 over GPU1 alone (ratio of means, worst/best pairing): 6 ms 1.63x
(1.62-1.64), 12 ms 1.65x (1.64-1.65), 24 ms 1.66x (1.66-1.66). Over GPU0
alone: 2.35x / 2.06x / 1.89x. Average fps repeats within 1%; 1% lows within
3% for 2:3 and up to 15% for the automatic split.

## Stall every 850 frames (extra check for the testers)

3 runs, 12 ms scene, 2070 measured frames, no image hashing, 00:12-00:14
(`build/p1b-idle2-stall`, script `tools/afrtest/run_p1b_stall.sh`).

- AFR 2:3: the gap between two submits is 2.3 ms longer than usual at frame
  851 and 1.7 ms at 1701 (also 2.1-2.3 ms at 1696 and 1703, 1.9 ms at 1428).
  On an idle pair it is no larger than other single hitches.
- AFR 1:1: nothing at 851 / 1701 (largest extra gaps 3.1-3.6 ms at other
  frames, no 850-frame pattern).
- GPU1 alone: no gap more than 1 ms over normal.

Not checked: the cause (a driver-side guess, unverified); runs longer than
2100 frames.

## Earlier observations (runs not used for numbers)

- With a game on GPU1 (CPU and GPU1 shared), the CPU wake-up overshoot grew
  to 3.5-9.7 ms p99 and one run showed a 93 ms freeze inside one submit call
  to GPU1. `--submit-thread` keeps such a stall away from the pacing of frames
  that are already finished; on an idle pair it changes nothing.
