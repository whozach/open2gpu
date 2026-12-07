# GPU measurement plan: render core (pacing and split)

Runs the moment GPUs are cleared for testing again. Everything below has been
checked on the CPU only (stand-in bench runner and guard); nothing here has run
on a GPU yet. Commands are relative to the repository root.

## 0. Before the first run (all must hold)

- The team's after-reboot sequence is through its gate (the fan-control service
  no longer polls the second GPU), steps 0-3 (read-only look, 10 min idle,
  second-GPU light load without NVML, NVML sampling added at 5 s, then 2 s,
  then 1 s), and the start of step 4: its correctness runs and the AER
  start/stop test (queue item 6(c)) have passed. This plan is the timing part
  of step 4. Step 3's result sets `GPU_SAMPLING`: the fastest rate that
  passed (`5`, `2` or `1` s), or `none` if sampling has not passed yet.
  Nothing of ours queries the second GPU through NVML faster than that rate
  (see the guard row below).
- The test lead has started this slot; the GPU lock is held for the whole series;
  the idle-pair flag exists; the stop file does not exist.
- Build and CPU tests: `cmake --build build/afrtest`, then
  `ctest --test-dir build/afrtest` passes (20 tests; list in `docs/testing.md`).
  All CPU only; the command-line tests run with no Vulkan driver.
- Environment for every runner below:

