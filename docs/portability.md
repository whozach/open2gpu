# Portability: what the core needs on Windows

Status of the core (`core/`) and afrtest for a native Windows build, from a
cross build with a mingw-w64 clang (llvm-mingw) on Linux. Nothing here has run
on Windows itself; the test programs ran under Wine (CPU only, no window, no
GPU). The DXVK build is a separate tree and runs inside Wine on Linux today
([dxvk-build.md](dxvk-build.md)); this page is about a build for Windows itself.

## Check it

```sh
tools/ci/win-cross-check.sh <llvm-mingw>/bin                # build only
tools/ci/win-cross-check.sh <llvm-mingw>/bin <path-to-wine>  # build and run the CPU tests under Wine
tools/ci/win-layer-check.sh <llvm-mingw>/bin                # link check of the Vulkan layer DLL
```

The script cross-builds the core parts without Vulkan, seven CPU test
programs and two tools as static `.exe` files and syntax-checks the Vulkan
parts and afrtest against the Vulkan headers. With a Wine binary it runs the
tests headless with every graphics DLL disabled (`WINEDLLOVERRIDES`), no
display variables and no Vulkan driver, runs the Python ring reader (on the
host) against rings the Windows writer made under Wine, and prints the wait
jitter table.

Result (llvm-mingw 20261202, clang 23):

