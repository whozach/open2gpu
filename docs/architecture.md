# Architecture

How the pieces of Open2GPU fit together, for contributors. Design reasoning
for the two-GPU path is in [afr-design.md](afr-design.md); how to build and
test is in [CONTRIBUTING.md](../CONTRIBUTING.md).

## The parts

| Part | Where | What it is |
|---|---|---|
| Render core | `core/` | C++17 library `o2g::core`: GPU setup, which GPU renders which frame, when each frame is shown, frame logs. No game code; used by afrtest now and by the DXVK build. |
| Link | `core/link/` | Library `o2g::link`: moves finished frames from the rendering GPU to the display GPU over PCIe through pinned system memory, without a bridge. |
| afrtest | `tools/afrtest/` | Headless Vulkan test program: renders a synthetic scene with a cost knob on one GPU or two, through the core and the link, and writes frame logs. Lets the core be measured without a game. Also its run scripts and report tools. |
| DXVK build | separate tree ([dxvk-build.md](dxvk-build.md)) | A modified DXVK (Direct3D 11 to Vulkan) that puts a game's frames on two GPUs, using a copy of the link. Runs inside Wine/Proton. |
| App | `tools/app/` | Linux desktop app (PySide6): game profiles, launching with the right settings, a live page and overlay model fed by the frame log. |
| Bench | `tools/bench/` | Runs a program (under a GPU guard if you have one; without one only when told so), samples the GPUs, reads its frame log and writes a summary. |
| Frame feed reader | `tools/framefeed/` | Python reader for the live frame ring, with the frame CSV as fallback. |
| Link test | `tools/linktest/` | Measurements of the PCIe link between the cards (P0). |
| Direct3D 11 smoke test | `tools/d3d11smoke/` | A tiny Direct3D 11 program to check the DXVK build. |
| Vulkan layer | `layer/` | An implicit Vulkan layer for native Vulkan games (P5). Tested on a stand-in driver only; nothing has run on a real GPU yet. See `layer/README.md`. |
| Layer probe | `tools/layerprobe/` | The smallest Vulkan program that turns the layer's alternate-frame path on, for the first runs of the layer on real GPUs. Tested on the layer's stand-in driver only. See `tools/layerprobe/README.md`. |
| Fork patches | `patches/` | Patch series for the DXVK and vkd3d-proton forks. Empty until a series is published. |
| Scripts | `scripts/` | Checks to run before a push or a release: `prepush-scan.sh` (private details), `release-check.sh`, `check-patches.py`, `spdx-headers.py`. |
| CI | `tools/ci/`, `.github/workflows/` | CPU test matrix, Windows cross-build check. |

## Inside the core

