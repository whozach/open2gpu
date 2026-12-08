# AFR in the Open2GPU core (design note, P1)

Status: design for P1 (synthetic scene). P2 (DXVK fork) reuses the same pieces.
Code: `core/` (devices, router, pacer, frame log) and `tools/afrtest/` (test scene).
Link numbers below come from the P0 link test (`docs/P0-RESULTS.md`).

## 1. The idea

Alternate frame rendering (AFR): frame N is rendered completely by one GPU,
frame N+1 by the other. Each GPU has a whole frame's time to work, so with two
equal GPUs the frame rate can approach 2x (measured: 1.63-1.66x over the clean card, see P1-RESULTS). The price: the second GPU's frames
must be copied to the GPU that drives the display, frames must be shown evenly
spaced (pacing), and nothing may depend on the previous frame's GPU results
unless we copy it.

```mermaid
flowchart LR
    CPU[Frame loop / game thread] -->|even frames| G0[GPU0: render frame N]
    CPU -->|odd frames| G1[GPU1: render frame N+1]
    G1 -->|copy engine, ~2 ms| H[(pinned host buffer, imported in both GPUs)]
    H -->|GPU0 copy engine| G0C[GPU0: frame N+1 image]
    G0 --> P[Pacer]
    G0C --> P
    P -->|even spacing| D[Present on GPU0 / headless timestamp]
```

## 2. Pieces in `core/`

| Piece | File | Job |
|---|---|---|
| `Instance` | `core/vk/instance.h` | Lists real GPUs **sorted by PCI address**; picks by PCI address or `gpu0`/`gpu1` alias (env `O2G_GPU0/1` can remap). Never uses Vulkan enumeration order. |
| `Device` | `core/vk/device.h` | One `VkDevice` per GPU: graphics queue, dedicated copy-engine queue when present, command pools, VRAM cap + budget check (allocations past the cap fail with a clear message), GPU-timestamp to `CLOCK_MONOTONIC` mapping. |
| Resources | `core/vk/resources.h` | Buffer/image/shader/barrier/timeline helpers. Plain structs, no hidden state. |
| `FrameRouter` | `core/afr/router.h` | `deviceFor(frame) = frame % deviceCount`. One device = plain single-GPU path through the same code. |
| `makeShowPacer` | `core/afr/show_pacer.h` | Picks the frame pacer by the `pacer` setting: `tick` (default, `TickPacer`, `core/afr/tick_pacer.h`), `ema` (`FramePacer`, `core/afr/pacer.h`, opt-in) or `off` (section 5). |
| `FrameLog` | `core/metrics/frame_log.h` | Frame CSV + summary JSON in the shared format ([metrics.md](metrics.md)), same stat definitions as the baseline harness. |
| `FrameTransport` | `core/afr/transport.h` | Interface for moving a finished frame to the display GPU: `send(frame, src, srcReady, value, dst, dstLayout) -> Done{sem, value}`. Implemented by core/link's `FrameLink` (through a small adapter) and by `CpuCopyTransport` (`core/afr/cpu_transport.h`, CPU memcpy stand-in). |
| Link | `core/link/` | `FrameLink`: ring of pinned host slots imported into both GPUs, copy engines, sync_fd; also paired allocations, keep-alive, monitor. |

`core/link` builds on `core::Device`, so there is one device bootstrap.

## 3. Per-device resource mirror

Every GPU gets its own copy of everything a frame needs:

- pipeline, layouts, shaders (built on both at start-up);
- a ring of render targets, command buffers and timestamp queries
  (`inflight` slots per GPU, default 2) and one timeline semaphore;
- static data (meshes, textures) uploaded to both ("broadcast"). In P1 the
  scene is procedural, so there is nothing to upload.

Per-frame inputs (frame number, camera, cost knob) go in push constants, so the
CPU writes them once per frame for the GPU that renders that frame. In P2,
dynamic buffers the CPU writes every frame live in one host buffer imported
into both GPUs (P0 proved this is coherent with no flushes), so no copy is
needed for them (see `docs/dxvk-afr-plan.md`).

## 4. What is copied, and where the copy sits

P1 copies **only the final image** of each GPU1 frame: 2560x1440 RGBA8 =
14.7 MB. Nothing else crosses the link.

