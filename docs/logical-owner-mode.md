# Logical owner mode: step F detection on one GPU

Status: **built, CPU-tested only** (no GPU run yet). Fork side: the mode,
the markers, the counters and the CSV columns (local fork build, its own CPU
tests). Core side: title profiles refuse logical-owner logs, and
`parseDetectionLog` reads the counter lines (below).

## Why

Step F detection (`O2G_DETECT=1`, `docs/dxvk-unmirrored.md` "Step F") answers
"which resources would a GPU read without their current contents, how many
per frame, how many bytes". It runs only in AFR mode (run R4 of
`docs/dxvk-real-game-plan.md`), and AFR mode needs a second adapter. On a
machine where only one GPU may be used, the fork runs its plain one-GPU mode
(`O2G_SINGLE_GPU`), where detection is off. So no title gets step F numbers
until a run on two GPUs is made.

Detection does not need a second GPU. It is bookkeeping on the API calls:
the frame's owner, whether a call runs on both GPUs or on the owner only, and
which GPU last wrote each resource. All three come from the fork's own rules,
not from the second device.

## The mode

`O2G_AFR=logical` (a new value; off by default, local builds only):

- Every frame gets an owner by the same rule AFR mode uses
  (`m_router.deviceFor(frame)` after the warm-up frames, so `O2G_SPLIT`
  applies: 1:1, 2:3, ...).
- Every D3D11 call runs once, on GPU0. The tee's broadcast or owner-only
  classification still runs, but only feeds the detector.
- No second device, no twin objects, no frame link, no NVML. GPU1 is never
  enumerated or opened, so the mode is allowed together with
  `O2G_SINGLE_GPU` (unlike `O2G_AFR=afr`, which plain one-GPU mode ignores).
- `O2G_DETECT=1` turns detection on as in AFR mode. Without it the mode only
  counts work per frame (below).
- The mirrored-writes counter (`O2gMirrorCounter`) counts what AFR mode would
  copy to both GPUs.

What it cannot tell: frame times, link or PCIe cost, whether a copy fits in
the frame, bugs of the real second device (twin state, sync), or anything a
GPU computes. It is a diagnosis tool for "is this title AFR-safe, and how
much would cross", not a test of AFR.

Known differences from real AFR detection:

- Real AFR keeps a frame on GPU0 when GPU1 cannot take it (link down, a
  fallback). Logical mode has no such fallback: its counts are those of the
  full owner schedule, an upper bound for the same split.
- Queries: AFR mode reads `GetData` from the GPU that ran `End`; logical mode
  has every result on GPU0. A title whose later calls depend on a query
  result (predication, occlusion) can issue a slightly different call stream.

## Log lines (fork prints, core reads)

All on DXVK's log, as the existing step F lines:

1. The detection-on line names the mode:
   `O2G: step F detection on (O2G_DETECT=1, logical owners: one GPU, no second device): logging reads of data only the other GPU has`
2. Once at exit, just before the mode's summary line (whose label is then
   `logical`), also with detection off: `O2G: step F owners: logical`
3. At exit, work per frame (averages over all presented frames, three
   decimals), also without `O2G_DETECT`:
   `O2G: step F work per frame: draws <a> (indirect <b>), dispatches <c> (indirect <d>); <n> frames`
4. At exit, with detection on, where in the frame the first stale read happens:
   `O2G: step F first cross position: <n> frames, min <x>, median <x>, p90 <x>`
   with `x` = (index of the first draw or dispatch in the frame that reads a
   resource only the other GPU has) / (draws + dispatches in that frame),
   from 0 (the first) to 1, three decimals. The index counts draws and
   dispatches together from 0 each frame; only their reads count (copies,
   clears and the like do not). Median = the lower middle value
   (`v[(n-1)/2]`), p90 = nearest rank (the ceil(0.9 n)-th smallest). Frames
   without such a read are not counted; with none the line is
   `O2G: step F first cross position: 0 frames, none`.

Lines 3 and 4 are printed in AFR mode too (they are cheap), so the two modes
can be compared once two GPUs are allowed. Lines 1 and 2 only in logical
mode; either one marks the log as logical.

Also in the fork, in both modes: an indirect draw or dispatch checks its
argument buffer as a read (`via indirect arguments`). In logical mode
`frames.csv` records owner 0 (the GPU that rendered), so bench readers never
see GPU1 frames that did not happen; the verify CSV keeps the logical owner,
with `hash_owner` = `hash_gpu0` and `hash_gpu1` 0.

Per-frame columns in `O2G_VERIFY_CSV` (when detection is on, both modes):
the existing `cross_count,cross_bytes`, then
`draws,draws_indirect,dispatches,dispatches_indirect,first_cross_at`
(`first_cross_at` empty when the frame had no stale read). In logical mode
the `owner` column is the logical owner; every frame ran on GPU0.

Why these counters:

- Indirect draws and dispatches take their arguments from buffers the GPU
  wrote (GPU-driven rendering). Many per frame point at the class
  "compute-heavy with persistent GPU state" of `docs/p5-gpu1-frame-content.md`
  section 8, where a frame often reads what the previous frame's GPU made.
- The first cross position says how much of the frame runs before it needs
  the other GPU's data. Near 1: a copy-across can run while the frame's
  first part renders. Near 0 (for example a depth pyramid from the last
  frame, read by culling at the start): the frame waits for the whole copy.

Cost: one integer increment per draw or dispatch, one compare at the first
stale read of a frame, five CSV fields per frame. Detection itself already
reads the bound state at every draw (diagnosis mode, not for speed).

