# core/link: moving data between the two GPUs

Library `o2g::link` (built with core: `core/CMakeLists.txt` adds this folder).
Works on devices made by `o2g::core::Device` **or** on VkDevices created
elsewhere (DXVK): see "Devices you did not create" below.
Background and numbers: `docs/P0-RESULTS.md`.

| File | What |
|---|---|
| `link_device.h` | `LinkDevice`: the non-owning view of one GPU the link runs on, made from a `core::Device` or an `ExternalDevice` (raw handles + your `vkGetDeviceProcAddr`). All link Vulkan calls go through its function table |
| `frame_link.h` | `FrameLink`: send a finished image/buffer from GPU1 to GPU0 through a ring of pinned host slots imported into both GPUs; copy-engine queues on both sides; sync_fd hand-off (or CPU-wait fallback, or the host relay); GPU timestamps per transfer |
| `host_relay.h` | `HostRelay`: carries a signal from one GPU to the other through the CPU without a shared semaphore. The destination's work is submitted at once, waiting on a timeline of its own device; one worker thread waits for the source value, then signals the destination value with `vkSignalSemaphore` (never submits). FIFO; a failed or stopped source is signalled anyway and counted (`forced`); wake-up to signal measured per hand-off. `Mode::Manual` runs it in the caller's thread (tests). `FrameLink` uses it in `SyncMode::HostRelay`, the layer for its hand-offs when built with it (`docs/windows-link.md`) |
| `paired_alloc.h` | for mirrored resources, raw `VkDevice` + function pointers (DXVK-friendly): `allocatePairedChunk()` = same device address on both GPUs (capture/replay); `PairedHostHeap` = one host mmap imported into both, sub-allocated. Rules and numbers: `docs/link-paired-alloc.md` |
| `keep_alive.h` | `KeepAlive`: tiny GPU job every 1-2 ms that stops GPU1's link from dropping to Gen2 when GPU1 is lightly busy (opt-in; `docs/link-gen2-dip.md`) |
| `gpu_monitor.h` | sysfs + NVML sampler (`GpuMonitor`, `MonitorOptions`): by default the link state only, from the PCIe port above each GPU at most once a second, and no NVML (not loaded); NVML (util, VRAM, power, optional PCIe TX/RX) per GPU only with an interval of at least `minNvmlIntervalMs` (5 s), counted by `Nvml::calls()`. `readLink()` (one-off) and `LinkReader` (repeated: the maximum once, the current state at most once per interval) never read the GPU's own `current_link_*`. NVML from `libnvidia-ml.so.1` or `nvml.dll` |
| `link_health.h` | a GPU's link before and after a run: `SysfsHealth` (link state, AER of the GPU and of the port above), `NvmlHealth` (link state, PCIe replay counter, one read per GPU per interval), `stopReasons()` = the stop rule. Windows notes: `docs/windows-link.md`; risks: `docs/link-aer-risks.md` |
| `tests/link_test.cpp` | two-GPU test program `o2g_link_test` (headless) |
| `tests/external_test.cpp` | `stream-ext` / `ext-check`: the same on plain `vkCreateDevice()` devices, no `core::Device` |

## FrameLink in 6 steps (core::Device)

