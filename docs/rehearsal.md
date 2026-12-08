# Rehearsal on simulated GPU timings

The whole chain from a GPU run to its verdict can be run on the CPU: the
runner scripts, the bench runner, the run folders, the frame ring, the app's
Runs, Live and report pages, `p1b_report.py`, `frame_log_analysis.py` and the
project's analysis tools. Only the GPUs are replaced, by a model. This finds
broken paths, wrong file names and bad rules before a GPU slot is spent on
them. It never produces a measurement, and every tool that judges runs
refuses its output unless asked.

## o2g_simrun

`build/afrtest/o2g_simrun` is built next to afrtest
(`cmake --build build/afrtest`). It takes afrtest's command line (the same
parser, `tools/afrtest/src/args.cpp`) and writes what afrtest writes into
`--out`: `frames.csv`, `frames-detail.csv`, `summary.json`,
`submit-trace.csv` with `--trace-submit`, and the live frame ring with
`--feed`. It opens no Vulkan instance and loads no driver.

The frame path is the real core code: the frame router or the automatic
split, the pacer (tick, ema, off), the unshown-frame limit, the fixed start,
the frame log and the submit trace. The GPUs are a model:

- frame cost = steps x ms per step x pixels / (2560 x 1440), plus a desktop
  share on GPU0, seeded jitter, optional spikes on GPU0 and submit stalls on
  GPU1;
- a frame from GPU1 is copied to GPU0 over one serial link
  (frame size / 6 GB/s, about 2.5 ms at 2560x1440);
- the present thread wakes up late after each sleep (exponential, mean
  60 us);
- per-frame hashes depend only on the frame number, so AFR and a single GPU
  hash the same.

Options only o2g_simrun has (also in `o2g_simrun --help`):

