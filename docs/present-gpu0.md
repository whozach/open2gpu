# Presenting GPU1 frames on GPU0 (P1 / L4 design note)

Status: design and test plan. Nothing has been shown on a screen. The facts
below were read on the test PC (vulkaninfo, hyprctl, sysfs); nothing was changed.

## Facts on this PC

- **Both screens are on GPU0** (`0000:01:00.0`, two DisplayPort outputs). Each is
  2560x1440 at 165 Hz and VRR-capable. Hyprland 0.57.2 runs on GPU0 only
  (`AQ_DRM_DEVICES` = the NVIDIA primary node).
- Current desktop settings (we leave them alone):
  - Adaptive sync off (`misc:vrr = 0`, both screens `vrr: false`).
  - Tearing off (`general:allow_tearing = false`).
- GPU0 queue families (driver 620.85.02):

| Family | Queues | Can do | Present to Wayland | Present to X11 (XWayland) |
|---|---|---|---|---|
| 0 | 16 | graphics, compute, copy | **yes** | yes |
| 1 | 2 | copy engine | no | no |
| 2 | 8 | compute, copy | **no** | yes |
| 3-5 | 1-2 | video decode / encode / optical flow | no | no |

- GPU1's family 0 also reports Wayland present support. A swapchain there
  would go through a driver/compositor cross-GPU (PRIME) copy that we don't
  control. **Never create a swapchain on GPU1.**
- Present modes of a Wayland surface on GPU0: MAILBOX, FIFO,
  FIFO_LATEST_READY, IMMEDIATE.
- Present extensions on GPU0:
  - `VK_KHR_present_id`/`present_wait` and their `2` versions
  - `VK_EXT_present_timing`
  - `VK_KHR/EXT_swapchain_maintenance1`
  - `VK_KHR/EXT_global_priority`
  - `VK_NV_low_latency2`

## The problem

GPU0 renders the even frames on its graphics queue. Odd frame N arrives from
GPU1 through `core/link` FrameLink: GPU0's copy engine writes it into a GPU0
"landing" image, taking 0.48 ms for RGBA8 1440p (L1). It must then be copied or
blitted into a swapchain image and presented, in frame order.

If the blit and present for N go on the same graphics queue as GPU0's
rendering:
- **Submitted after frame N+1's rendering:** N waits behind N+1, one whole
  GPU0 frame late.
- **Submitted before it:** the queue waits for GPU1's frame, and N+1's
  rendering waits behind that wait. AFR becomes serial.

DXVK has exactly this problem today (`dxvk_presenter.cpp:292`, presents on its
one graphics queue; `docs/dxvk-afr-plan.md` Step E, question 3).

## Design

Three queues on GPU0:

| Queue | Where | Job |
|---|---|---|
| render | family 0, queue 0 | the game's rendering of even frames (unchanged) |
| link in | family 1 (copy engine) | FrameLink copy-in: host slot → landing image |
| **present** | **family 0, queue 1** | for **every** shown frame, in order: wait until the frame is ready + acquire, blit landing/back buffer → swapchain image, `vkQueuePresentKHR` |

```mermaid
flowchart LR
  G1[GPU1 renders N odd] --> C1[GPU1 copy engine → host slot]
  C1 -- sync_fd --> C0[GPU0 copy engine → landing image]
  G0[GPU0 renders N+1 even, family 0 queue 0] --> P
  C0 -- timeline: landed --> P[present queue, family 0 queue 1: pacer → blit → present]
  P --> W[Hyprland / XWayland, GPU0]
```

Why this shape:

- **Family 0 queue 1, not family 2.** Only family 0 can present to Wayland on
  GPU0. Also, `vkCmdBlitImage` (format conversion RGBA→BGRA, scaling) needs a
  graphics queue. `vkCmdCopyImage` on family 2 would copy RGBA bytes into a
  BGRA swapchain unchanged, giving swapped colours. Family 2 is a fallback
  only if test T1 shows queue 1 waiting too long behind queue 0. In that case:
  convert with a compute shader on family 2, then present from family 0 after
  a semaphore.
- **Even frames take the same path** (wait on GPU0's render timeline, then
  blit, then present). Frame order and pacing then live in one place: the
  pacer on the present thread (`docs/afr-design.md` section 5). Cost: one
  extra blit per even frame. DXVK already does that blit today.
