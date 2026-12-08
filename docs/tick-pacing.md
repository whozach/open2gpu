# Tick pacing: behaviour with variable GPU time (CPU study)

Status: CPU simulation only (no GPU use), 2026-12-06. Program:
`core/tests/tick_study.cpp` (`o2g_tick_study`, built with the core tests;
`o2g_tick_study --csv` for raw numbers). Not measured on GPUs yet: the GPU
plan is `tools/afrtest/GPU-PLAN.md`.

## Model

Two GPUs render alternate frames (1:1). A frame starts when its GPU is free
and when the frame three before it has been shown (three images, like a
swapchain). GPU1's frames reach the display GPU 2 ms later (the copy). The
pacer picks the show time; frames are shown in order (a dropped frame, in the
latest-ready case, frees its image at the tick where it is dropped). 4000 frames per case,
the first 10% skipped. Per-GPU frame time = 2000 / (combined rate) ms with
+-3% noise unless stated. `tick` runs on a clock grid (ticks at whole
multiples of the period). Latency = frame start to shown.

## What it shows

1. **At or above the tick rate**, `tick` shows exactly one frame per tick:
   perfectly even (cv 0.000), capped at the tick rate (300 fps of GPU work ->
   165 fps shown). The queue stays full, so latency is about three ticks
   (18.2 ms at 165 Hz vs 8.7 ms for `ema` at 300 fps).
2. **Below the tick rate**, every interval is a whole number of ticks: a mix
   of 1-tick (6.06 ms) and 2-tick (12.12 ms) intervals. The 1% low drops to
   the half rate (82.5 fps) as soon as the GPUs fall under 165 fps, while
   `ema` keeps cv 0.024 and a 1% low close to the average:

| Combined GPU rate | `tick` 165 Hz: 1% low / cv / intervals off the median | `ema`: 1% low / cv | `off`: 1% low / runts |
|---|---|---|---|
| 165 fps | 138.1 / 0.044 / 0.2% | 153.6 / 0.024 | 81.7 / 977 |
| 150 fps | 82.5 / 0.279 / 10.6% | 139.7 / 0.024 | 74.3 / 994 |
| 130 fps | 82.5 / 0.350 / 27.1% | 121.2 / 0.024 | 64.4 / 1023 |
| 110 fps | 67.5 / 0.339 / 49.7% | 102.6 / 0.024 | 54.6 / 1027 |
| 90 fps | 55.0 / 0.349 / 43.8% | 84.1 / 0.024 | 44.7 / 1045 |
| 70 fps | 41.3 / 0.371 / 62.0% | 65.4 / 0.024 | 34.7 / 1066 |

   Average fps is the same for `tick` and `ema` below the tick rate; the
   cost is evenness, not throughput. `tick` is still far better than `off`
   (no runts, 1% low above `off` in every row).
3. **A lower tick rate fixes the evenness and costs fps.** At 130 fps of GPU
   work, `tick` at 82.5 Hz (refresh / 2) is perfectly even (cv 0.000, 1% low
   82.5) but shows 82.5 fps instead of 130. It only pays when the GPUs stay
   above the lower rate: at 70 fps, 82.5 Hz snaps again (1% low 41.3), and
   55 Hz is needed.
4. **Variable load** (130 fps +-25% over 2 s, +-10% per frame): `tick` 165 Hz
   1% low 55.0, cv 0.378; `ema` 77.9, 0.202; `off` 49.7 with 862 runts.
   **Step** 200 -> 120 fps: `tick` 82.5 / 0.354; `ema` 105.9 / 0.163.
5. **Unequal GPUs** (120 fps combined, GPU0 30% slower): `tick` 165 Hz 1% low
   55.0, `ema` 71.6, same average fps (104.3).
6. **Two frames unshown instead of three** (a constant limit, `--unshown 2`)
   cuts `tick`'s latency above the refresh rate (300 fps of GPU work: 12.1 ms
   instead of 18.2 ms, still 165 fps, cv 0.000) but costs throughput as soon as
   the GPUs are near or below it: each GPU then has one frame at a time
   (200 fps of work: 142.2 fps shown instead of 165; 130 fps: 110.0 instead
   of 129.8; variable load: 97.6 instead of 128.5).
7. **Latest-ready** (`--latest-ready`: at a frame's tick, if the next frame
   is finished too, it is shown instead and the older one is dropped) also cuts
   latency above the refresh rate (300 fps: 11.3 / 11.7 ms p50 / p99, 165 fps,
   cv 0.000, a third of the frames dropped). Near the refresh rate it gets
   less even (200 fps: 1% low 82.5, cv 0.231, 155.0 fps shown). With unequal
   GPUs it is bad: GPU1's frame is often finished before GPU0's frame's tick, so
   GPU0's frames are dropped (52.1 fps shown, half the frames dropped). Below
   the refresh rate it changes little (1-7% dropped).