Path per odd frame (P0 numbers, Gen4 x4 link on GPU1):

1. GPU1 graphics queue renders frame N into its target, signals its timeline.
2. GPU1 **copy-engine queue** waits on that, copies image -> slot k of the
   shared host ring (~2.06 ms). Signals a sync_fd semaphore.
3. GPU0 **copy-engine queue** waits on the sync_fd (no CPU in the loop,
   29/48 us p50/p95 in P0), copies host slot k -> a GPU0 image (Gen5 x16,
   well under 1 ms).
4. That GPU0 image is what gets presented (or timestamped, headless).

Copies run on the copy queues, so both GPUs keep rendering the next frames
while a copy is in flight. The host ring has 3 slots so GPU1 can write frame
N+2 while GPU0 still reads frame N. End to end, a GPU1 frame reaches GPU0
about 3 ms (p50) / 4 ms (p95) after GPU1 finished it (P0, 82.5/s).

Link budget: at 2 x 82.5 = 165 fps shown, GPU1 sends 82.5 frames/s = 1.2 GB/s
of about 6 GB/s measured. FP16 would be 2.4 GB/s. That leaves room for one
small history buffer later, not for G-buffers.

Known link problem (P0): when GPU1 is only lightly busy, its link drops to
Gen2 for ~200 ms windows and a copy takes 8.1 ms. In AFR GPU1 renders half the
frames, so it should stay busy; F5 logs link gen per copy to check this.

## 5. Pacing

Without pacing, two GPUs that each take T ms can finish frames in uneven pairs
(e.g. 3 ms then 17 ms apart). The average FPS looks doubled, but it feels like
the single-GPU rate (classic AFR micro-stutter). GPU1's frames are also ~3 ms
later because of the copy, which makes the pairs worse.

### Setting

One setting chooses the pacer everywhere: `pacer` = `tick` | `ema` | `off`
(environment variable `O2G_PACER`, `afrtest --pacer`, app profile key `pacer`).
`core::makeShowPacer(mode, options)` is the only place a pacer is created.

| `pacer` | Default | How a finished frame's show time is chosen |
|---|---|---|
| `tick` | **yes** | The first tick of a fixed grid at or after the frame is ready, one frame per tick, in order. The grid period is the display's refresh period (setting `O2G_PACER_HZ`, 1..1000, the same name as in the DXVK fork; `afrtest --tick-hz` overrides it; afrtest's default is 165). The grid's phase comes from a clock: headless, ticks at whole multiples of the period on `CLOCK_MONOTONIC` (a virtual display clock, not the real display); `--tick-phase first` puts tick 0 at the first frame instead. On a real swapchain this is what FIFO present does. |
| `tick` options | off by default | **Divisor** `O2G_PACER_DIV=N` / `afrtest --tick-div N` (1..8): the tick period is N x the refresh period, a lower rate (e.g. 165 / 2 = 82.5 Hz); a user or profile setting, no tool sets it from GPU timings. **Unshown limit** `afrtest --unshown N`: a frame starts only while fewer than N frames are started and not yet shown or dropped (a constant count; `core::UnshownLimit`). **Latest-ready** `afrtest --latest-ready`: at a frame's tick, if the next frame is finished too, that one is shown instead and the older one is dropped (`core::LatestReadyGrid`; on a real swapchain the present mode `VK_EXT_present_mode_fifo_latest_ready`; a dropped frame must still reach the temporal history copy). Effects (CPU study): `docs/tick-pacing.md`. |
| `ema` | no, only when named | `FramePacer`, below: holds early frames to an even spacing derived from recent per-GPU frame times. |
| `off` | no | Shown when ready (`afrtest` uses this for one-GPU runs unless told otherwise). |

**Inputs rule:** a number that times a release (tick period, tick phase,
hold, ring depth, start throttle, frame-rate cap) comes from the display or
from a user setting. The split controller's per-GPU frame times set the work
split only and never reach a pacer. Checked by `testPacerFirewall` in
`core/tests` (release times are identical whatever GPU rendered each frame and
whatever per-GPU times the split saw) and by `core/tests/pacer_firewall.sh`
(the tick, pacer-choice, divisor, unshown-limit and latest-ready sources read
no split or per-GPU value; afrtest's show time comes only from the pacer or the
latest-ready grid, and `--max-fps`). `testTickVariantsFirewall` repeats the
behavioural check for the divisor (1, 2, 3), the unshown limit,
latest-ready and the fixed start (`StartCadence`). All run under `ctest`.

