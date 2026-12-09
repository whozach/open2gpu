# Pre-registered acceptance criteria (PREREG-1)

This page fixes, before any GPU data for these series exists, what counts as
"tick is better than ema" and "split 2:3 is better than 1:1", how many runs are
needed, which runs may be left out, and how the numbers are compared. It was
written while GPU runs were stopped, so no result could shape it. The series'
reports quote the version (`PREREG-1`) and the commit that holds this page.

Rules for the rules:

- The numbers and definitions below are the constants in
  `tools/afrtest/p1b_report.py` (`PAIRS`, `MAX_REPLACE`, `MIN_FRAMES`, `COSTS`,
  `PREREG_NUMBERS`, `PREREG_RULES`). The docs test
  (`tools/afrtest/test_docs.py`) fails when this page and the code differ.
- A change to any number or rule after the first GPU run of a series is a new
  version (`PREREG-2`), committed before the first run of the series it
  applies to. A series is judged only by the version committed before its
  first run. Before any GPU run of either series, PREREG-1 was amended three
  times (see "Amendments"); the criteria fingerprint every verdict prints tells the
  states apart.
- Only the claims below can be made from these series. A finding outside
  them (another metric, a subset of runs, another cost) is reported as an
  observation, never as a result.
- A loss counts as much as a win: the opposite of every claim is tested by
  the same rules and reported.
- Simulated runs (`o2g_simrun`, [rehearsal.md](rehearsal.md)) never count:
  the report refuses them (exit 7), and `--allow-simulated` gives exit 8 and
  no verdict.

## The two series

| | tick vs ema | split 2:3 vs 1:1 |
|---|---|---|
| runner | `tools/afrtest/run_pacer_compare.sh` (part `repeat`) | `tools/afrtest/run_split_claim.sh` |
| report | `p1b_report.py claim-pacer OUTDIR` | `p1b_report.py claim-split OUTDIR` |
| verdict | `p1b_report.py --verdict OUTDIR` (`verdict.txt`) | the same command |
| arm A (reference) | ema | 1:1 |
| arm B (claimed better) | tick at the tick rate (`--tick-hz 165`) | 2:3 |
| fixed | AFR on both GPUs, split 2:3, 2 frames in flight | AFR on both GPUs, 2 frames in flight, the same pacer in both arms |
| costs (scene steps, frames) | 6 ms (291, 900), 12 ms (584, 600), 24 ms (1169, 300) | the same |
| run folders | `OUTDIR/repeat/<cost>-afr-2-3-<tick\|ema>-r<N>` | `OUTDIR/split/<cost>-afr-<1-1\|2-3>-r<N>` |

## Method (both series)

1. **Pairs.** A pair is the A run and the B run of one cost and one repeat
   number. Within a repeat the arm that runs first alternates (odd repeats:
   B first for tick vs ema, A first for the split; even repeats: the other
   way), so drift over the session falls on both arms evenly.
2. **Number of pairs.** Exactly the first **5** valid pairs per cost, in
   repeat order, are used. Pairs after them are never read, even if they
   exist.