8. **Fixed start** (`--fixed-start`, only with `tick`: a frame starts no
   earlier than one tick period after the previous frame's start; class
   `StartCadence` in `core/afr/frame_limits.h`). With a divisor it is the
   "alt-fixed" variant: starts and shows both at refresh / N. Not in
   `o2g_tick_study`; numbers from `o2g_simrun` (afrtest's frame loop on
   simulated GPU timings, `docs/rehearsal.md`; simulated, not measured), two
   GPUs 1:1, 3 frames in flight per GPU, 165 Hz, `--tick-div 2` (82.5 Hz):

| Per-GPU frame time | `tick` /2 | `tick` /2, `--unshown 2` | `tick` /2, `--fixed-start` |
|---|---|---|---|
| 12 ms | 82.5 fps, latency p50 72.7 ms | 82.5 fps, 24.2 ms | 82.5 fps, 18-26 ms |
| 22.5 ms | 82.5 fps, 72.7 ms | 55.0 fps, 36.4 ms | 82.5 fps, 27 ms |

   Without a start limit the frames wait in the queue (all 6 slots full);
   the fixed start takes that wait out and keeps every tick filled. A ring
   of 2 also takes it out, but loses half the rate as soon as two frames in
   flight cannot cover one tick each (22.5 ms row). The fixed start's latency
   depends on where the first start falls on the grid (18 to 28 ms over
   runs of 600 and 1200 frames). The same in a queue model in
   `o2g_core_tests` (12 ms frames, at most 4 frames unshown): p99 latency
   48.5 ms for `tick` /2, 24.2 ms with the fixed start, both 82.5 fps with
   every interval one tick.

## Reading it

- `tick` is the right default on a fixed-refresh display when the game runs
  at or above the refresh rate, and it never produces runts.
- Between half and full refresh rate it shows the usual vsync judder (1- and
  2-tick intervals). The options that use only display facts or user
  settings are: a lower tick rate set by the user or the game's profile
  (`O2G_PACER_HZ`, e.g. refresh / 2), accepting the fps cap; or the opt-in
  `ema`.
- Above the refresh rate, `tick` adds latency through the full queue. A
  lower constant unshown limit (2) or latest-ready cuts it to about two ticks,
  but both lose fps or evenness once the GPUs are not well above the refresh
  rate, and latest-ready drops the slower GPU's frames when the GPUs differ.
  Neither is a default; both are user settings for a game that runs well
  above the refresh rate. A divisor (`O2G_PACER_DIV=N`: tick at refresh / N)
  is the user's way to trade fps for evenness below it.
- With a divisor, the fixed start removes the queue wait without the ring's
  loss of rate: the candidate "alt-fixed" for a GPU comparison against
  `tick` /N alone. It is off by default. For that comparison: a "ring"
  variant is `--unshown N` (at 3 it is the same as the default queue, so
  only 2 is worth a run); a fixed period that is not a whole number of
  refresh periods (a "cap", say 130 Hz on a 165 Hz display) is dropped,
  because on a FIFO display its frames land on a mix of 1- and 2-refresh
  intervals; and results give the display-equivalent numbers (each show
  moved to the first refresh at or after it, at most one per refresh) next
  to the raw ones. With a divisor both are the same, since every show is
  already on the refresh grid.
- For a real swapchain the latest-ready behaviour is the present mode
  `VK_EXT_present_mode_fifo_latest_ready`. A dropped frame's image must still
  reach the temporal history copy (later phases).
