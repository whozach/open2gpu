# GPU1 link dip to Gen2: tests and fix (P1 / L2)

## The problem (found in P0)

GPU1 sits on a chipset slot: PCIe Gen4 x4, Gen1 when idle. When GPU1 is only
lightly busy (about 15-25 %), the driver's power management drops its link to
Gen2 for windows of about 200 ms. A 2560x1440 RGBA8 frame copy then takes
8.1 ms instead of 2.06 ms, and those frames arrive late.

GPU0 (Gen5 x16) is not affected.

## Test

`o2g_link_test stream` runs GPU1 → GPU0 through `core/link` FrameLink at 82.5
frames/s, 2560x1440, sync_fd hand-off, for 12 s (948 frames).
- Every 41st frame is checked pixel by pixel on the CPU. All runs passed.
- The link generation is sampled at 10 Hz from sysfs, plus NVML util and power.
- A frame counts as "at Gen2" when its copy ran while the link was below Gen4.
- `--render-ms=N` adds N ms of GPU1 compute per frame, as a stand-in for AFR
  rendering of every other frame.
- Driver 620.85.02. GPU0 also ran the desktop (60-98 % busy).
- No driver, system or power setting was changed.

## Results

| Run | Frames at Gen2 | GPU1 copy p50 / p95 / max (ms) | GPU1 busy | GPU1 power | CPU (1 core) |
|---|---|---|---|---|---|
| copy only (2 runs) | 66 and 68 / 948 | 2.06 / 8.10 / 8.12 | 20 % | 40.5 W | 8 % |
| + compute keep-alive every 1 ms, graphics queue | 0 | 2.06 / 2.07 / 2.08 | 17 % | 54.3 W | 9 % |
| + compute keep-alive every 2 ms | 0 | 2.06 / 2.06 / 2.08 | 17 % | 46.5 W | 9 % |
| + compute keep-alive every 5 ms | 32 | 2.06 / 2.07 / 8.13 | 20 % | 46.0 W | 12 % |
| + 64 KiB host→VRAM copy every 1 ms, **graphics** queue | 0 | 2.08 / 2.09 / 2.10 | 18 % | 53.7 W | 23 %¹ |
| + 64 KiB host→VRAM copy every 1 ms, **copy-engine** queue | 50 | 2.06 / 8.10 / 8.12 | 21 % | 40.8 W | 9 % |
| + same, every 2 ms, copy-engine queue | 49 | 2.06 / 8.10 / 8.14 | 20 % | 41.2 W | 9 % |
| `KeepAlive` helper, 2 ms, own device, compute queue | 0 | 2.06 / 2.07 / 2.37 | 18 % | 46.6 W | 9 % |
| `KeepAlive` helper, 2 ms, own device, graphics queue | 0 | 2.07 / 2.08 / 2.08 | 18 % | 47.1 W | 9 % |
| `KeepAlive` helper, 2 ms, shared graphics queue | 0 | 2.07 / 2.08 / 2.08 | 18 % | 46.1 W | 9 % |
| bigger copies: RGBA16F (8.3 ms of copying per 12 ms) | 0 (2 runs) | 4.12 / 4.13 / 4.62 | 34 % | 42.2 W | 11 % |
| more copies: RGBA8 at 165/s | 0 / 1897 | 2.06 / 2.07 / 2.27 | 34 % | 43.5 W | 13 % |
| AFR stand-in: GPU1 renders 1 ms per frame | 33 | 2.06 / 2.07 / 8.13 | 22 % | 47.8 W | 8 % |
| same + `KeepAlive` 2 ms (own device, compute) | 0 | 2.06 / 2.07 / 2.09 | 22 % | 54.8 W | 9 % |
| AFR stand-in: 2 ms per frame | 0 | 2.06 / 2.06 / 2.09 | 29 % | 60.3 W | 9 % |
| AFR stand-in: 3 ms per frame | 0 | 2.06 / 2.06 / 2.08 | 36 % | 77.0 W | 11 % |
| AFR stand-in: 6 ms per frame (~50 % of the frame time, 2 runs) | 0 | 2.06 / 2.07 / 2.10 | 58-59 % | 120-122 W | 10 % |
| same + `KeepAlive` 2 ms | 0 | 2.06 / 2.07 / 2.10 | 61 % | 121.7 W | 11 % |

¹ The first keep-alive test thread spin-waited. A plain sleep costs the same as
no keep-alive (9 %).