| option | default | meaning |
|---|---|---|
| `--sim-ms-per-step A[,B]` | 0.0205 | ms per raymarch step at 2560x1440, GPU0[,GPU1] |
| `--sim-desktop-pct P` | 5 | extra cost on GPU0 for the desktop it drives |
| `--sim-jitter X` | 0.03 | uniform cost jitter, +-X |
| `--sim-copy-ms X` | size / 6 GB/s | copy of a frame to the display GPU |
| `--sim-late-us X` | 60 | mean late wake-up of the present thread |
| `--sim-spike-every N`, `--sim-spike-ms X` | 0, 8 | every Nth GPU0 frame costs X ms more |
| `--sim-stall-every N`, `--sim-stall-ms X` | 0, 2 | every Nth GPU1 submission blocks X ms |
| `--sim-seed S` | 1 | random seed |
| `--sim-realtime` | off | show each frame at its simulated time on the real clock (a live stream for the frame ring and the app's Live page) |

`O2G_SIM_ARGS` holds simulation options read before the command line (the
runner scripts pass afrtest options only, so the rehearsal sets the model
there). `O2G_SIM_BURN=DELAY_S:DUR_S:PCT` makes GPU0 cost PCT % more from
DELAY_S for DUR_S seconds, which is what the runners' burn parts do with a
real second process; it is not applied to a `--max-fps` run (the burner
itself). `--list`, `--dump-frame` and `--latest-ready` are not simulated and
exit 2.

```sh
build/afrtest/o2g_simrun --gpus gpu0,gpu1 --split 2:3 --steps 584 --frames 600 --out /tmp/sim-run
```

## The markers

| where | marker |
|---|---|
| each o2g_simrun `--out` | a file `SIMULATED`; `"simulated": true` at the top of `summary.json` and in its `config`; driver and GPU names start with `SIMULATED` |
| each bench run folder | `"simulated": true` and driver `SIMULATED (no GPU)` in its `summary.json`, `"simulated": true` in `run-meta.json`, a first note saying so; `o2g-bench table` labels the run `(SIMULATED)` |
| each rehearsal series folder | a file `SIMULATED` |
| an app run folder | `"simulated": true` in `run.json` and a file `SIMULATED`; the app's report (and its export) starts with a "SIMULATED run" line and has a Simulated row |

## What refuses it

| tool | without `--allow-simulated` | with it |
|---|---|---|
| `tools/afrtest/p1b_report.py` (every mode) | exit 7, "Verdict: REFUSED", no numbers | exit 8, the rules are computed and printed as "Rules on SIMULATED input (not a verdict)", the only verdict line is "Verdict: SIMULATED ... NOT an acceptance" |
| `tools/afrtest/frame_log_analysis.py` | exit 7 | reads the files, first line "SIMULATED INPUT" |
| the project's analysis tools (outside this repository) | exit 7 | exit 8, verdict "SIMULATED" |
| `o2g_profile build` / `check --runs-root` (docs/title-profiles.md) | exit 7, no profile entry written | (no flag: a rehearsal is never evidence) |

One simulated run anywhere in a folder makes the whole folder simulated: a
file named `SIMULATED` in the folder, below it or in a folder above it (up to
the folder given), or `"simulated"` set to true, 1, "true" or "yes" in a
`summary.json`, `run.json` or `run-meta.json`. Exit 7 and 8 are never 0, so a
script that checks for 0 never takes a simulated folder for a pass.

## rehearse.py

`tools/afrtest/rehearse.py` runs the real runner scripts with o2g_simrun in
place of afrtest:

```sh
tools/afrtest/rehearse.py series pacer /tmp/reh/pacer          # run_pacer_compare.sh
tools/afrtest/rehearse.py series accept /tmp/reh/accept        # run_p1b_snap_accept.sh
tools/afrtest/rehearse.py series split-claim /tmp/reh/split    # run_split_claim.sh
tools/afrtest/rehearse.py series f5 /tmp/reh/f5                # run_f5.sh
tools/afrtest/rehearse.py series afr-compare /tmp/reh/cmp      # tools/bench/run-afr-compare.sh
tools/afrtest/rehearse.py series submit-trace /tmp/reh/trace  # run_submit_trace.sh (a stall at every 1,021st GPU1 submission)
tools/afrtest/rehearse.py app "${XDG_STATE_HOME:-$HOME/.local/state}/open2gpu/runs"   # one app run folder
```

`--parts "..."` and `--repeats N` pass `PARTS` and `REPEATS` to the runner;
`--simrun PATH` picks the binary; `app --realtime` writes the frames at their
simulated times so the Live page shows them arriving.

What stands in for the GPU side: o2g_simrun; a fake sysfs tree with two
made-up GPUs (`O2G_SYS_PCI`), so nothing under the real `/sys` is read for
GPU data; the bench with no NVML (`GPU_SAMPLING=none`); a guard that checks
nothing and says so in each run folder; a stop file path in a temporary
folder that is never created; stand-ins for the runners' two-GPU gate in that
folder (a pair idle flag, `idle-flag.sh` and `pair-refuse.sh` that allow and say
SIMULATED: `tools/afrtest/pair_gate_fakes.py`); an `nvidia-smi` on `PATH` that only counts
calls (any call fails the rehearsal); the Vulkan loader pointed at no driver.
The gaps between runs are cut short (`IDLE_GAP=0`, `BENCH_IDLE_S=0.1`,
`PAUSE=0`); the load ramp stays at the runners' 1.5 s (simulated time, no
wall-clock cost), because PREREG-1 amendment 2 pins it in the claim series.
With `--allow-simulated`, `p1b_report.py` accepts o2g_simrun's transport
`simulated` in place of the pinned link transport (only in a run marked
simulated), so the claim series' pairs are valid and the claim rows are
computed; the test checks that no pair is dropped. Without the flag such a
run is refused, and a run not marked simulated that names that transport is
invalid. The real stop file is never read or written; no GPU is used, so
none is needed.

Each series writes the runner's own tree, `rehearsal-runner.log` and
`rehearsal-report.txt` (the reports with `--allow-simulated`). A runner's own
report refuses the simulated tree, so the runner itself exits 7; the
rehearsal accepts that and fails on anything else.

## Tests

`ctest` runs `afrtest_rehearsal` (`tools/afrtest/test_rehearsal.py`): every
series above plus one app run, then every reader: the bench table, every
`p1b_report.py` mode (7 without the flag, 8 with it, never a PASS verdict),
`frame_log_analysis.py`, the frame ring reader (the same frames and times as
`frames-detail.csv`, and a ring that grows while `--sim-realtime` runs), the
app's Runs list, frame summary, Live reader and report export; one simulated
run among unmarked ones refuses the whole tree; no `nvidia-smi` call; every
run's log comes from o2g_simrun; the idle-flag check of `tools/afrtest/GPU-PLAN.md` stops every runner before its first run. About 30 s.

## What a rehearsal says and does not say

It says the chain works: the files are where the readers look, the rules
compute, the verdict logic and the exit codes are right. Its numbers say
nothing about the GPUs. In the model the two GPUs are nearly equal, so 1:1
beats 2:3, and tick and ema differ in ways a real display may not show.
These are properties of the model only. The pre-registered criteria
([acceptance-criteria.md](acceptance-criteria.md)) were not tuned to any
rehearsal result; the one rule the rehearsal changed (what a tick runt is)
was a definition error, changed before any GPU data.