```cpp
#include "link/frame_link.h"
// 1. both devices need the link extensions
core::Device::Options o;
o.requiredExtensions = o2g::link::requiredDeviceExtensions();
o.optionalExtensions = o2g::link::optionalDeviceExtensions();   // sync_fd + timestamps
core::Device gpu0(inst, inst.select("gpu0"), o), gpu1(inst, inst.select("gpu1"), o);
// 2. one link, slot = one frame
o2g::link::FrameLinkConfig cfg;
cfg.slotBytes = 2560 * 1440 * 4;   // RGBA8 (x8 for RGBA16F)
o2g::link::FrameLink link(gpu1, gpu0, cfg);
// 3. images both queues of a GPU may use (CONCURRENT gfx + copy family)
auto src = o2g::link::createLinkImage(gpu1, {2560, 1440}, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
auto dst = o2g::link::createLinkImage(gpu0, {2560, 1440}, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT);
// 4. per GPU1 frame: render into src, leave it in TRANSFER_SRC_OPTIMAL (or GENERAL),
//    signal a timeline 'render' = N on gpu1's graphics queue, then
o2g::link::Ticket t = link.send(src.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, render, N,
                                dst.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                {2560, 1440}, VK_FORMAT_R8G8B8A8_UNORM);
// 5. GPU0 work that reads dst waits on (t.dstTimeline, t.dstValue); or CPU: link.wait(t.id)
// 6. before re-rendering into src: wait link.srcTimeline() >= t.id (copy-out done)
//    before re-using dst: pass your own "dst is free" timeline as send(..., dstWait, value)
```

Rules: one thread per link. The link submits to both devices' transfer
queues; nobody else may submit to them at the same time (give the link a
queue of its own, or lock functions, see below). `link.timing(id)` gives GPU
timestamps of both copies (CLOCK_MONOTONIC ns) for the last ~4 x slots transfers.