3. **Validity, decided before any metric is read.** A run is invalid if:
   - its exit code is not 0, or is not recorded (neither the bench's nor the
     app's `summary.json` has `run.exit_code`); both are read, and either one
     not 0 makes the run invalid (a bench exit 0 with an app exit 137 is
     invalid);
   - the GPU guard after it returned 2 or more (`guard.rc`), or `guard.rc` is
     missing or unreadable;
   - its folder holds a `guard.noise` file (INVALID-noise, amendment 3): the
     guard found NVIDIA display-engine flip-timeout lines in the run's kernel
     log (`Flip event timeout`, `Pageflip timed out`, `nv_flip`, `Idling
     display engine`). Not a GPU fault (the guard's rc is unchanged and the
     runner does not stop the series), not a clean run either. The file
     counts whatever it holds, even empty. The report prints how many run
     folders of the series hold one, used or not;
   - its folder is marked `DISTURBED` (someone used the desktop, a note in
     the session log);
   - its folder holds a `GPU1_IN_VM` file, or its `run-meta.json` has
     `gpu1_in_vm` set to anything but false: GPU1 was handed to a virtual
     machine while it ran;
   - its `run-meta.json` (the bench's record) is missing or unreadable, or
     does not record `gpu1_interval_ms` as the number 0: GPU1 was polled
     through NVML during the run, or nobody recorded that it was not (the
     runners' default `GPU_SAMPLING=none` records 0);
   - its configuration differs from the arm's (pacer, split) or from the
     series' fixed settings (strict check): AFR (`mode` afr) on `gpu0,gpu1`,
     2 frames in flight, the cost's scene steps and frames, no hashing
     (`hash_every` 0), a warmup of 30 frames, a load ramp of 1.5 s, the
     pinned host ring as transport (`link-syncfd` or `link-cpuwait`, never
     `cpu-memcpy`), a tick rate of 165 Hz (refresh / divisor) in a tick run;
     the split series runs tick in both arms;
   - a pair whose A and B runs differ in any configuration key other than the
     arm's own (pacer series: the pacer and its tick settings; split series:
     the split) is dropped;
   - it has fewer than **95%** of its configured frames counted;
   - it is an AFR run with frames from one GPU only;
   - it is simulated.
   A pair with an invalid run is dropped and listed in the report with its
   reason. A dropped pair may be replaced by repeats 6 and 7 only: at most
   **2** replacement pairs per cost. Fewer than 5 valid pairs: that cost is
   INCOMPLETE and no claim is made at it.
4. **No outlier removal by value.** A run with a low or high number stays in.
   Spikes, stalls and slow frames are part of what is measured.
5. **Paired ratios.** For each pair the ratio B / A of the metric (or the
   difference B - A for latency). The result is the median over the 5 pairs.
6. **Primary claim test.** A claim holds at one cost when all three are true:
   - the median ratio reaches the effect size in the table below;
   - a one-sided exact sign test over the 5 pairs gives p <= **0.05**: with
     5 pairs only 5 of 5 pairs favouring B passes (p = 1/32 = 0.031); 4 of 5
     gives p = 0.188;
   - every guard rail of that cost holds.
7. **General claim.** A claim may be stated in general only when it holds at
   every cost (6, 12 and 24 ms). Otherwise it is stated with the costs where
   it holds, or not at all.
8. **The opposite claim.** The same test with A and B swapped. When it holds
   it is reported as a result ("OPPOSITE of ...") next to the claim.

## Display-equivalent metrics (tick vs ema)

tick shows frames only on its tick grid; ema shows them when they are ready.
A raw interval CV would compare the pacer's grid with free-running
timestamps, which the display then rounds anyway. Both arms are therefore
compared on what a FIFO display at the pre-registered tick rate (165 Hz,
`fixed_tick_hz`; never read from a run) would show: each frame
appears on the first refresh at or after its present time, and at least one
refresh after the previous frame. For a tick run this changes nothing. From
those shown times, over the counted frames: the interval CV (`dcv`) and the
1% low fps (`dlow1`, 1000 / the mean of the slowest ceil(1%) of the
intervals, at least one: the bench's definition; 899 intervals give 9).

**Latency p99** is recomputed for every run from `app/frames-detail.csv`:
`present_ns - submit_ns` of each counted frame (the frames of
`app/frames.csv`), linear-interpolated 99th percentile. It is never read from
a `summary.json`; a counted frame without both times, a counted frame shown
at or before its submit (`present_ns <= submit_ns`, a clock error), or a frame
number that appears twice in `frames.csv` or `frames-detail.csv` makes the
series give no verdict. The latency rail's tick period is 1000 / 165 ms.

A **tick runt** is a frame shown for less than one tick period minus **0.5**
ms. The bench's generic runt (an interval under half the median) is not used
for tick runs: between half the refresh rate and the refresh rate tick shows
frames for 1 or 2 ticks, and where 2 is the median every 1-tick frame would
count (found on simulated runs, [rehearsal.md](rehearsal.md)). The bench's
count is still printed for the record.

## Claims and guard rails

| claim or rail | metric | rule (B / A unless noted) | name in the code |
|---|---|---|---|
| P1 tick is smoother | display interval CV | median ratio <= **0.80** | `P1_dcv_ratio` |
| P2 tick has better 1% lows | display 1% low fps | median ratio >= **1.05** | `P2_dlow1_ratio` |
| rail, 12 and 24 ms | avg fps | median ratio >= **0.97** | `T_fps_ratio` |
| rail, 6 ms | tick avg fps | median >= **0.985** x the tick rate | `T_cap_ratio` |
| rail | latency p99 | median B - A <= **1** tick period | `lat99_ticks` |
| rail | tick runts in arm B | 0 over the 5 pairs | `runt_margin_ms` = **0.5** |
| S1 2:3 is faster | avg fps | median ratio >= **1.03** | `S1_fps_ratio` |
| S2 2:3 has better 1% lows | 1% low fps | median ratio >= **1.05** | `S2_low1_ratio` |
| rail | interval CV | median ratio <= **1.10** | `S_cv_ratio` |
| rail | latency p99 | median B - A <= **1** tick period | `lat99_ticks` |
| rail | runts | B <= A over the 5 pairs | |

At 6 ms the GPUs together can render faster than the tick rate, so tick caps
the rate there by design; its rail is "tick runs at its tick rate", not
"tick as fast as ema".

## Numbers

Checked against the code by the docs test:

| name | value |
|---|---|
| `PAIRS` | 5 |
| `MAX_REPLACE` | 2 |
| `MIN_FRAMES` | 0.95 |
| `COSTS` | 6ms, 12ms, 24ms |
| `alpha` | 0.05 |
| `P1_dcv_ratio` | 0.80 |
| `P2_dlow1_ratio` | 1.05 |
| `T_fps_ratio` | 0.97 |
| `T_cap_ratio` | 0.985 |
| `S1_fps_ratio` | 1.03 |
| `S2_low1_ratio` | 1.05 |
| `S_cv_ratio` | 1.10 |
| `lat99_ticks` | 1 |
| `runt_margin_ms` | 0.5 |

## Definitions

Decided before any GPU data, checked against the code by the docs test:

| name | value |
|---|---|
| `low1_count` | ceil |
| `lat99_source` | app/frames-detail.csv |
| `config_check` | strict |
| `exit_code_missing` | invalid |
| `fixed_mode` | afr |
| `fixed_gpu_list` | gpu0,gpu1 |
| `fixed_inflight` | 2 |
| `fixed_tick_hz` | 165 |
| `cost_steps_frames` | 6ms 291/900, 12ms 584/600, 24ms 1169/300 |
| `exit_codes` | bench and app, any non-zero invalid |
| `guard_rc_missing` | invalid |
| `gpu1_in_vm` | invalid |
| `gpu1_nvml` | invalid |
| `guard_noise` | invalid |
| `fixed_hash_every` | 0 |
| `fixed_warmup` | 30 |
| `fixed_ramp_s` | 1.5 |
| `fixed_transport` | link-* |
| `split_pacer` | tick |
| `pair_config` | equal except the arm's keys |
| `latency_nonpositive` | no verdict |
| `duplicate_frames` | no verdict |

## Amendments

- 2026-12-07, before any GPU run of either series, decided by the lead
  project manager after an independent re-implementation of this page (the
  analyst's check) found four points the page left open: the display 1% low
  takes ceil(1%) of the intervals; latency p99 comes from the raw
  `frames-detail.csv`, never a summary; the configuration check is strict
  (no lenient mode for a verdict); a missing exit code makes a run invalid.
  The numbers did not change.
- 2026-12-07 (amendment 2), before any GPU run of either series, after the
  test lead's loophole review of the first amendment, decided by the lead
  project manager: the display model and the latency rail use the
  pre-registered 165 Hz, never a rate read from a run; a missing or
  unreadable `guard.rc` makes a run invalid, and both the bench's and the
  app's exit code are read (either one not 0 = invalid); the strict check
  also pins no hashing, the warmup, the load ramp and the transport, the
  split series runs tick in both arms, and the two runs of a pair must agree
  on every configuration key except the arm's own; a counted frame shown at
  or before its submit, or a frame number twice in a frame log, gives no
  verdict. Folded in before any run, when the second GPU came back to this
  machine: a run during which GPU1 was handed to a virtual machine is
  invalid (`gpu1_in_vm`, decided earlier the same day with the system
  administrator), and a run whose bench record does not show that GPU1 went
  unpolled by NVML is invalid (`gpu1_nvml`: NVML polling of GPU1 is a
  suspected crash trigger and is off by default, so a run with it is outside
  the plan). The numbers did not change.
- 2026-12-08 (amendment 3), before any GPU run of either series, decided by
  the lead project manager after the research lead's review of the present
  path on this machine's driver (display-engine flip timeouts on GPU0): a
  run whose folder holds the guard's `guard.noise` file is INVALID-noise
  (`guard_noise`). It is excluded like any invalid run (its pair is dropped
  and may be replaced by repeats 6 and 7 only), it does not stop the series,
  and the report and the verdict print how many run folders of the series
  hold one. The numbers did not change.

## What the report prints

`claims.txt` in the series folder: one row per cost for every claim, every
rail and every opposite claim that holds (HOLDS / FAILS, SUPPORTED / NOT
SUPPORTED, with the median, the number of pairs favouring B and p); the
pairs not used and why; the line `Runs excluded as NVIDIA flip-timeout
noise (guard.noise, amendment 3): N (labels)`, always printed (also with
N = 0), which counts the INVALID-noise runs of the pairs the report examined
(used or dropped; pairs after the 5th valid pair are never read); one line
per claim saying where it may be stated;
and the verdict: COMPLETE (exit 0: these rows are the result, nothing else
may be claimed from the series) or INCOMPLETE (exit 2: not enough valid
pairs, no claim). The report never reads a number to decide which runs to
use.

## The verdict command

`p1b_report.py --verdict OUTDIR` gives the one PREREG-1 verdict for a series
folder; the runners write it to `OUTDIR/verdict.txt`. It finds the series from
the folder and fails closed:

- exit 0 `CLAIMS SUPPORTED`: both primary claims hold at every cost;
- exit 1 `NOT ALL CLAIMS SUPPORTED`: the series is complete, the line says at
  which costs each claim holds and whether the opposite holds anywhere (only
  those statements may be made);
- exit 2 `NO VERDICT`: the folder is missing or not a folder, holds no claim
  series or both kinds, holds a run folder that is not a run of its series
  (another label, a cost not pre-registered, repeat 0), a cost has fewer than
  5 valid pairs after the allowed replacements, or a used run's files are
  broken;
- exit 7 simulated input, exit 8 with `--allow-simulated` (rules computed,
  never a verdict).

A verdict line of a computed series ends with `INVALID-noise runs: N`
(amendment 3).

Every verdict starts with `Criteria: PREREG-1, fingerprint <16 hex digits>`:
the SHA-256 of the constants above as the report holds them, so two verdicts
with the same fingerprint used the same criteria.