- Rule kept by every variant here: the tick period and phase (and the fixed
  start's period, the tick period) come from the display or a user setting,
  never from a time measured on a GPU (see
  docs/afr-design.md section 5, "Inputs rule").

## Full tables

### steady 300 fps

| pacer | avg fps | 1% low | interval cv | runts | intervals off median >25% | latency p50 / p99 ms | dropped |
|---|---|---|---|---|---|---|---|
| tick 165 Hz | 165.0 | 165.0 | 0.000 | 0 | 0.0% | 18.2 / 18.2 | 0.0% |
| tick 82.5 Hz | 82.5 | 82.5 | 0.000 | 0 | 0.0% | 36.4 / 36.4 | 0.0% |
| tick 55 Hz | 55.0 | 55.0 | 0.000 | 0 | 0.0% | 54.5 / 54.5 | 0.0% |
| tick 165 Hz latest-ready | 165.0 | 165.0 | 0.000 | 0 | 0.0% | 11.3 / 11.7 | 33.3% |
| tick 165 Hz, 2 unshown | 165.0 | 165.0 | 0.000 | 0 | 0.0% | 12.1 / 12.1 | 0.0% |
| ema | 299.7 | 279.2 | 0.024 | 0 | 0.0% | 8.7 / 10.0 | 0.0% |
| off | 299.7 | 148.1 | 0.558 | 872 | 76.8% | 7.7 / 8.9 | 0.0% |

### steady 200 fps

| pacer | avg fps | 1% low | interval cv | runts | intervals off median >25% | latency p50 / p99 ms | dropped |
|---|---|---|---|---|---|---|---|
| tick 165 Hz | 165.0 | 165.0 | 0.000 | 0 | 0.0% | 18.2 / 18.2 | 0.0% |
| tick 82.5 Hz | 82.5 | 82.5 | 0.000 | 0 | 0.0% | 36.4 / 36.4 | 0.0% |
| tick 55 Hz | 55.0 | 55.0 | 0.000 | 0 | 0.0% | 54.5 / 54.5 | 0.0% |
| tick 165 Hz latest-ready | 155.0 | 82.5 | 0.231 | 0 | 6.5% | 12.1 / 16.5 | 19.8% |
| tick 165 Hz, 2 unshown | 142.2 | 82.5 | 0.316 | 0 | 16.1% | 12.1 / 18.2 | 0.0% |
| ema | 199.8 | 186.2 | 0.024 | 0 | 0.0% | 12.1 / 15.0 | 0.0% |
| off | 199.8 | 98.9 | 0.565 | 934 | 82.6% | 11.0 / 12.3 | 0.0% |

### steady 165 fps

| pacer | avg fps | 1% low | interval cv | runts | intervals off median >25% | latency p50 / p99 ms | dropped |
|---|---|---|---|---|---|---|---|
| tick 165 Hz | 164.7 | 138.1 | 0.044 | 0 | 0.2% | 16.7 / 18.2 | 0.0% |
| tick 82.5 Hz | 82.5 | 82.5 | 0.000 | 0 | 0.0% | 36.4 / 36.4 | 0.0% |
| tick 55 Hz | 55.0 | 55.0 | 0.000 | 0 | 0.0% | 54.5 / 54.5 | 0.0% |
| tick 165 Hz latest-ready | 159.8 | 82.5 | 0.171 | 0 | 3.2% | 16.5 / 18.2 | 2.9% |
| tick 165 Hz, 2 unshown | 110.0 | 82.5 | 0.333 | 0 | 50.0% | 18.2 / 18.2 | 0.0% |
| ema | 164.9 | 153.6 | 0.024 | 0 | 0.0% | 14.3 / 18.2 | 0.0% |
| off | 164.9 | 81.7 | 0.569 | 977 | 83.4% | 13.1 / 14.5 | 0.0% |

### steady 150 fps

| pacer | avg fps | 1% low | interval cv | runts | intervals off median >25% | latency p50 / p99 ms | dropped |
|---|---|---|---|---|---|---|---|
| tick 165 Hz | 149.1 | 82.5 | 0.279 | 0 | 10.6% | 17.6 / 21.4 | 0.0% |
| tick 82.5 Hz | 82.5 | 82.5 | 0.000 | 0 | 0.0% | 36.4 / 36.4 | 0.0% |
| tick 55 Hz | 55.0 | 55.0 | 0.000 | 0 | 0.0% | 54.5 / 54.5 | 0.0% |
| tick 165 Hz latest-ready | 142.9 | 82.5 | 0.313 | 0 | 15.5% | 17.1 / 21.0 | 4.4% |
| tick 165 Hz, 2 unshown | 110.0 | 82.5 | 0.333 | 0 | 50.0% | 18.2 / 18.2 | 0.0% |
| ema | 149.9 | 139.7 | 0.024 | 0 | 0.0% | 15.6 / 20.0 | 0.0% |
| off | 149.9 | 74.3 | 0.570 | 994 | 84.5% | 14.3 / 15.7 | 0.0% |

### steady 130 fps

| pacer | avg fps | 1% low | interval cv | runts | intervals off median >25% | latency p50 / p99 ms | dropped |
|---|---|---|---|---|---|---|---|
| tick 165 Hz | 129.8 | 82.5 | 0.350 | 0 | 27.1% | 19.5 / 23.4 | 0.0% |
| tick 82.5 Hz | 82.5 | 82.5 | 0.000 | 0 | 0.0% | 36.4 / 36.4 | 0.0% |
| tick 55 Hz | 55.0 | 55.0 | 0.000 | 0 | 0.0% | 54.5 / 54.5 | 0.0% |
| tick 165 Hz latest-ready | 127.9 | 82.5 | 0.352 | 0 | 29.0% | 19.4 / 23.3 | 1.4% |
| tick 165 Hz, 2 unshown | 110.0 | 82.5 | 0.333 | 0 | 50.0% | 18.2 / 18.2 | 0.0% |
| ema | 129.9 | 121.2 | 0.024 | 0 | 0.0% | 17.7 / 23.0 | 0.0% |
| off | 129.9 | 64.4 | 0.574 | 1023 | 85.4% | 16.4 / 17.8 | 0.0% |

### steady 110 fps

| pacer | avg fps | 1% low | interval cv | runts | intervals off median >25% | latency p50 / p99 ms | dropped |
|---|---|---|---|---|---|---|---|
| tick 165 Hz | 109.9 | 67.5 | 0.339 | 0 | 49.7% | 22.3 / 26.4 | 0.0% |
| tick 82.5 Hz | 82.5 | 82.5 | 0.000 | 0 | 0.0% | 36.4 / 36.4 | 0.0% |
| tick 55 Hz | 55.0 | 55.0 | 0.000 | 0 | 0.0% | 54.5 / 54.5 | 0.0% |
| tick 165 Hz latest-ready | 108.5 | 55.0 | 0.350 | 0 | 51.2% | 22.2 / 26.3 | 1.3% |
| tick 165 Hz, 2 unshown | 82.5 | 55.0 | 0.500 | 1799 | 50.0% | 24.2 / 24.2 | 0.0% |
| ema | 109.9 | 102.6 | 0.024 | 0 | 0.0% | 20.6 / 27.2 | 0.0% |
| off | 109.9 | 54.6 | 0.578 | 1027 | 86.6% | 19.2 / 20.7 | 0.0% |

### steady 90 fps

| pacer | avg fps | 1% low | interval cv | runts | intervals off median >25% | latency p50 / p99 ms | dropped |
|---|---|---|---|---|---|---|---|
| tick 165 Hz | 89.9 | 55.0 | 0.349 | 0 | 43.8% | 26.3 / 30.4 | 0.0% |
| tick 82.5 Hz | 82.5 | 82.5 | 0.000 | 0 | 0.0% | 36.4 / 36.4 | 0.0% |
| tick 55 Hz | 55.0 | 55.0 | 0.000 | 0 | 0.0% | 54.5 / 54.5 | 0.0% |
| tick 165 Hz latest-ready | 89.2 | 54.5 | 0.350 | 0 | 44.1% | 26.3 / 30.4 | 0.9% |
| tick 165 Hz, 2 unshown | 73.3 | 41.3 | 0.577 | 1799 | 75.1% | 30.3 / 30.3 | 0.0% |
| ema | 89.9 | 84.1 | 0.024 | 0 | 0.0% | 24.8 / 33.3 | 0.0% |
| off | 89.9 | 44.7 | 0.583 | 1045 | 87.1% | 23.2 / 24.9 | 0.0% |

### steady 70 fps

| pacer | avg fps | 1% low | interval cv | runts | intervals off median >25% | latency p50 / p99 ms | dropped |
|---|---|---|---|---|---|---|---|
| tick 165 Hz | 69.9 | 41.3 | 0.371 | 0 | 62.0% | 32.6 / 36.9 | 0.0% |
| tick 82.5 Hz | 69.9 | 41.3 | 0.326 | 0 | 18.1% | 35.9 / 42.9 | 0.0% |
| tick 55 Hz | 55.0 | 55.0 | 0.000 | 0 | 0.0% | 54.5 / 54.5 | 0.0% |
| tick 165 Hz latest-ready | 69.4 | 40.7 | 0.371 | 0 | 61.7% | 32.6 / 36.8 | 0.8% |
| tick 165 Hz, 2 unshown | 58.3 | 33.0 | 0.657 | 1799 | 50.0% | 36.4 / 36.4 | 0.0% |
| ema | 69.9 | 65.4 | 0.024 | 0 | 0.0% | 31.3 / 42.8 | 0.0% |
| off | 69.9 | 34.7 | 0.590 | 1066 | 87.5% | 29.6 / 31.4 | 0.0% |

### steady 55 fps

| pacer | avg fps | 1% low | interval cv | runts | intervals off median >25% | latency p50 / p99 ms | dropped |
|---|---|---|---|---|---|---|---|
| tick 165 Hz | 55.0 | 31.6 | 0.426 | 529 | 73.8% | 40.5 / 44.9 | 0.0% |
| tick 82.5 Hz | 55.0 | 38.1 | 0.335 | 0 | 50.0% | 43.5 / 50.6 | 0.0% |
| tick 55 Hz | 54.9 | 48.3 | 0.037 | 0 | 0.1% | 49.0 / 54.5 | 0.0% |
| tick 165 Hz latest-ready | 54.6 | 27.9 | 0.425 | 503 | 73.6% | 40.4 / 44.8 | 0.7% |
| tick 165 Hz, 2 unshown | 47.1 | 27.5 | 0.714 | 1799 | 50.0% | 42.4 / 42.4 | 0.0% |
| ema | 55.0 | 51.4 | 0.024 | 0 | 0.0% | 39.4 / 54.4 | 0.0% |
| off | 55.0 | 27.3 | 0.595 | 1057 | 88.7% | 37.4 / 39.4 | 0.0% |

### variable 130 fps +-25% (2 s) +-10%

| pacer | avg fps | 1% low | interval cv | runts | intervals off median >25% | latency p50 / p99 ms | dropped |
|---|---|---|---|---|---|---|---|
| tick 165 Hz | 128.5 | 55.0 | 0.378 | 0 | 26.8% | 19.3 / 28.2 | 0.0% |
| tick 82.5 Hz | 82.5 | 82.5 | 0.000 | 0 | 0.0% | 36.4 / 36.4 | 0.0% |
| tick 55 Hz | 55.0 | 55.0 | 0.000 | 0 | 0.0% | 54.5 / 54.5 | 0.0% |
| tick 165 Hz latest-ready | 119.7 | 53.4 | 0.401 | 0 | 34.4% | 18.2 / 27.5 | 6.8% |
| tick 165 Hz, 2 unshown | 97.6 | 48.3 | 0.458 | 0 | 68.4% | 18.2 / 24.2 | 0.0% |
| ema | 127.8 | 77.9 | 0.202 | 0 | 20.2% | 19.9 / 29.2 | 0.0% |
| off | 129.3 | 49.7 | 0.616 | 862 | 74.2% | 15.8 / 23.7 | 0.0% |

### step 200 -> 120 fps at 5 s

| pacer | avg fps | 1% low | interval cv | runts | intervals off median >25% | latency p50 / p99 ms | dropped |
|---|---|---|---|---|---|---|---|
| tick 165 Hz | 123.8 | 82.5 | 0.354 | 0 | 33.3% | 20.4 / 24.7 | 0.0% |
| tick 82.5 Hz | 82.5 | 82.5 | 0.000 | 0 | 0.0% | 36.4 / 36.4 | 0.0% |
| tick 55 Hz | 55.0 | 55.0 | 0.000 | 0 | 0.0% | 54.5 / 54.5 | 0.0% |
| tick 165 Hz latest-ready | 122.2 | 78.0 | 0.355 | 0 | 34.9% | 20.2 / 24.6 | 4.2% |
| tick 165 Hz, 2 unshown | 86.0 | 55.0 | 0.515 | 0 | 46.8% | 24.2 / 24.2 | 0.0% |
| ema | 128.5 | 105.9 | 0.163 | 0 | 16.9% | 18.9 / 24.8 | 0.0% |
| off | 128.5 | 59.6 | 0.587 | 789 | 79.2% | 17.0 / 19.1 | 0.0% |

### unequal 120 fps, GPU0 30% slower

| pacer | avg fps | 1% low | interval cv | runts | intervals off median >25% | latency p50 / p99 ms | dropped |
|---|---|---|---|---|---|---|---|
| tick 165 Hz | 104.3 | 55.0 | 0.403 | 0 | 50.0% | 24.2 / 30.3 | 0.0% |
| tick 82.5 Hz | 82.5 | 82.5 | 0.000 | 0 | 0.0% | 36.4 / 36.4 | 0.0% |
| tick 55 Hz | 55.0 | 55.0 | 0.000 | 0 | 0.0% | 54.5 / 54.5 | 0.0% |
| tick 165 Hz latest-ready | 52.1 | 41.3 | 0.117 | 0 | 16.4% | 18.2 / 24.2 | 50.0% |
| tick 165 Hz, 2 unshown | 82.5 | 55.0 | 0.500 | 0 | 50.0% | 24.2 / 24.2 | 0.0% |
| ema | 104.3 | 71.6 | 0.265 | 0 | 54.9% | 22.8 / 27.1 | 0.0% |
| off | 104.3 | 49.7 | 1.001 | 0 | 50.0% | 19.2 / 20.1 | 0.0% |