Never import memory into a device that the driver could refuse (read-only,
file-backed, someone else's pointer): one refused host import makes every later
allocation on that VkDevice fail (P0, driver 620.85.02). The link only imports
its own anonymous read-write allocation.

## Devices you did not create (DXVK)

```cpp
#include "link/frame_link.h"
#include "link/keep_alive.h"
o2g::link::ExternalDevice d1;                  // same for GPU0
d1.instance = instance; d1.physicalDevice = phys1; d1.device = device1;
d1.getInstanceProcAddr = myGetInstanceProcAddr; // your loader's entry points
d1.getDeviceProcAddr = myGetDeviceProcAddr;     // (nullptr = libvulkan's)
d1.transferQueue = linkQueue1; d1.transferFamily = copyFamily1;   // a queue the link may use
d1.graphicsQueue = gfxQueue1;  d1.graphicsFamily = gfxFamily1;
d1.enabledExtensions = { ...what you passed to vkCreateDevice... };
d1.enabledFeatures.timelineSemaphore = true;
d1.enabledFeatures.synchronization2 = true;
d1.enabledFeatures.hostQueryReset = true;      // if enabled (timestamps)
// only if you also submit to linkQueue1 yourself:
d1.lockTransferQueue = [&] { myQueueMutex.lock(); };
d1.unlockTransferQueue = [&] { myQueueMutex.unlock(); };
d1.label = "gpu1";

o2g::link::FrameLink link(d1, d0, cfg);       // throws a clear error if anything is missing
o2g::link::KeepAlive keep(d1, {});            // own small device on GPU1's compute family
auto img = o2g::link::createLinkImage(ld1, ...);  // ld1 = o2g::link::LinkDevice(d1), optional helper
```

The link never owns or destroys your device or queues, and never calls
`vkDeviceWaitIdle` or `vkQueueWaitIdle` on them.

### Shutting down (link/teardown.h)

```cpp
#include "link/teardown.h"
// stop sending, then, before you destroy your devices:
o2g::link::ShutdownReport r = o2g::link::shutdownLinkStack(&link, &keep, {},
    [&] { return presenter.shutdown(); });   // presenter optional
if (!r.clean) log(r.detail);                 // e.g. a hung GPU: objects abandoned on purpose
```

Order: drain the link (own timelines, 5 s) → presenter (own fences, then its
queue, then destroy) → link objects → optional quiet pause → KeepAlive last.

- **KeepAlive goes last.** The link's final copies and frees then run with
  GPU1's link at full speed: without KeepAlive, 49 of 948 copies ran at a lower
  link speed in the 12 s stream test. GPU1 also sees one load change, after all
  link traffic. A guess, not tested: fewer link speed changes at run edges may
  mean fewer of the correctable PCIe errors seen at run starts and ends.
- **A failed wait destroys nothing.** If a wait times out or the device is lost,
  `FrameLink::shutdown`, `KeepAlive::shutdown` and `Presenter::shutdown` destroy
  nothing the GPU may still use: semaphores, pools, buffers, imported memory
  and the pinned host ring (~42 MiB at 1440p) are leaked until the process
  exits. The report says what was abandoned. Freeing memory that a hung GPU
  still writes would turn a hang into a fault.
- **Every step runs** even after an earlier one failed. KeepAlive's thread
  always stops. `shutdown()` is idempotent, and destructors call it.
- **Unit test:** `ctest --test-dir build/core -R o2g_link_unit` (also run
  `build/core/link/o2g_link_unit`). It runs the real FrameLink/KeepAlive code
  against a fake Vulkan driver, needs no GPU, and does not link libvulkan. It
  checks:
  - the step order;
  - healthy: everything destroyed, link objects before KeepAlive's, no
    device or queue wait;
  - GPU1 hung and GPU1 lost: not one object destroyed, not even by the
    destructors, and the call returns in under 2 s;
  - KeepAlive on the app's queue with a hung GPU: nothing destroyed.
  With the old shutdown put back (wait for the whole device, then destroy
  everything), 10 of its checks fail.

### Requirements for external devices

Set these in `VkDeviceCreateInfo` of **both** GPUs' devices (FrameLink):

| What | Needed for | If missing |
|---|---|---|
| extension `VK_EXT_external_memory_host` | host ring imported into both GPUs | `FrameLink` throws: `LinkDevice(gpu1): the device was created without: extension VK_EXT_external_memory_host ...` |
| feature `timelineSemaphore` (Vulkan 1.2) | tickets, slot reuse | throws `... without: feature timelineSemaphore` |
| feature `synchronization2` (Vulkan 1.3, or `VK_KHR_synchronization2` on 1.2) | barriers and submits | throws `... without: feature synchronization2` |
| a **transfer queue** + its family index | the link's copies (`ExternalDevice::transferQueue/Family`) | throws `LinkDevice(gpu1): missing transfer queue + family index` |
| graphics family index | link images shared with the graphics queue | throws `missing graphics queue family index` |
| optional: extension `VK_KHR_external_semaphore_fd` (both) | GPU-side hand-off GPU1→GPU0 (`SyncMode::SyncFd`) | **no error**: the link uses `SyncMode::CpuWait` (a worker thread waits for GPU1, then submits GPU0); `describe()` says `cpu-wait` |
| only for `SyncMode::HostRelay`: `vkWaitSemaphores` on GPU1, `vkSignalSemaphore` on GPU0 (core 1.2, or the KHR names) | the host relay (no extension) | throws `FrameLink: host relay needs vkWaitSemaphores on gpu1 and vkSignalSemaphore on gpu0` |
| optional: feature `hostQueryReset` + extension `VK_KHR_calibrated_timestamps` (or EXT) | `FrameLink::timing()` GPU timestamps | no error: timing() returns no GPU times (`describe()` has no "timestamps") |
| only for `allocatePairedChunk()`: features `bufferDeviceAddress` + `bufferDeviceAddressCaptureReplay` | same device address on both GPUs | `allocatePairedChunk` returns the failing VkResult |

A Vulkan layer that creates the link on devices it sees from inside the
chain also sets `ExternalDevice::setLoaderData` (the loader's
`vkSetDeviceLoaderData`): the link's command buffers are allocated below the
layer, so the loader does not set their dispatch pointer (the layer in
`layer/` does this).

Queues: the link needs a queue on each GPU that **only it** submits to, or the
lock functions above. Best is a copy-engine queue (a family with TRANSFER but
no GRAPHICS/COMPUTE: family 1 here, 2 queues per GPU). If your device already
uses queue 0 of that family, ask for 2 queues in it at device creation and
give the link queue index 1. On GPU0, presenting GPU1's frames needs a second
graphics-family queue as well (`docs/present-gpu0.md`).

KeepAlive needs **nothing** at device creation: in its default mode
(`Where::OwnDevice`) it makes its own small VkDevice on GPU1's compute family
(`ext-check` case `keepalive_on_bare_device`). `Where::SharedGraphicsQueue`
needs `graphicsQueue` and a lock.

Every failure above is a `std::runtime_error` from the constructor, listing
**all** missing items at once. The check runs before the link creates
anything on the device, so nothing is left behind (`o2g_link_test ext-check`:
7 cases, no crash).

### Windows / Proton build

The link code compiles for Windows with llvm-mingw (`x86_64-w64-mingw32-g++`):
the host ring uses `VirtualAlloc` there, and sync_fd is off (Linux handle
type), so the link uses the CPU-wait hand-off, or the host relay when asked
for (`FrameLinkConfig::sync = SyncMode::HostRelay`). If you include `windows.h`
before calling `LinkFns::CreateSemaphore` directly, `#undef CreateSemaphore`
first (Win32 macro); the link's own headers handle it.
Not run yet under Wine/Proton: whether Wine's Vulkan layer gives
`VK_EXT_external_memory_host` and timeline semaphores to a Windows DLL on this
driver. On Windows the link does not calibrate GPU timestamps against the host
clock (no `CLOCK_MONOTONIC` domain); GPU durations still work.

### Building the link inside another project (no core::Device)

Compile `link/frame_link.cpp`, `link/link_device.cpp`, `link/keep_alive.cpp`,
`link/teardown.cpp` and `vk/check.cpp` with `-DO2G_LINK_NO_CORE` and the `core/` directory on the
include path. This drops the `core::Device` constructors and the global
Vulkan-loader fallback, so the library has no link-time dependency on
`libvulkan`/`vulkan-1.dll`. Every Vulkan call then goes through the
`getInstanceProcAddr`/`getDeviceProcAddr` you put in `ExternalDevice`, and
`instance` plus `getInstanceProcAddr` become required. Checked: Linux shared
library with `-Wl,--no-undefined`, and x86_64 + i686 llvm-mingw DLLs.

## Test program

```sh
cmake -S core -B build/core -G Ninja && ninja -C build/core
build/core/link/o2g_link_test stream --fmt=rgba8 --rate=82.5 --seconds=4      # L1 correctness/timing
build/core/link/o2g_link_test stream --seconds=12 --keepalive=own-compute --keepalive-us=2000  # L2 link dip
build/core/link/o2g_link_test stream-ext --seconds=12 --keepalive=own-compute --keepalive-us=2000  # L3a: plain VkDevices
build/core/link/o2g_link_test ext-check        # L3b: missing extension/feature/queue -> clear error
build/core/link/o2g_link_test paired           # paired chunks + host heap
build/core/link/o2g_link_test memlock --mib=16,64,256,1024,4096   # host imports vs ulimit -l
GPU_GUARD=<path>/gpu-guard.sh core/link/tests/run_l3.sh build/core build/l3   # whole L3 series
```

`stream`, `stream-ext` and `present-ext` start gently. They pause
`--quiet-s` (1 s) after setup, ramp the frame rate from 10% to 100% over
`--ramp-s` (2 s), run `--seconds` at full rate, ramp down, and pause again
before teardown. Only the full-rate window is measured. `--ramp-s=0` gives
the old behaviour (0.5 s warm-up skipped).

`soak-ext` keeps `--gap-s` (2 s) quiet gaps around its big allocations, paces
them, and waits 1 s between create/destroy cycles. Its cycles run KeepAlive on
the existing device, so they create no new VkDevice. `ext-check` waits
`--gap-s` (1 s) between cases.

`run_l3.sh` refuses to start without `GPU_GUARD`. It wraps every run in
`gpu-guard.sh pre/post`, leaves `IDLE_GAP` (12 s) between runs, and reads GPU
state only every 2 s.