- **No ownership transfers.** Landing images (`createLinkImage`) and the
  swapchain use CONCURRENT sharing over families {0, 1}. Swapchain usage:
  `TRANSFER_DST | COLOR_ATTACHMENT`.
- **Ready times for the pacer:**
  - Odd frames: `readyNs` = the time the FrameLink ticket landed. A CPU wait
    on `ticket.dstTimeline`, or the GPU timestamp from `FrameLink::timing()`.
  - Even frames: the render timeline.
  - The pacer sleeps until `show`, then the present thread submits the blit
    and present (~0.1-0.3 ms of GPU work). So the frame reaches the
    compositor at about `show` + blit.
- **Semaphores per swapchain image.** Use per-image "render done" binary
  semaphores, or `swapchain_maintenance1` present fences. This avoids the
  known semaphore-reuse problem when presents run ahead.
- **Feedback.** With `present_id` + `present_wait`, or
  `VK_EXT_present_timing` (it is on GPU0), the present thread learns when each
  frame was actually shown. Log it as `present_ns` and give it back to the
  pacer. `present_timing` can also take a target time per present, which could
  replace the pacer's sleep. Whether that works through Hyprland/XWayland is
  untested.

Later optimisation (not first): **copy straight into the swapchain image**.
The copy engine writes the host slot directly into an acquired swapchain image
and skips the landing image (saves ~0.5 ms and one image per slot). It needs:
- The swapchain image acquired before the data arrives, which ties up an image.
- The exact swapchain format produced on GPU1 (BGRA), with no scaling.
- DXVK's presenter (HUD, scaling, gamma) skipped.

Only worth it if T1/T3 show the blit matters.

## Hyprland / Wayland / VRR

- **The compositor only ever sees GPU0 buffers.** GPU1 is invisible to it:
  the cross-GPU wait (sync_fd) happens inside GPU0's queues before the present
  queue's blit. NVIDIA + Hyprland use explicit sync (`linux-drm-syncobj`), so
  the compositor waits only on the present queue's work.
- **Proton games** normally present to an X11 surface through XWayland, not
  Wayland directly. Family 0 can present to both, so the design is the same.
- **Present mode with AFR:**
  - **FIFO (vsync, 165 Hz)**, the default choice. Shown frames snap to
    6.06 ms refresh steps, so the pacer's target should be a whole number of
    refreshes. An AFR rate above 165/s just queues.
  - **MAILBOX / FIFO_LATEST_READY** can drop a ready frame when a newer one
    arrives. With AFR, the dropped frames are often one GPU's, which wastes
    that GPU and makes pacing look worse. Not recommended.
  - **IMMEDIATE** tears only if the user enables tearing in Hyprland. It is off
    now, so it acts like a latest-frame mode.
- **VRR** (both screens can do it; it is off now): the screen refreshes when a
  frame arrives, so evenly paced presents become evenly spaced refreshes with
  no vsync rounding. This is the best case for AFR, but uneven pacing also
  shows directly. Turning VRR on is a desktop setting (`misc:vrr`), not
  ours. Test both. The VRR range of the screens is unknown.
- **Fullscreen** may be scanned out directly by Hyprland. Nothing changes for
  us.
- **Latency.** The present path adds the pacer hold (≤ T/2 with two GPUs),
  plus ~2.6 ms (p50) of link time for odd frames (L1). `VK_NV_low_latency2`
  exists on GPU0, for later.

## Test plan (nothing on the user's screens until they say so)