GPU0 power was 118.7-119.7 W in every run, so the keep-alive does not affect GPU0.

## What this shows

1. **Under real AFR load the dip does not happen.** When GPU1 renders
   ≥ 2 ms per frame (29-61 % busy), there were 0 dips in 4 runs. It still
   happens at 1 ms per frame (33 frames, 3.5 %). So it matters for very light
   games and for the copy-only case.
2. **What works is a tiny job on GPU1's graphics or compute engine every 1-2 ms.**
   Either a compute dispatch or a 64 KiB copy works, as long as the copy is on
   the graphics or compute queue. 5 ms only halves the dips.
3. **The same 64 KiB copy on the copy-engine queue does nothing** (50/948).
   So PCIe traffic alone does not keep the link up. What matters is the
   graphics/compute engine staying out of its low-power state. The link's own
   copies run on the copy engine, which is why the link alone still dips.
4. **More or bigger copies remove it** (RGBA16F, 165/s). But you can't choose
   those to fix the dip.
5. **"Steady pattern" and "pre-posted copies" do not help on their own.** The
   baseline already paces copies steadily, and the link already pre-posts each
   copy with a GPU-side wait on the render. Those runs still dip.

## Fix in core/link: `KeepAlive` (opt-in)

`core/link/keep_alive.h`: a 64 KiB host→VRAM copy every `periodUs` (default
2000) from a sleeping thread. If the previous copy is still running, that tick
is skipped. Two placements:

- `Where::OwnDevice` (default): its own small VkDevice on the same GPU, with
  the compute-only queue family (family 2 here, or graphics if there is none).
  It shares no queue with the caller.
- `Where::SharedGraphicsQueue`: submits on `dev.graphics()` under a mutex
  that the caller also holds for its own submits there.

Cost at 2 ms: +6 W on GPU1 (40.5 → 46.6 W), no measurable CPU (9 % vs 8 %),
and 128 KiB of memory (plus a VkDevice context in OwnDevice mode).

```cpp
#include "link/keep_alive.h"
o2g::link::KeepAliveConfig kc;           // 2 ms, own device, compute queue
o2g::link::KeepAlive keep(gpu1, kc);     // runs until destroyed
```

**Recommendation for the AFR scheduler:** turn it on only when GPU1's measured
render time is below ~2 ms per frame, or when only the link runs (menus,
loading screens, copy-only tests). Above that, it only costs power.

## Not done / not checked

- **Effect of the keep-alive on GPU1 render time.** Not measured per frame.
  At 6 ms per frame, end-to-end time and GPU1 power were unchanged. OwnDevice
  adds a second GPU context, which can add context-switch time on a busy GPU.
  That is another reason to turn it off when GPU1 is busy.
- **Windows.** Not tested.
- **Other driver versions.** Not tested.
- **Real games.** Only the compute stand-in for AFR load was tested.
- **The NVIDIA "prefer maximum performance" setting.** This is a system
  change, so it was **not applied**. Described below for the owner only.

## For the owner: the system-wide alternative (not applied)

NVIDIA's "PowerMizer" setting can keep a GPU in its highest performance state,
so its link would not drop either. It is the driver-level version of the
keep-alive above. It costs more power (all the time, not only while a game
runs) and changes the whole PC. Where it lives (not tried here):

- **Windows:** NVIDIA Control Panel → Manage 3D settings → Power management
  mode → "Prefer maximum performance". It can be set per program, which
  limits it to the game.
- **Linux / X11:** `nvidia-settings` has a PowerMizer mode attribute
  (`GPUPowerMizerMode`, 1 = prefer maximum performance) per GPU. It needs an
  X server. Unverified whether it can be set under Hyprland (Wayland) at all.
- **Linux, any session:** a driver module option
  (`NVreg_RegistryDwords` with PowerMizer keys) in a modprobe config. This
  needs root and a driver reload or reboot, and affects both GPUs.

All three are system changes. They would need the owner's OK through the manager. The
`KeepAlive` helper avoids them.

Raw data: `build/l2/*.json` and per-frame `build/l2/*.csv` (not committed;
re-run with `o2g_link_test stream --seconds=12 --verify-every=41
--keepalive=none|compute|pcie|gfx-shared|own-gfx|own-compute --keepalive-us=N
--render-ms=N --fmt=rgba8|rgba16f --rate=N`).