The default path never creates a `FramePacer`: `core/tests` checks it with
the class's instance and call counters, and `afrtest` writes
`ema_pacer_instances` into every `summary.json`. CPU tests of the command
line: `tools/afrtest/test_pacer_cli.sh`.

`tick`, CPU test (same arrivals as below, 165 Hz grid): interval CV 0.44, 0
runts, 100.2 fps. The CV is high because 100 fps on a 165 Hz grid is a mix
of 1-tick and 2-tick intervals. Above the refresh rate `tick` shows one frame
per tick (capped at the refresh rate); below it, intervals are whole ticks.
Not measured on GPUs yet. **All P1 and P1b results in `docs/P1-RESULTS.md`
and `docs/P1b-RESULTS.md` used `ema`** (then called "pacer on").

### `ema` (`FramePacer`)

`FramePacer::schedule(gpu, readyNs)` returns the time to show a frame:

- `readyNs` = when the frame is presentable **on GPU0** (for GPU1 frames: after
  the upload in step 3, so the copy delay is inside the measurement).
- Each GPU's frame time `T_g` is an EMA of the gap between that GPU's own
  consecutive ready times (smoothing 0.1).
- Target spacing = `1 / sum(1/T_g)` (T/2 for two equal GPUs; also right for
  unequal GPUs).
- `show = max(ready, min(lastShown + 0.99*target, ready + min(target, 33 ms)))`.
  A frame is never shown before it is ready, and never held longer than one
  target interval (fixing the phase never needs more; more would only queue).
- Drain: if every one of the last 2 x gpuCount frames was held, the hold is
  plain queueing, so the schedule is pulled in by up to 5% of the target per
  frame. This stops latency from creeping when the GPUs speed up.

GPU-free unit test (`core/tests`): two GPUs at 20 ms each, GPU1 finishing
3 ms after GPU0, +/-0.5 ms jitter. Unpaced interval CV 0.70; paced CV 0.02,
0 runts, same average FPS (100.0 vs 100.1). After a speed-up from 20 to
14 ms per GPU, the hold returns to 0 ms.