| # | Test | How | Pass |
|---|---|---|---|
| T1 | Does the present queue wait behind rendering? | Headless, GPU0 only, no surface. Queue 0 runs 3/6/10 ms compute bursts. A copy-engine "landing" signal triggers a 1440p blit on (a) queue 0 after the burst, (b) family 0 queue 1, (c) queue 1 with global priority HIGH if allowed, (d) family 2 compute conversion. Measure landing→blit-done with GPU timestamps. | (b) or (c) p95 < 1 ms with 6 ms bursts; (a) shows the serialisation |
| T2 | Which families can present to Wayland / X11 | `vkGetPhysicalDeviceWaylandPresentationSupportKHR` / `XcbPresentationSupport` per family. Needs a display connection only, no surface or window (vulkaninfo already gives the table above). | matches the table |
| T3 | Full AFR present path in a hidden compositor | `gamescope --backend headless -r 165` (no output), pinned to GPU0 with `DRI_PRIME=pci-0000_01_00_0 MESA_VK_DEVICE_SELECT_FORCE_DEFAULT_DEVICE=1` (both cards have the same PCI ID; see `tools/bench/README.md`). afrtest + FrameLink + present queue, FIFO vs MAILBOX vs IMMEDIATE, `present_wait` times. | shown-interval CV ≤ 0.05, 0 runts, 0 out-of-order presents |
| T4 | On screen (needs the maintainer's OK) | Fullscreen on one screen in Hyprland, VRR off, then on (the user switches it), same metrics plus `present_timing` feedback. | same as T3; no visible stutter |

T1 and T3 can run now under the team rules (headless, short). T4 waits for
the maintainer.

## Answer to the DXVK builder (dxvk-afr-plan question 3)

- **Yes**, use a second queue on GPU0: family 0, queue index 1 (family 0 has
  16 queues). Create DXVK's device 0 with 2 queues in family 0. The presenter
  (blit + `vkQueuePresentKHR`) uses queue 1 with its own command pool, for
  all frames, in frame order. FrameLink copy-in stays on the copy engine
  (family 1).
- **Present-capable families on GPU0:**
  - family 0: Wayland and X11.
  - family 2: X11/XWayland only, so no Wayland.
  - copy family 1: none.
- If T1 shows queue 1 waiting behind queue 0, fall back to a family 2
  compute blit followed by a present on family 0.

## Results: L3c present helper (2026-12-06)

`link::Presenter` (core/link/present.h) takes a finished GPU0 image and
presents it. It uses family 0, queue 1, its own command pool, a blit into the
swapchain (RGBA→BGRA), per-image blit-done semaphores and 2 frames in flight;
it recreates the swapchain on OUT_OF_DATE/SUBOPTIMAL. Test:
`o2g_link_test present-ext` (GPU1 pattern → FrameLink → Presenter, readback
of every 16th swapchain image). Script: `core/link/tests/run_l3.sh`.

Conditions:
- Two plain VkDevices (the external-device API) on both GPUs; the GPU pair
  was free of games and other tests.
- GPU0 carried desktop load (a streaming encoder) during every run: samples between 59 and 99 %.
- 2560x1440 at 82.5 frames/s, 12 s, FIFO, KeepAlive on GPU1.
- No window appeared on the desktop (compositor client list checked during
  each run).

| Run | Frames presented | Bad pixels (62 frames checked) | Present interval p50 / p95 ms | Landed → blit start p50 / p95 ms (10 samples) | Blit ms |
|---|---|---|---|---|---|
| `gamescope --backend headless`, GPU0 idle apart from desktop | 990 / 990 | 0 | 12.12 / 15.87 | 0.40 / 3.07 | 0.033 |
| same + 6 ms compute load per frame on queue 0 (measured 5.8 ms) | 990 / 990 | 0 | 12.12 / 16.19 | 1.36 / 5.00 | 0.033 |

- 0 swapchain recreations, 0 frames not shown, CPU acquire p95 0.03 ms,
  CPU present p95 0.4-0.6 ms.
- **`VK_EXT_headless_surface` does not work for presenting on this driver.**
  The extension is listed and the surface is created, but GPU0's family 0
  reports no present support for it. The test stops at start with a clear
  error. Headless gamescope is the working headless path.
- **Queue 1 is not fully independent of queue 0.** With 6 ms of load on
  queue 0, landed → blit start rose from p50 0.40 to 1.36 ms and p95 3.07 to
  5.00 ms. This is only 10 GPU timestamp samples per run. T1 (below) is still
  needed to measure it properly and to try priority HIGH or a family 2 blit.

## Not checked

- **T1 as designed** (3/6/10 ms bursts, queue 0 vs queue 1 vs priority HIGH vs
  family 2). Only the 6 ms case ran, with 10 samples.
- **T3 beyond FIFO**: MAILBOX / IMMEDIATE, `present_wait`, shown-interval CV,
  and afrtest as the frame source.
- **`present_timing` / `present_wait` through Hyprland and XWayland.**
- **The screens' VRR range.**
- **Whether global priority HIGH is allowed** without extra privileges.
- **Windows.**
