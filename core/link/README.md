# core/link: moving data between the two GPUs

Library `o2g::link` (built with core: `core/CMakeLists.txt` adds this folder).
Uses `o2g::core::Device` (one VkDevice per GPU, picked by PCI address).
Background and numbers: `docs/P0-RESULTS.md`.

| File | What |
|---|---|
| `frame_link.h` | `FrameLink`: send a finished image/buffer from GPU1 to GPU0 through a ring of pinned host slots imported into both GPUs; copy-engine queues on both sides; sync_fd hand-off (or CPU-wait fallback); GPU timestamps per transfer |
| `paired_alloc.h` | for mirrored resources, raw `VkDevice` + function pointers (DXVK-friendly): `allocatePairedChunk()` = same device address on both GPUs (capture/replay); `PairedHostHeap` = one host mmap imported into both, sub-allocated. Rules and numbers: `docs/link-paired-alloc.md` |
| `keep_alive.h` | `KeepAlive`: tiny GPU job every 1-2 ms that stops GPU1's link from dropping to Gen2 when GPU1 is lightly busy (opt-in; `docs/link-gen2-dip.md`) |
| `gpu_monitor.h` | 10 Hz NVML + sysfs sampler (util, VRAM, PCIe TX/RX, link gen/width, power); `readLink()` |
| `tests/link_test.cpp` | two-GPU test program `o2g_link_test` (headless) |

## FrameLink in 6 steps

```cpp
#include "link/frame_link.h"
// 1. both devices need the link extensions
core::Device::Options o;
o.requiredExtensions = o2g::link::requiredDeviceExtensions();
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

Rules: one thread per link; the link owns both devices' `transfer()` queues
(do not submit to them from another thread). `link.timing(id)` gives GPU
timestamps of both copies (CLOCK_MONOTONIC ns) for the last ~4 x slots transfers.

Never import memory into a device that the driver could refuse (read-only,
file-backed, someone else's pointer): one refused host import makes every later
allocation on that VkDevice fail (P0, driver 620.85.02). The link only imports
its own anonymous read-write mapping.

## Test program

```sh
cmake -S core -B build/core -G Ninja && ninja -C build/core
build/core/link/o2g_link_test stream --fmt=rgba8 --rate=82.5 --seconds=4      # L1 correctness/timing
build/core/link/o2g_link_test stream --seconds=12 --keepalive=own-compute --keepalive-us=2000  # L2 link dip
build/core/link/o2g_link_test paired           # L3 paired chunks + host heap
build/core/link/o2g_link_test memlock --mib=16,64,256,1024,4096   # host imports vs ulimit -l
```