Where the pacer runs (any mode): on the thread that presents. Headless (P1), the frame
loop waits until `show` (`platform::waitUntil`: `clock_nanosleep` on Linux, a
high-resolution waitable timer on Windows, then `--spin-us` of busy-wait) and
logs that time as `present_ns`. With a swapchain (the link builder), the present call
for a frame is issued at `show`. In DXVK the present already runs on its own
submit/present thread; the pacer sits there, just before `vkQueuePresentKHR`
(answer to the DXVK builder's open question).

Back-pressure: each GPU keeps at least one frame queued (`inflight` >= 2 per
GPU), so the per-GPU cadence measures GPU throughput, not the pacer's own
delays. The CPU only blocks when a GPU's ring is full.

## 6. Unequal GPUs

GPU0 also drives the desktop (~65-70% busy before any test, per the baseline
harness), so it is slower than GPU1 (68.0 vs 83.4 fps at 12 ms per frame).
With strict N%2 routing, total speed is 2 x the slower GPU and GPU1's frames
queue up. `FrameRouter` therefore takes weights (`--split 2:3` = GPU0 renders
2 of every 5 frames, spread evenly); the pacer's target `1 / sum(1/T_g)`
already handles unequal rates. Measured (P1 F5): 2:3 gives the evenest
spacing on this PC, because GPU1 sets the pace and GPU0 keeps slack for the
desktop. 4:5 gives the most fps but uneven spacing. Every 1-GPU vs 2-GPU result names
the baseline GPU and the desktop state.

Policy (P1b, `docs/P1b-RESULTS.md`):

- **Default split on the test PC: fixed 2:3.** It had the best 1% lows at 6,
  12 and 24 ms per frame (3 repeats each, GPU0 84-90% busy with the desktop).
- **`--split auto` is opt-in.** `SplitController` measures each GPU's busy
  time per frame and moves the display GPU's share so GPU1 sets the pace and
  GPU0 stays under a target load. With free (fractional) shares it reacted
  well to extra GPU0 load but lost 1% lows to 2:3 on an idle desktop: the
  frame order becomes irregular. It now snaps to short patterns (2:3, 1:2,
  1:3, ...; `--snap`), still to be accepted on an idle pair.
- **Below ~4 ms of GPU time per frame, use one GPU (GPU1, not the display
  GPU) instead of AFR.** At such costs a GPU0 frame is due every few ms, and
  each burst of desktop work on GPU0 shows up as a slow interval: AFR 2:3 gave
  1% lows of 0.39x / 0.62x / 0.82x of GPU1 alone at 1.5 / 3 / 4.5 ms, 1.36x
  at 6 ms (the automatic split: better from ~4 ms). Average fps still gains
  from ~3 ms (1.37x), none at 1.5 ms. The threshold was measured with GPU0
  85-90% busy with desktop work and will move with that load. `afrtest`
  prints a warning when the fastest GPU's median render time is under 4 ms.
  Switching automatically is a later step.

## 7. Temporal effects (later, P2+)

The P1 scene has no data from earlier frames, on purpose. Real games do: TAA
and upscaler history, motion vectors of the previous frame, shadow/GI caches,
persistent render targets, UAV accumulation, GPU readbacks/queries.

In AFR, frame N+1 (other GPU) reads what frame N wrote. Options, in order:

1. **Discard**: resources cleared or fully overwritten before being read
   (D3D11 discard hints, clears, `loadOp` DONT_CARE) need no copy.
2. **Copy the history**: copy the written resource to the other GPU through
   the same host path. One FP16 1440p history buffer = 29 MB/frame, which
   fits the link budget once; it sits in the critical path, so it adds latency
   and limits scaling.
3. **Refuse AFR** for that title (profile), or use a different split
   (e.g. post/upscaler on GPU1, "stage offload").

DXVK's `DxvkCommandList::track` sees every read/write, so a dependency tracker
there can tell (1) from (2) (see `docs/dxvk-afr-plan.md`). A "broadcast" debug
mode (both GPUs render every frame, hashes compared) catches wrong tracking;
afrtest already hashes frames (`--hash-every`).

## 8. Latency

AFR does not lower latency. Each frame still takes T to render, plus up to one
pacer hold (<= T/2 with two GPUs), plus ~3 ms copy for GPU1 frames. We report
it, we do not hide it.

Measured (P1b-3, submit to shown, p50): with 2 frames queued per GPU and the
pacer on, AFR adds +2.4 / +4.8 / +9.4 ms over one GPU with 2 queued at 6 / 12 /
24 ms per frame, almost all pacer hold; it is still lower than one GPU with
the usual 3 queued (14.4 vs 18.0, 28.9 vs 36.1, 57.5 vs 72.2 ms), with the same
1% lows as 3 queued. Recommended: 2 frames in flight per GPU, pacer on
(`afrtest` keeps `--inflight 3` as its default so earlier results stay comparable). Pacer off gives one-GPU latency but
brings back runts (1% low 79.6 vs 122.6 fps at 12 ms).

## 9. Failure handling

- VRAM: each `Device` has a cap (default 1 GiB in tests) and checks the heap
  budget; over the limit the run stops with a clear message.
- GPU waits time out after 5 s with an error, no hang.
- Never import memory that could be refused (a refused host import breaks
  all later allocations on that device, P0 M2). If a GPU fails, the plan is to
  fall back to single-GPU rendering on GPU0.

## 10. P1 steps

- F1 core skeleton, F2 single-GPU scene + calibration + frame CSV, F3 this note.
- F4: `afrtest --gpus gpu0,gpu1`: two `Device`s, weighted router, frames of
  GPU1 to GPU0 through a `FrameTransport` (FrameLink or the CPU stand-in),
  pacer on (now `ema`); `present_ns` = paced completion time on GPU0.
- F5: results vs one GPU in `docs/P1-RESULTS.md`: 1.63-1.66x the clean GPU
  and 1.87-2.25x the desktop GPU with a 2:3 split at 6-24 ms per frame, better
  1% lows, 0 runts (`ema` pacer), and every checked frame hash-identical to
  single-GPU rendering (frames 0-119 at 12 ms; every 60th frame in a 10-minute
  run; 300 of 300 on the D3D11 smoke test).