| Part | Windows build | Tests under Wine |
|---|---|---|
| `afr/` pacers (`tick`, `ema`, `off`, latest-ready, unshown limit, divisor), `split`, `router` | builds, 0 warnings | `o2g_edge_tests` 150,857 checks, `o2g_split_property_tests` 505, `o2g_soak` 4 runs x 10 simulated minutes, `o2g_tick_study`: all pass |
| `metrics/` `dist`, `frame_log`, `submit_trace` | builds, 0 warnings | `o2g_submit_trace_tests` 42 checks pass |
| `metrics/frame_ring` (Windows file mapping, restart in place) | builds, 0 warnings | `o2g_frame_ring_tests` 156 checks pass; the Python reader's 29 checks pass on rings the Windows writer made |
| `platform/` clock, wait, file mappings | builds, 0 warnings | `o2g_platform_tests` 68 checks pass; jitter below |
| `vk/` (instance, device, resources), `afr/cpu_transport`, `link/keep_alive`, afrtest `main.cpp` | compile (syntax check with the Vulkan headers, in the script; not linked, no Vulkan loader in the cross build) | - |
| `link/gpu_monitor`, `link/link_health` | builds, 0 warnings | `o2g_link_health_unit` against a fake NVML DLL: all pass ([windows-link.md](windows-link.md)) |
| `link/frame_link`, `link/paired_alloc`, `link/link_device`, `link/present`, `link/teardown` | compile (syntax check with the Vulkan headers); host memory through `platform/host_memory` | - |
| the Vulkan layer (`layer/`, with `link/frame_link`, `link/host_relay`, `link/link_device`, `vk/check`, `metrics/submit_trace`, `platform/clock`, `platform/host_memory`) | `VkLayer_open2gpu_afr.dll` links (`win-layer-check.sh`): 0 warnings, every symbol resolved, exports exactly the eight names of `layer/src/exports.map` (through `layer/src/exports.def`), imports only `KERNEL32.dll` and the C runtime (no `vulkan-1.dll`, no NVML), C++ runtime linked in. Built a second time through `layer/CMakeLists.txt` as a Windows build: `VkLayer_open2gpu_afr.dll` (no `lib` prefix), the build-folder manifest names `.\\VkLayer_open2gpu_afr.dll`, same exports and imports. The GPU hand-off is the Windows stub (`layer/src/sem_handoff.h`): routing stays off ([windows-link.md](windows-link.md#the-hand-off-between-two-gpus)). Linked a third time with the host-relay hand-off (`-DO2G_LAYER_HOST_RELAY`, off by default), same checks | not loaded (no Vulkan loader under the CPU-only rules) |

Fixed while checking (small, tested on Linux and under Wine): a test used
`std::llabs` without `<cstdlib>`; the pacing study used `M_PI`, which is not
standard C++; the test memory probe read `/proc` only and gave 0 on Windows (it
now reads the working set, about 12 MB in the soak, +0 KiB over 10 simulated
minutes); `clock_gettime` needs `-pthread` with mingw (winpthreads). For the
layer: its log file is opened with `O_NOINHERIT | O_BINARY` on Windows (there
is no `O_CLOEXEC`), and its exports come from `exports.def` instead of
`__declspec(dllexport)`, which would be added to `vk_layer.h`'s own declaration
of `vkNegotiateLoaderLayerInterfaceVersion`.

## The platform layer

`core/platform/` is the one place in the core (outside the link) with
different code for Linux and Windows:

| File | Linux | Windows |
|---|---|---|
| `platform/clock.h` `monotonicNs()` | `CLOCK_MONOTONIC` | `QueryPerformanceCounter`, converted to ns |
| `platform/clock.h` `waitUntil()`, the pacer's wait | `clock_nanosleep` (absolute) until `--spin-us` before the show time, then busy-wait | a high-resolution waitable timer (`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`; a plain waitable timer before Windows 10 1803), one per thread, then busy-wait |
| `platform/clock.h` `hostTimestampToNs()` | calibrated Vulkan timestamps in `VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR` (ns as they are) | `VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR` (counter ticks, converted the same way as `monotonicNs()`), so GPU times and frame logs share one clock |
| `platform/clock.h` `processId()`, `wallClockNs()` | `getpid`, `CLOCK_REALTIME` | `GetCurrentProcessId`, `GetSystemTimeAsFileTime` |
| `platform/file_map.h` | `open` + `mmap(MAP_SHARED)`, identity by inode | `CreateFileW` (shared read, write, delete) + `CreateFileMappingW` / `MapViewOfFile`, identity by file index and volume |

The wait's algorithm is shared and is tested on a fake clock
([testing.md](testing.md#9-platform-layer-o2g_platform_tests-o2g_wait_jitter)).
Its timer is the only part that differs; the pacer firewall check covers it
(it may wait for a time, never decide one).

**Frame ring on Windows.** A file another process has mapped cannot be
replaced on Windows, so the writer restarts in place there: it opens the
existing file (grown if needed, never shrunk), sets the header's magic to 0,
clears the slots, stores a new generation and the magic last. Readers (C++ and
Python) wait while the magic is 0, follow a new generation by mapping again
(the slot count may differ), and drop a batch during which the header changed.
Linux keeps the rename (a reader never sees a shrinking file); the in-place
way is tested on Linux too, under the sanitizers.

**Wake-up jitter under Wine** (`o2g_wait_jitter`, 2,000 deadlines at 165 Hz per
row, one run; Wine on a Linux desktop CPU, **not a Windows measurement**):

| spin | late p50 | p99 | p99.9 | max | late > 1 ms | early | timer woke late p50 / p99 |
|---|---|---|---|---|---|---|---|
| 0 | 100.5 us | 265.3 us | 679.3 us | 846.4 us | 0 | 0 | 99.9 / 264.8 us |
| 200 us | 0.1 us | 314.6 us | 1,595.9 us | 2,558.3 us | 6 | 0 | 103.3 / 513.6 us |
| 1,000 us | 0.1 us | 10.2 us | 424.6 us | 1,296.1 us | 1 | 0 | 102.2 / 332.6 us |

Wine reported the high-resolution timer as available. The same program
natively on the same Linux machine: timer about 61 us late at p50, about 90 us
at p99 with no spin. What a real Windows timer does is not measured; the table
only shows the code path works and never returns early.

## Linux-only parts and what each needs on Windows

| Part | Where | Linux mechanism | Windows needs |
|---|---|---|---|
| Live frame ring | `core/metrics/frame_ring.cpp` | done: platform layer (above), restart in place on Windows | - |
| Link hand-off between GPUs | `core/link/frame_link.cpp` | the copy-out's semaphore exported as a **sync_fd** and imported on the display GPU (GPU waits, no CPU in between) | Windows has no sync_fd, and every Windows semaphore handle type needs the same `deviceUUID` on both sides, which two GPUs never have: the CPU-wait mode (`--link-sync cpu`: a worker thread waits on the source GPU, then submits the copy-in), chosen by itself there, or the host relay (`SyncMode::HostRelay`: the copy-in is submitted at once and waits on a GPU0 timeline that a worker signals from the host once the copy-out is done; the worker never submits) ([windows-link.md](windows-link.md)). |
| Pinned host ring for the copies | `frame_link.cpp`, `paired_alloc.cpp` | done: `platform/host_memory` (`mmap(MAP_POPULATE)` / `VirtualAlloc` with every page touched, optional `mlock` / `VirtualLock`) + `VK_EXT_external_memory_host` | whether the Windows driver offers `VK_EXT_external_memory_host` with the needed alignment must be checked on a Windows driver (not checked). |
| GPU monitor, link health | `core/link/gpu_monitor.cpp`, `core/link/link_health.cpp` | NVML loaded at run time (`platform/dynlib`); AER counters and link state from `/sys/bus/pci/devices/` | done: `nvml.dll` from the system folder, link state from NVML; AER has no user-mode source on Windows: the NVML replay counter stands in, the event log is design only ([windows-link.md](windows-link.md)). |
| Host clock and GPU clock calibration | `core/platform/clock.cpp`, `core/vk/device.cpp` | done: `QueryPerformanceCounter` and the matching Vulkan time domain (above) | whether a Windows driver offers `VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR` next to the device domain is not checked (without it there is no calibration, as on Linux today) |
| Sleeping until a show time | `core/platform/clock.cpp` (`waitUntil`, used by afrtest) | done: high-resolution waitable timer plus the final spin (`--spin-us`) | jitter on Windows itself not measured. On a real swapchain the present mode paces instead. |
| Runners and guard | `tools/afrtest/run_*.sh`, `tools/bench`, the GPU guard | bash, sysfs, `nvidia-smi` | Linux tools; a Windows test setup needs its own (out of scope here). |
| App | `tools/app` | PySide6, sysfs, gamescope, Wine/Proton launch | Linux app; on Windows the game runs natively, so most of the launcher does not apply. |

Portable now: everything under `core/afr`, `core/metrics` and
`core/platform`, the frame CSV and summary formats, and the Python readers
(standard library only; the ring reader reads the header with `os.read` and
maps with `mmap(access=...)`, both on Windows too; it ran here on Linux,
against rings from the Windows writer, not on a Windows Python).

## What stays for the link work

The link's Windows needs, what is built and what is design only:
[windows-link.md](windows-link.md). Left Linux-only: sync_fd hand-offs (the
link falls back to its CPU-wait mode; the layer has no fallback yet) and the
two-GPU test program `o2g_link_test` (`mlock`, `/proc`).
