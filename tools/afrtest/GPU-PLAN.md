# GPU measurement plan: render core (pacing and split), first-run sequence

The ordered list of render-core runs for the day the GPU stop file is lifted.
It is the timing part of a longer after-reboot check sequence (its step 4,
"timing runs"), and starts only after that sequence's earlier steps are done.
Nothing here has run on a GPU. Every step has been rehearsed on the CPU with
simulated timings ([docs/rehearsal.md](../../docs/rehearsal.md)): the same
runner scripts, bench runner, folders and reports. Commands are relative to the
repository root.

Roles (one person can hold several): the **operator** runs the steps and holds
the GPU lock; the **test lead** reads every finished step's folder against its
raw files and says "next step ok" or "hold"; the **system administrator** (the
person with root on the machine) alone removes the stop file and decides after
any stop; the **analyst** reads finished folders with the analysis scripts in
this folder (read only). `$T` below is your own testing folder: it holds the
stop file `GPU_STOP`, the idle flag `IDLE_PAIR_READY`, `GPU_SAMPLING_CLEARED`
and your own scripts in `$T/tools` (a GPU guard, a GPU lock; none ship with
Open2GPU).

The claims the series may support are fixed in advance in
[docs/acceptance-criteria.md](../../docs/acceptance-criteria.md) (PREREG-1).

## Stop rule (every step)

- Automatic: the guard runs before and after every run. A guard result of 3 or
  more (any Xid, a non-fatal or fatal AER, a GPU lost, `nvidia-smi` failing,
  more than 10 correctable AER in an hour) ends the runner with exit 3. The stop
  file appearing does the same before the next run. Guard result 2 (correctable
  AER only) is logged in the run folder and the series goes on, but the next
  step waits for the test lead's read.
- By hand: anyone who sees a stop condition (the list above; any GPU hang line
  in the kernel log; a GPU missing or "requires reset"; a process stuck past its
  expected end) says STOP.
- After a stop: nothing new starts; the operator writes `STOP` and the guard
  output into the run folder, saves the evidence, then releases the lock; tell
  the test lead and the system administrator with the exact lines and the
  time. Nobody kills a stuck process (no signal beyond TERM), resets, reboots
  or uses root. No retry before the system administrator decides; the sequence
  then restarts from the after-reboot sequence's step 0.

## Environment (every runner below)

| Variable | Value |
|---|---|
| `O2G_GUARD` | `$T/tools/gpu-guard.sh` (pre and post around every run; post looks again 2 s and 10 s after the end) |
| `O2G_STOP_FILE` | `$T/GPU_STOP` (no run starts while it exists; nor while `$T/GPU1_IN_VM` or `$T/GPU1_VM_ONLY` exists: the runner refuses with exit 2 before anything starts, or stops the series with exit 3 if one appears mid-series) |
| `O2G_PRERUN` | `'[ -e "$T/IDLE_PAIR_READY" ] \|\| { echo "STOP: GPU pair not idle"; exit 3; }'` (checked before every run; a busy pair ends the series, never a headline number) |
| `GPU_SAMPLING` | `none` (the default: no NVML call at all; utilisation, VRAM and power are not measured, the bus, journal and AER still are). `5`, `2` or `1` only if the test lead asks for second-GPU sampling and `$T/GPU_SAMPLING_CLEARED` holds that rate or a faster one (one word; missing = `5`). The runner refuses an uncleared rate, and any rate while the stop file exists, with exit 2 before any NVML call |
| `GUARD_NVML` | unset (the runners set 0 under `none`: the guard makes no NVML query; else 1, spaced by `GUARD_NVML_GAP`, at least the sampling interval, and kept `GPU_SAMPLING` s from the sampler) |
| `RAMP_S` | `1.5` (load ramps up and down; no device creation or big allocation at the run edges) |
| `IDLE_GAP` | `10` (s of idle between runs, at least; the guard's post returns before the next run starts) |
| `BENCH_IDLE_S` | `3` (the bench samples the idle desktop before each run) |
| `O2G_AFRTEST` | unset (= `build/afrtest/afrtest`). Never `o2g_simrun`: its output is marked simulated and every report refuses it |
| `O2G_BENCH` | unset (= `tools/bench/o2g-bench`) |
| `TICK_HZ` | `165`: the display's refresh rate as the user sets it, never a number measured on a GPU |

VRAM: afrtest allocates at most `--vram-cap-mib` (1024 MiB by default) per
GPU, well under the 4 GB rule; with `GPU_SAMPLING=none` that cap is the only
VRAM check.

## The sequence

`OUT` is a new folder for the day's series (one per commit; numbers from a
different commit are a separate series).

### Step 0: CPU checks (any time before the slot; no GPU)

```sh
cmake --build build/afrtest && ctest --test-dir build/afrtest
```

Pass: every test passes (list in [docs/testing.md](../../docs/testing.md)),
among them `afrtest_rehearsal`, which runs every runner of this plan end to
end on simulated timings and checks every report refuses the result. Then the
real binary's settings, with the Vulkan loader pointed at no driver:

```sh
VK_DRIVER_FILES=/nonexistent/none.json build/afrtest/afrtest --gpus gpu0,gpu1 --print-config
```

Pass: `pacer tick tick_hz 165.000 tick_phase clock gpus 2 ...`, exit 0, and no
`simulated` in the line. Note the commit (`git rev-parse HEAD`); it goes into
every report of the day. Fail: fix on the CPU; no slot is asked for.

### Step 1: gate and slot (no GPU load)

All must hold, else stop here:

- the system administrator has removed `$T/GPU_STOP` and written why;
- the after-reboot sequence's steps 0 to 3 and its step 4 correctness and
  start/stop parts passed, each with the test lead's "read: ok";
- the test lead has opened this slot.

```sh
$T/tools/gpu-slot.sh take <operator>             # 0 taken; 1 held by someone else; 3 the stop file exists
GUARD_NVML=0 $T/tools/gpu-guard.sh check           # 0 healthy
cat $T/IDLE_PAIR_READY                             # the idle flag exists
cat $T/GPU_SAMPLING_CLEARED                        # the rate step 3 cleared (absent = 5 s)
```

Pass: all four as noted. The lock stays with the operator until the last step
of the day; if a read between steps takes long the operator may release it and
must take it again (same command) before the next step.

### Step 2: correctness first (2 runs)

```sh
PARTS=check tools/afrtest/run_pacer_compare.sh "$OUT/pacer"
```

GPU1 alone, then AFR 2:3 with tick, 12 ms scene, 300 frames, every frame
hashed. Files: `$OUT/pacer/check/check-gpu1/` and `check-afr-2-3-tick/` (each
run folder: `summary.json`, `summary.txt`, `run-meta.json`, `stdout.log`,
`gpu.csv`, `guard.pre.txt`, `guard.post.txt`, `guard.rc`, the guard's own
files, `app/frames.csv`, `app/frames-detail.csv`, `app/summary.json`), the
run logs `$OUT/pacer/check/*.log`, and `$OUT/pacer/pacer-report.txt`.

Pass: in `pacer-report.txt` the row `C0 | AFR tick hashes = GPU1 alone |
PASS` (at least 200 common frames, none differ); both `guard.rc` say 0 (2 is
allowed, read first). The report's verdict is INCOMPLETE (exit 2) here because
the repeat runs come in step 4; that is expected. Fail (C0): a correctness bug;
no timing runs at all, report. **Test lead reads before step 3.**

### Step 3: which call holds the submit stall (3 runs, for the record)

```sh
tools/afrtest/run_submit_trace.sh "$OUT/trace"
```

Background: [docs/p1b-runt-and-stall.md](../../docs/p1b-runt-and-stall.md).
`--trace-submit` times each call of the submit path and writes
`app/submit-trace.csv`; the runner then writes
`frame_log_analysis.py trace` for each run into `$OUT/trace/<run>.trace.txt`.

| Run | afrtest arguments | Expect |
|---|---|---|
| `trace-a-gpu1-1.5ms` | `--gpu gpu1 --steps 73 --frames 5200 --warmup 30 --trace-submit` | slow calls near queue submissions 1,018 / 2,039 / 3,060 / 4,081, and which call holds them |
| `trace-b-afr-2-3-12ms` | `--gpus gpu0,gpu1 --split 2:3 --steps 584 --frames 2070 --warmup 30 --trace-submit` | slow calls near frames 850 and 1,700; the same call as in A, or the copy-out path |
| `trace-c-afr-2-3-12ms-st` | as B plus `--submit-thread` | the stall moves to the submit thread; shown intervals unchanged |

Pass/fail: none (the stop rule only). Cost when on: two clock reads and a
short lock per call. **Test lead reads before step 4.**

### Step 4: pacer, tick vs ema (32 runs)

```sh
PARTS="repeat burn" tools/afrtest/run_pacer_compare.sh "$OUT/pacer"
```

- **repeat**: AFR 2:3, 2 frames in flight, 6 / 12 / 24 ms, tick (165 Hz) and
  ema, 5 repeats; within a repeat the arm that runs first alternates (odd:
  tick first, even: ema first). Folders `$OUT/pacer/repeat/<cost>-afr-2-3-<tick|ema>-r<N>`.
- **burn**: 12 ms with a 4 s load on GPU0 (6 ms frames at 60 fps, a second
  guarded process), tick and ema, 1 run each. Folders `$OUT/pacer/burn/`.

Files: `$OUT/pacer/pacer-report.txt` (rules, written by the runner over the
whole `pacer` folder, step 2 included) and `$OUT/pacer/claims.txt` (the
pre-registered claims).

Rules (`p1b_report.py pacer`, exit 0 pass / 1 fail / 2 incomplete):

