# core: shared multi-GPU render core

Small C++17 library (`o2g::core`, namespace `o2g::core`) used by afrtest now
and by the DXVK fork later. Design: `docs/afr-design.md`.

| Header | What |
|---|---|
| `vk/instance.h` | `Instance`, `GpuInfo`, `PciAddress`: GPUs sorted by PCI address; `select("gpu1")` or `select("07:00.0")` |
| `vk/device.h` | `Device`: one VkDevice per GPU, graphics + copy-engine queue, VRAM cap/budget, GPU clock -> CLOCK_MONOTONIC |
| `vk/resources.h` | `Buffer`, `Image`, shader module, barrier, one-off submit, timeline semaphore helpers |
| `vk/check.h` | `O2G_CHECK(vkCall)` throws `VulkanError` on error codes |
| `vk/clock.h` | `monotonicNs()` |
| `afr/router.h` | `FrameRouter`: frame -> device |
| `afr/pacer.h` | `FramePacer`: when to show each finished frame |
| `metrics/frame_log.h` | `FrameLog`, `computeStats`: METRICS.md CSV + summary JSON |

Build alone: `cmake -S core -B build/core -G Ninja && cmake --build build/core && ctest --test-dir build/core`.
From another tool: `add_subdirectory(<path>/core core)` and link `o2g::core`.