| Module | Files | What |
|---|---|---|
| Vulkan setup | `core/vk/` | `Instance` (GPUs sorted by PCI address, `gpu0` = first), `Device` (one VkDevice per GPU with a graphics and a copy queue, VRAM cap, GPU clock converted to the host clock `monotonicNs()`), buffers and images, the Vulkan error check (`vk/check.h`) |
| Which GPU renders a frame | `core/afr/router.h`, `core/afr/split.h` | `FrameRouter`: a fixed pattern (`2:3` = 2 of every 5 frames on the display GPU). `SplitController`: an automatic split from each GPU's measured cost per frame, rate-limited, with a minimum share per GPU, optionally snapped to short patterns |
| Step F on one GPU (logical owners) | `core/afr/logical_owners.h` | `FrameOwners` (warm-up, split, routes; logical mode runs every call on GPU0), `StaleTracker` (which GPU has each resource's current contents), `WorkCounter`, `StepFDetector` (the step F lines and verify-CSV rows); [logical-owner-mode.md](logical-owner-mode.md) |
| When a frame is shown | `core/afr/show_pacer.h`, `tick_pacer.h`, `latest_ready.h`, `frame_limits.h`, `pacer.h` | `makeShowPacer(mode)` is the one place a pacer is made. `tick` (default): one frame per tick of a display-clock grid. `off`: shown when ready. `ema` (`FramePacer`): opt-in only, see the README's Warning section. Tick options: divisor, unshown-frame limit, latest-ready, fixed start (`StartCadence`: starts one tick period apart) |
| Moving a frame to the display GPU | `core/afr/transport.h`, `cpu_transport.h`, `core/link/` | `FrameTransport` interface; a CPU-copy stand-in; the link's `FrameLink` (pinned host ring, copy engines on both GPUs, hand-off by sync_fd semaphore or a CPU-wait worker) |
| Records | `core/metrics/` | `FrameLog` (frames.csv, frames-detail.csv, summary.json; columns only ever added at the end), `Dist` (percentiles), `FrameRingWriter`/`Reader` (live feed, [frame-feed.md](frame-feed.md)), `SubmitTrace` (per-call timing of the submit path, off unless asked for) |
| Platform layer | `core/platform/` | what differs between Linux and Windows outside the link: the host clock `monotonicNs()`, the wait until a show time (`waitUntil`: system timer, then busy-wait), shared file mappings ([portability.md](portability.md#the-platform-layer)) |
| Tests | `core/tests/` | CPU-only unit, edge, soak, property, ring, trace and platform tests and the firewall source check ([testing.md](testing.md)) |

## One frame, two GPUs

```mermaid
flowchart LR
  S[submit loop] -->|frame n| R{router or split}
  R -->|display GPU| G0[render on GPU0]
  R -->|other GPU| G1[render on GPU1] --> L[link: copy-out, host ring, copy-in on GPU0]
  G0 --> RD[ready on the display GPU]
  L --> RD
  RD --> P[pacer: show time from the display clock or a user setting]
  P --> SH[shown, in frame order]
  SH --> LOG[frame log and live ring]
  G0 -. cost per frame .-> R
  G1 -. cost per frame .-> R
```

Frames are submitted in order and shown in order. The rendering GPU of each
frame comes from the router (fixed) or the split controller (automatic); the
split controller learns each GPU's cost per frame from finished frames. Frames
rendered on the other GPU are copied to the display GPU by the link. The pacer
decides when each ready frame is shown.

The diagram shows afrtest. In the DXVK fork the tee (see the
[glossary](glossary.md#labels-used-in-the-docs)) decides which GPU renders each
frame in the router's place; in the Vulkan layer, the layer does.

Threads in afrtest: the present loop; optionally a submit thread
(`--submit-thread`) so a slow submit never delays showing a ready frame; in the
link's CPU-wait mode a worker thread. The frame queue, the split's routing and
the display GPU's graphics queue are shared under locks.

## The pacing firewall

Rule: **a number that times a release** (tick period, tick phase, hold, ring
depth, start throttle, frame-rate cap) **comes from the display or from a user
setting, never from a time measured on a GPU.** The split controller's
per-GPU costs may change which GPU renders a frame, never when a frame is
shown. Diagnostics (the frame log, `copy_ns`, the live ring, the submit trace)
are written for people and tools to read; no pacing code reads them.

What enforces it (all in `ctest`, so every change and every CI run checks it):

| Test | Kind | Fails when |
|---|---|---|
| `o2g_pacer_firewall` (`core/tests/pacer_firewall.sh`) | source check | a tick / pacer-choice / latest-ready / limits / divisor source names the split controller, a per-GPU cost or frame time; any pacing source (including `ema` and the split) names the frame log, the live ring, `copyNs` or the submit trace; afrtest's show time is computed from anything but the pacer, the latest-ready grid and `--max-fps` |
| `testPacerFirewall`, `testTickVariantsFirewall` (`o2g_core_tests`) | behaviour | release times change when the same ready times come with other GPU labels or when the split sees other per-GPU times (tick on both grids, off, divisor 1-3, unshown limit, latest-ready, start cadence) |
| `o2g_split_property_tests`, invariant I7 | behaviour, closed loop | a show time of a split-driven run is off the tick grid or differs from a replay of the same ready times with every frame labelled GPU 0 |
| `o2g_core_tests` instance counters, `ema_pacer_instances` in every afrtest `summary.json` | behaviour | the default path creates an `ema` pacer |

If a change trips one of these, the change is what needs rethinking: do not
widen the patterns or the tolerances to make it pass.

## Data that leaves a run

| File | Written by | Read by |
|---|---|---|
| `frames.csv`, `frames-detail.csv` | `FrameLog` (afrtest; the DXVK build writes its own frames.csv) | reports (`p1b_report.py`, `frame_log_analysis.py`), bench, app live page and overlay. Format rules: [frame-feed.md](frame-feed.md) |
| `summary.json` | `FrameLog::writeSummaryJson` | reports, bench, app |
| live frame ring (`--feed FILE`) | `FrameRingWriter` | `FrameRingReader`, `tools/framefeed/frame_ring.py` |
| `submit-trace.csv` (`--trace-submit`) | `SubmitTrace` | `frame_log_analysis.py trace` |

Every reader is fuzzed with broken input (`afrtest_reader_fuzz`).

## Platforms

Linux first. What the core needs for a Windows build, and what already builds
and passes its tests there: [portability.md](portability.md).