| Variable | Value |
|---|---|
| `O2G_GUARD` | the team's guard script (pre/post around every run; post looks again 2 s and 10 s after the end) |
| `O2G_STOP_FILE` | the team's stop file (no run starts while it exists) |
| `O2G_BENCH` | a bench runner with `--no-nvml` / `--gpu1-interval-ms` |
| `GPU_SAMPLING` | from step 3 above (the runners' default is `none`). `2` and `1` run only when `GPU_SAMPLING_CLEARED` next to the stop file says step 3 cleared that rate (one word, `5`, `2` or `1`; missing = `5`); anything but `none` is refused while the stop file exists. Refusals exit 2 before any NVML call |
| `GUARD_NVML` | leave unset: the runners always set it to 0 with `GPU_SAMPLING=none` (the guard makes no NVML query; it still checks the bus, the journal and AER), else 1 by default. The guard spaces its own queries by `GUARD_NVML_GAP` (5 s; the runners raise it to `GPU_SAMPLING` if slower): pre 1 + post 2 queries per run (+0 and +10 s; the +2 s look is journal and sysfs). With `GUARD_NVML=1` the runners keep `GPU_SAMPLING` s between the guard's query and the bench's, both ways |
| `RAMP_S` | `1.5` (load ramps up and down over 1.5 s; no device creation or big allocation at the edges) |
| `IDLE_GAP` | `10` (s of idle between runs, at least) |

## 1. Stop rule (automatic, and by hand)

- A guard result of 3 or more (any Xid, a non-fatal or fatal AER, a GPU lost or
  `nvidia-smi` failing, more than 10 correctable AER in an hour) ends the series
  with exit code 3. The stop file appearing does the same before the next run.
- Then: no more GPU runs of any kind; tell the test lead and the system administrator.
  Nobody resets, reboots or uses root. Guard result 2 (correctable AER only) is
  logged and the series goes on.
- Every run folder keeps `guard.*` files; the reports print the guard results.
- VRAM: afrtest allocates at most `--vram-cap-mib` (1024 MiB by default) per
  GPU, well under the 4 GB rule; with `GPU_SAMPLING=none` VRAM is not measured
  by NVML, so that cap is the only VRAM check.

## 2. Pacer: tick (default) vs ema, two GPUs

`tools/afrtest/run_pacer_compare.sh OUT/pacer` — 22 runs, in this order:

1. **check**: 300 frames, 12 ms scene, every frame hashed: GPU1 alone, then
   AFR 2:3 with `tick`.
2. **repeat**: AFR 2:3, 2 frames in flight, 6 / 12 / 24 ms, `tick` (165 Hz,
   virtual display clock) and `ema`, 3 runs each, interleaved.
3. **burn**: 12 ms, a 4 s load on GPU0 (6 ms frames at 60 fps), `tick` and
   `ema`, one run each.

Pass/fail (`p1b_report.py pacer`, exit 0 pass / 1 fail / 2 incomplete):

| Rule | Pass when |
|---|---|
| C0 | Every counted frame of the AFR `tick` run hashes the same as GPU1 alone (at least 200 common frames). |
| T1 | At least 99% of `tick` intervals are within 0.5 ms of a whole number of ticks. |
| T2 | 0 runts in every `tick` run. The report also says how many came right after a late wake-up of the present thread (CPU side, `sleep_late_ns` > 1 ms on the frame before; docs/p1b-runt-and-stall.md); the rule itself is unchanged. |
| T3 | 6 ms scene (GPUs above 165 fps): `tick` average fps within 1.5% of 165. |
| T4 | 12 and 24 ms scenes: `tick` average fps at least 97% of `ema`'s. |

C0 failing stops all timing runs (a correctness bug). Any of T1-T4 failing stops
the pacer runs; report before going on. Reported without pass/fail: 1% low,
interval cv, latency p50/p99 for `tick` vs `ema`, the burn windows, and an
advisory "suggested tick rate" per cost: the highest refresh / N (N = 1..8)
at or below the stream's 1% low under `ema`. It is report text only; a person
may set `O2G_PACER_DIV` from it, no tool applies it. Expected
from the CPU study (docs/tick-pacing.md): at 12 ms (about 137 fps) `tick` shows
1- and 2-tick intervals, 1% low near 82.5 fps; `ema` near its average.

## 2b. Tick options (after section 2 passes; for the record, no verdict)

Same 12 ms and 6 ms AFR 2:3 scenes, 1 run each, guarded like the rest
(`PARTS=options tools/afrtest/run_pacer_compare.sh OUT/pacer`, 6 runs):
`--tick-div 2`, `--unshown 2`, `--latest-ready`. Compared with section 2's
`tick` runs: average fps, 1% low, cv, latency p50/p99, dropped frames
(`dropped_frames_counted` in `app/summary.json`). Expected from the CPU study
(docs/tick-pacing.md): at 6 ms, `--unshown 2` and `--latest-ready` cut latency
by about one tick at 165 fps; at 12 ms, `--tick-div 2` is even at 82.5 fps and
`--unshown 2` loses fps.

## 3. Automatic split acceptance (snapped auto vs fixed 2:3)

`PACER=ema tools/afrtest/run_p1b_snap_accept.sh OUT/accept-ema` — 29 runs:
3x each split at 6 / 12 / 24 ms, 3x each with the GPU0 load, low-cost 3 / 4.5 ms,
and the memory check (about 30,000 frames).

Pass/fail (`p1b_report.py accept`, exit 0 / 1 / 2): C1 1% low of auto >= 2:3 at
each cost; C2 under the GPU0 load, auto's 1% low >= 1.10x 2:3's and every auto
run above the best 2:3 run; C3 average fps of auto >= 2:3; C4 0 runts in every
auto run. A failure keeps fixed 2:3 as the default. `ema` is used here so the
numbers compare with the earlier P1b results; the split decision does not
depend on the pacer.

Then for the record (no verdict used):
`PACER=tick PARTS="repeat burn" tools/afrtest/run_p1b_snap_accept.sh OUT/accept-tick`
— 24 runs. With `tick`, results at 6 ms are capped at 165 fps and below that
intervals are whole ticks, so the split criteria mostly measure the grid.

## 4. What is compared, in one list

- Pacer: `tick` vs `ema` average fps, 1% low, interval cv, runts, latency
  p50/p99, at 6 / 12 / 24 ms and under a GPU0 load; whether real GPUs follow
  the CPU study.
- Split: snapped auto vs 2:3 under `ema` (verdict) and under `tick` (record).
- Memory: resident memory over about 30,000 frames (flat after warm-up).
- Every run: guard result, GPU0 desktop load before the run, pacer name and
  tick rate (in `app/summary.json`).
- New column, first time on GPUs: `copy_ns` in `app/frames.csv` (docs/frame-feed.md).
  Its median over the second GPU's frames should match `transport_ms_p50` in
  `app/summary.json` of the same run; empty on display-GPU frames.

## 5. Proposed, not scheduled: which call holds the submit stall

Only a plan; the test lead decides whether and when it runs. Background:
docs/p1b-runt-and-stall.md (from the P1b logs, no new runs): a submit takes
about 2 ms longer at roughly every 1,020th queue submission on a GPU, on both
GPUs, independent of time, cost and split. What is unknown is which call holds
the time.

The afrtest side is built and CPU-tested, not yet run on a GPU: `--trace-submit`
times each call of the submit path (render command buffer reset and record,
`vkQueueSubmit2` of the render, the display GPU's queue lock, the link's slot
wait, copy-out record and submit, sync-fd export and import, copy-in record and
submit, the readback's submit) and writes one line per call to
`<out>/submit-trace.csv` with its frame, GPU, thread, device, queue and the
running queue-submission count on that device and queue (counted from the start
of the trace; frames-detail.csv is unchanged). Read it with
`tools/afrtest/frame_log_analysis.py trace <out>/submit-trace.csv`: the slow
calls, which call they were, and the gaps in submissions between them.
Checked on the CPU: `--print-config` and the argument fuzz; a fake queue that
stalls at every 1,021st submission per device and at every 700th sync-fd export,
where the trace and the analysis name exactly those calls and the 1,021 gap
(`o2g_submit_trace_tests`, `afrtest_submit_trace`); the analysis on broken
files (`afrtest_reader_fuzz`); the pacer firewall (no pacing code reads the
trace). Cost when on: two clock reads and a short lock per call (about 11 calls
per AFR frame); off: one atomic load per call. `--transport cpu` copies are not
traced (runs A-C use the link).

| Run | Command (plus the usual guard, idle gap and ramp) | Frames | Expect |
|---|---|---|---|
| A | `--gpu gpu1 --steps <1.5 ms> --frames 5200 --warmup 30 --trace-submit` | 5,230 | stalls near submissions 1,018 / 2,039 / 3,060 / 4,081, and the call that holds them |
| B | `--gpus gpu0,gpu1 --split 2:3 --steps 584 --frames 2070 --warmup 30 --trace-submit` | 2,100 | stalls at frames ~850 and ~1,700; same call as in A, or the copy-out path |
| C | as B plus `--submit-thread` | 2,100 | the stall moves to the submit thread; shown intervals unchanged |

Pass/fail: none; for the record. About 40 s of GPU time in total, no NVML
beyond what step 3 allows (`GPU_SAMPLING`).

