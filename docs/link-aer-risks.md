# Link code: behaviours that could stress GPU1's PCIe link or firmware

A review of the link code (`core/link/`, the layer's present path, the link
test tools) for things that could provoke PCIe errors (AER) or a stalled GPU
firmware call on the second GPU, with a proposed safe default for each. CPU
review only: no GPU was used, nothing here is measured, and none of the
proposals is built yet unless the table says so. Items 1, 2, 3, 7 and 12 are
built and tested on fakes (fake NVML library, fake sysfs trees, the layer's
fake driver); none has run on a GPU.

## What is known about the test machine (facts first)

- GPU1 sits in a chipset slot, PCIe Gen4 x4; idle it drops to Gen1, under
  load it goes back to Gen4 (a retrain each time).
- Five corrected receiver errors (RxErr) were logged, all on the chipset
  port above GPU1, none on either GPU. Four of the five came within about
  2 s of a run starting or ending on GPU1; one came inside a link test that
  imported host memory into GPU1. None came during a 10-minute continuous run.
- GPU1's firmware stopped answering (Xid 119, a firmware control call timing
  out) about 1.3 s after a two-GPU run ended, in the idle gap. The call that
  timed out came from a fan tool's NVML polling (1 s). Later GPU1 hung the
  same way about 20 s after boot, with no test running, on the same kind of
  call, while that tool polled it.
- Guesses (not tested): the link-state change at a run's edge is marginal on
  this slot; NVML calls that reach the firmware in that window can stall it.

So the risks below are of three kinds: **NVML calls to GPU1** (firmware),
**load edges** (link retrains at the start and end of GPU1 work), and
**traffic over the link** (config reads, large DMA mappings).

## The list