## Title profiles (core, built)

A profile entry ("allowed" or "refused") must come from a real two-GPU AFR
run. `parseDetectionLog` (`core/profile/title_profile.cpp`) sets
`Detection::logical` when it sees line 1's marker or line 2, and
`buildTitle` then writes no entry: `logical owners on one GPU
(O2G_AFR=logical): step F counts for diagnosis only; a profile entry needs a
two-GPU AFR run` (`o2g_profile build` exits 2, nothing written). A folder with
both kinds of log is refused the same way. Tests: `core/tests/profile_tests.cpp`
(the marker on either line, nothing crossed, mixed logs), the CLI test, and
three mutants in `core/tests/profile_mutants.py`.

This guard is why the fork must print line 1 or 2 in logical mode: without a
marker, a logical log reads as AFR evidence and could make an "allowed"
entry from a one-GPU run.

Counters (built): `parseDetectionLog` reads lines 3 and 4 into `Detection`
(report only, never into a profile entry). Fail closed as the other counter
lines: a line that does not read (indirect above its total, a negative or
non-numeric value, text after the end, a position outside 0..1 or out of
order, `none` with frames) or a second copy of one stops `o2g_profile build`.
Tests: `core/tests/profile_tests.cpp` (the fork's formats, eleven broken
lines, an entry unchanged by the lines) and eight more mutants.
`tools/d3d11smoke/stepf-report.py` shows them, reads the new verify CSV
columns and labels a logical run "diagnosis only"
(`tools/d3d11smoke/test_stepf_report.py`).

## Core bookkeeping (built)

`core/afr/logical_owners.h` has the same rules without D3D or Vulkan types, for
the front ends in this repository (the Vulkan layer, the D3D12 build): a front
end feeds its calls in with 64-bit resource keys and gets the frame's owner,
the GPUs a call runs on, the stale reads and the lines above.

- `FrameOwners`: the owner per frame (warm-up frames on both GPUs and owned by
  GPU0, then `FrameRouter` with the split), `route(action)` (actions on the
  owner, everything else on both), `runOn(route)` (logical: GPU0 only),
  `renderer()` (logical: GPU0), `needsSecondDevice()` (false for logical).
  Modes `broadcast`, `afr`, `logical` (`parseOwnerMode`, exact names).
- `StaleTracker`: per resource the GPUs holding its current contents; full
  and partial writes, reads, discard, forget; a stale read counted once per
  write and GPU.
- `WorkCounter`: draws, dispatches, indirect ones, the first cross position;
  lines 3 and 4.
- `StepFDetector`: all of it for one run: `call(kind, indirect, reads,
  writes)` (kinds: draw, dispatch, an owner-only action such as a copy, or a
  call on both GPUs), `present()` (the frame's verify-CSV row: `frame, owner,
  renderer, cross_count, cross_bytes`, the four counters, `first_cross_at`),
  `finish()` (line 2 in logical mode, the detection summary, lines 3 and 4).
  Line 1 when detection is on. Cross lines in the fork's text.

Tests (`core/tests/logical_owner_tests.cpp`, ctest `o2g_logical_owner_tests`):
the owners for warm-up 0, 1 and 3 and splits 1:1, 2:3, 3:1, 3:2; the stale-read
rule against a two-GPU content model in which each GPU keeps a version of
each resource (400 random call streams: the tracker finds exactly the reads
of an old copy, per call and GPU, and the detector's per-frame counts match,
in both modes); check 1 below on the core: logical and AFR bookkeeping of
the same stream (200 streams) give the same cross lines, summary, work and
position lines and per-frame counts, and differ only in lines 1 and 2 and the
renderer; the TAA history case (1:1: 118 of 120 frames with a cross, 2:3: 95,
the fork's lavapipe counts); the statistics' definitions; detection off and
broadcast; and the round trip through `parseDetectionLog`: a logical log is
refused by `buildTitle`, the same stream in AFR mode builds an entry with the
detector's numbers. Mutation check: `core/tests/logical_owner_mutants.py`
(ctest `o2g_logical_owner_mutants`, label `mutants`), 36 mutants.

Not built: the Vulkan layer and the D3D12 build do not call it yet. The
layer's routing is frame N on GPU N % 2 (no split setting); `layer_logic_test`
checks that this is the core's owner rule at 1:1 with one warm-up frame.

## Who builds what

- Fork (the DXVK fork's owner): `O2G_AFR=logical`, allowed with
  `O2G_SINGLE_GPU`; owners without a second device; the counters and CSV
  columns; lines 1 to 4. CPU tests in the fork's `tests/o2g/run.sh`: owners
  alternate with one device, the TAA-style history case gives one cross per
  frame as in AFR mode, the counters, the first cross position, the markers.
- Core: the guard above, reading lines 3 and 4, and the same bookkeeping
  for the repository's other front ends (`core/afr/logical_owners.h`; built).

## Checks before a number is trusted

1. CPU: the fork's detector fed the same call sequence in AFR and logical
   bookkeeping gives the same cross lines and summary (the core's copy of
   the rules: built and tested, above).
2. GPU0 only: `d3d11smoke --history` with `O2G_AFR=logical O2G_DETECT=1`
   gives exactly one cross per frame and `first_cross_at` the same each
   frame. This is a GPU run on GPU0: it waits for the same gates as other
   single-GPU runs.
3. When two GPUs are allowed: the same title in AFR and logical mode; the
   resource lists should match, the counts in logical mode should be at
   least AFR mode's.