| Rule | Pass when |
|---|---|
| C0 | Every counted frame of the AFR tick run hashes the same as GPU1 alone (step 2). |
| T1 | At least 99% of tick intervals are within 0.5 ms of a whole number of ticks. |
| T2 | No tick runt in any tick run: no frame shown for less than one tick period minus 0.5 ms. The report also says how many came right after a late wake-up of the present thread, and prints the bench's generic runt count for the record. |
| T3 | 6 ms (GPUs above 165 fps): tick average fps within 1.5% of the tick rate. |
| T4 | 12 and 24 ms: tick average fps at least 97% of ema's. |

Claims (`p1b_report.py claim-pacer`, exit 0 complete / 2 incomplete): P1 tick
is smoother and P2 tick has better 1% lows, on what a display at the tick rate
shows, with guard rails, by the method in
[docs/acceptance-criteria.md](../../docs/acceptance-criteria.md). Only the
lines of `claims.txt` may be stated. The one verdict line is in `verdict.txt`
(`p1b_report.py --verdict "$OUT/pacer"`: exit 0 claims supported, 1 not all
supported, 2 no verdict; only 0 or 1 is a result).

Pass: verdict PASS. A failed rule stops the pacer runs; report before going
on. Invalid pairs (listed in `claims.txt`) may be replaced once, by repeats 6
and 7 only, after the test lead's read:
`PARTS=repeat FIRST=6 REPEATS=7 tools/afrtest/run_pacer_compare.sh "$OUT/pacer"`.
**Test lead reads before step 5; the analyst analyses the folder.**

### Step 5: split, 2:3 vs 1:1 (30 runs)

```sh
tools/afrtest/run_split_claim.sh "$OUT/split-claim"
```

AFR at 6 / 12 / 24 ms, 2 frames in flight, the same pacer in both arms (tick,
the default; `PACER` unset), 5 repeats, alternating which arm runs first (odd:
1:1 first). Folders `$OUT/split-claim/split/<cost>-afr-<1-1|2-3>-r<N>`; claims
in `$OUT/split-claim/claims.txt` (`p1b_report.py claim-split`, exit 0 complete
/ 2 incomplete): S1 2:3 is faster, S2 2:3 has better 1% lows, with guard rails
([docs/acceptance-criteria.md](../../docs/acceptance-criteria.md)); the
verdict in `$OUT/split-claim/verdict.txt` (`p1b_report.py --verdict`, same exits).
Replacements: `FIRST=6 REPEATS=7 tools/afrtest/run_split_claim.sh "$OUT/split-claim"`.
**Test lead reads before step 6.**

### Step 6: automatic split acceptance, snapped auto vs fixed 2:3 (29 runs)

```sh
PACER=ema tools/afrtest/run_p1b_snap_accept.sh "$OUT/accept-ema"
```

Parts: repeat (3 runs each of 2:3 and auto at 6 / 12 / 24 ms), burn (3 each
with the GPU0 load), lowcost (3 / 4.5 ms, for the record) and the memory check
(about 30,000 frames). Files: `$OUT/accept-ema/accept.txt` and one `<part>.out`
per part.

Rules (`p1b_report.py accept`, exit 0 / 1 / 2): C1 1% low of auto >= 2:3 at
each cost; C2 under the GPU0 load, auto's 1% low >= 1.10x 2:3's and every auto
run above the best 2:3 run; C3 average fps of auto >= 2:3; C4 0 runts in every
auto run. A failure keeps fixed 2:3 as the default. ema is used so the numbers
compare with the earlier P1b results; the split decision does not depend on
the pacer. **Test lead reads before step 7.**

### Step 7: for the record (no verdict)

```sh
PARTS=options tools/afrtest/run_pacer_compare.sh "$OUT/pacer"             # 6 runs
PACER=tick PARTS="repeat burn" tools/afrtest/run_p1b_snap_accept.sh "$OUT/accept-tick"   # 24 runs
```

Tick options at 6 and 12 ms (`--tick-div 2`, `--unshown 2`, `--latest-ready`),
compared with step 4's tick runs: average fps, 1% low, cv, latency p50/p99,
dropped frames (`dropped_frames_counted` in `app/summary.json`). The split
acceptance again under tick, where results at 6 ms are capped at 165 fps and
the split criteria mostly measure the grid. Expected from the CPU study
([docs/tick-pacing.md](../../docs/tick-pacing.md)): at 6 ms `--unshown 2` and
`--latest-ready` cut latency by about one tick; at 12 ms `--tick-div 2` is even
at 82.5 fps and `--unshown 2` loses fps. Then release the lock:
`$T/tools/gpu-slot.sh release <operator>`.

## What each run records

- Guard result, GPU0 desktop load before the run, pacer name and tick rate
  (`app/summary.json` `config`), the commit.
- `copy_ns` in `app/frames.csv` ([docs/frame-feed.md](../../docs/frame-feed.md)):
  its median over the second GPU's frames should match `transport_ms_p50` in
  `app/summary.json` of the same run; empty on display-GPU frames. First time
  on GPUs.
- The advisory "suggested tick rate" in `pacer-report.txt` (the highest
  refresh / N at or below the stream's 1% low under ema) is report text only;
  a person may set `O2G_PACER_DIV` from it, no tool applies it.