| # | Behaviour | Where | Why it could matter | Proposed safe default |
|---|---|---|---|---|
| 1 | NVML sampled every 100 ms on both GPUs: memory, utilisation, PCIe TX and RX (each counter call samples a ~20 ms window), power = 5 calls per GPU per period, 50 calls/s to GPU1 | `GpuMonitor` (`core/link/gpu_monitor.cpp`); started at 100 ms by the link bandwidth test (`tools/linktest/src/bw.cpp`) | the same kind of call as the fan tool's 1 s polling that sat at both hangs, 50 times as often | GPU1 gets **no NVML calls unless asked**: the sampler takes a per-GPU interval, 0 = sysfs only (link state), and refuses less than the rate the bring-up has cleared (5 s until slower sampling has passed; then 2 s, then 1 s). No PCIe throughput counters on GPU1 by default. `Nvml::calls()` (built) goes into every run's summary. **Built:** `MonitorOptions` (per-GPU `nvmlIntervalMs`, default none, and then NVML is not even loaded; `minNvmlIntervalMs` 5000, shorter is refused; `pcieCounters` off; period 1 s); `linktest bw` takes `--nvml-gpu0-ms`, `--nvml-gpu1-ms`, `--nvml-min-ms`, `--pcie-counters` and records the settings and `nvml_calls` |
| 2 | One-off NVML queries at a program's start (free VRAM, handles) | `checkVram()` and `gpuJ()` in `tools/linktest/src/main.cpp` | a firmware call at a run's edge, the window the hang followed | take free VRAM from Vulkan (`VK_EXT_memory_budget`, already read there as the fallback) and the link from sysfs; NVML only with an explicit option. **Built:** `--nvml-at-start` (`info`, `import`, `bw`); `info` records `nvml_calls` |
| 3 | The link state read from the GPU's own config space, once per frame with `--copy-csv`, every sampler period otherwise | `readLink()` (`gpu_monitor.cpp`), the per-frame reads in `bw.cpp` | `current_link_speed` of the GPU makes the kernel read the GPU's link status register: a config request over the marginal link, hundreds per second per frame | read the **port above the GPU** instead (the same link's status, seen from the chipset side, so the request never crosses the link) and at most once a second; per-frame link reads off unless a study needs them. **Built:** `readLink`/`readLinkAt` take the current state from the port above and the maximum as the smaller of the GPU's and the port's (no port with a link above: no state, never the GPU's own); `LinkReader` reads the maximum once per GPU and the current state at most once per interval (1 s; 0 only for a study); `GpuMonitor` refuses link reads more often than 1 s; `bw` reads per frame only with `--per-frame-link` (with `--copy-csv`). Whether the kernel answers `max_link_*` from a cache or from config space was not checked, so the GPU's maximum is read once |
| 4 | AER counters read from sysfs | `SysfsHealth` (`core/link/link_health.cpp`, built), the guard | none: these are the kernel's own counters, no device access | keep; this is the safe source |
| 5 | The keep-alive job: a 64 KiB copy every 2 ms on GPU1's graphics or compute engine, started and stopped as a step | `KeepAlive` (`core/link/keep_alive.cpp`; opt-in, used only by the link test tool) | holds the link at Gen4 while it runs (fewer retrains during a series), but its start and abrupt stop are load edges; in its own-device mode it also creates and destroys a second GPU1 context at the edges | keep it **off by default** (it is). If used: start it before the timed window, never create its own device at a run's edge (share the graphics queue), and stop it gradually (period 2, 4, 8, 16 ms over about a second) rather than in one step. Measure first: the guarded start/stop test with and without it |
| 6 | Load edges at the start and end of GPU1 work | every runner; the layer at the game's start and exit | four of five corrected errors and the hang sat at run edges (a pattern in five events, not a proven cause) | where we own the program (test tools, benches): ramp up over 1-2 s and ramp down the same way; at least 10 s idle between runs (the guard's +2 s and +10 s looks). The layer does not own the game's end: it adds no work at teardown beyond draining what is in flight |
| 7 | GPU1 objects made and freed at the edges: the layer's twin device at the game's `vkCreateDevice`, the link (3-slot pinned ring imported into both GPUs) at `vkCreateSwapchainKHR`, all of it freed at `vkDestroyDevice` | `layer/src/afr_layer.cpp`, `FrameLink` | context creation and large mappings on GPU1 in the first and last seconds of a run | unavoidable at the game's start and end; avoid **in between**: a swapchain recreated with the same size and format reuses its link instead of freeing and re-importing the ring (today each recreation makes a new link); a resize that changes the size makes a new one. **Built:** same size, format, layers, usage and image count from `oldSwapchain` keeps the stand-ins and the link (counter `linkReuses`) |
| 8 | Size of pinned host imports: the ring is 3 frames (1440p RGBA8: 44 MiB; 4K at 8 bytes per texel: 199 MiB) imported into both GPUs; the paired host heap and the memory test went up to 4 GiB | `FrameLink`, `PairedHostHeap`, `o2g_link_test memlock` | each import pins pages and maps them for the GPU's DMA; nothing ties it to AER, but it is the largest one-time event on GPU1's link and the one corrected error not at a run edge came during a test that imported host memory into GPU1 | cap a ring at 3 slots and 256 MiB per link (above it: GPU0-only with a note); the 4 GiB memory test only by hand, never in a series; allocate before the timed window |
| 9 | Host waits on GPU work: driver waits with timeouts (5 s in the layer and the link, 2 s for the keep-alive, the CPU-wait worker in 100 ms slices) | `frame_link.cpp`, `afr_layer.cpp`, `keep_alive.cpp` | none found that polls GPU state in a tight loop; a hung GPU makes each wait last its full timeout | keep. After a lost device the layer and the link stop calling the GPU (layer state "lost"; the link abandons its objects instead of destroying them); keep that |
| 10 | Status polls: `vkGetFenceStatus` every 2 ms (keep-alive), the counter of a timeline semaphore per present (layer) | `keep_alive.cpp`, `afr_layer.cpp` | a CPU read of a value the driver keeps; whether it crosses PCIe is not known; 500/s at most | keep; the keep-alive one goes with item 5 |
| 11 | Sync_fd hand-offs: export on GPU1, import on GPU0, one per crossing | `frame_link.cpp`, the layer | kernel objects only, no device access | keep |
| 12 | A GPU monitor in the app: NVML every 1 s on both GPUs | `tools/app/o2gapp/live.py` (outside the link code) | the same rate as the fan tool's polling | the same rule as item 1 for GPU1 (no NVML until cleared, then the cleared rate); the bench runner already has `--no-nvml` and a GPU1 interval. **Built:** [nvml-policy.md](nvml-policy.md) is the one rule for every tool; `o2gbench.nvml` asks NVML only about GPU0 by default (GPUs listed from sysfs, handles by PCI address), GPU1's rows come from sysfs (link from the port above, at most 1/s); `--gpu1-interval-ms` defaults to 0, below `--nvml-min-ms` (5000) refused; the app's Live page follows the same default (`gpu1_nvml_ms`); tests in both tools against the fake NVML library fail on any default call to GPU1 |

## Order to adopt them

1. Items 1, 2 and 12 (NVML to GPU1) before the first GPU run after the
   restart: they are the only ones tied to the hang's call, and the
   after-reboot order adds NVML to GPU1 step by step anyway.
2. Item 3 (link reads from the port above) with item 1: same code.
3. Items 5, 6 and 7 after the guarded start/stop test has measured whether
   ramps and a light load between runs change the error count.
4. Item 8's cap with the next link change.

Already safe: items 4, 9, 10 and 11.
