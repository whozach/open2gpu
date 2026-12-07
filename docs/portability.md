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
```

The script cross-builds the core parts without Vulkan and five CPU test
programs as static `.exe` files, and with a Wine binary runs them headless with
every graphics DLL disabled (`WINEDLLOVERRIDES`), no display variables and no
Vulkan driver.

Result (llvm-mingw 20261202, clang 23):

| Part | Windows build | Tests under Wine |
|---|---|---|
| `afr/` pacers (`tick`, `ema`, `off`, latest-ready, unshown limit, divisor), `split`, `router` | builds, 0 warnings | `o2g_edge_tests` 150,857 checks, `o2g_split_property_tests` 505, `o2g_soak` 4 runs x 10 simulated minutes, `o2g_tick_study`: all pass |
| `metrics/` `dist`, `frame_log`, `submit_trace` | builds, 0 warnings | `o2g_submit_trace_tests` 42 checks pass |
| `metrics/frame_ring` | builds as a stub (below) | not run: the ring itself is not ported |
| `vk/` (instance, device, resources), `afr/cpu_transport`, `link/keep_alive`, afrtest `main.cpp` and `scene.cpp` | compile (syntax check with the Vulkan headers; not linked, no Vulkan loader in the cross build) | - |
| `link/frame_link`, `link/paired_alloc`, `link/gpu_monitor` | **do not build**: `sys/mman.h`, `dlfcn.h` | - |

Fixed while checking (small, tested on Linux and under Wine): a test used
`std::llabs` without `<cstdlib>`; the pacing study used `M_PI`, which is not
standard C++; the test memory probe read `/proc` only and gave 0 on Windows (it
now reads the working set, about 12 MB in the soak, +0 KiB over 10 simulated
minutes); `clock_gettime` needs `-pthread` with mingw (winpthreads).

## Linux-only parts and what each needs on Windows

| Part | Where | Linux mechanism | Windows needs |
|---|---|---|---|
| Live frame ring | `core/metrics/frame_ring.cpp` | `mmap` of a shared file; a writer restart renames a new file over the old one; readers notice by inode | `CreateFileMapping` / `MapViewOfFile` on the same file layout; a replace that works while a reader has the file mapped (a rename with POSIX semantics, `FILE_RENAME_FLAG_POSIX_SEMANTICS`, or re-initialising in place and bumping the header's generation, which readers already follow); file identity from `GetFileInformationByHandle`. Today on Windows the writer refuses with a clear error and readers see no ring, so the frame CSV stays the feed. |
| Link hand-off between GPUs | `core/link/frame_link.cpp` | the copy-out's semaphore exported as a **sync_fd** and imported on the display GPU (GPU waits, no CPU in between) | Windows has no sync_fd. Options: export the semaphore as `VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT` (a timeline semaphore shared by handle), or use the existing CPU-wait mode (`--link-sync cpu`: a worker thread waits on the source GPU, then submits the copy-in), which needs no export and is the first thing to try. |
| Pinned host ring for the copies | `frame_link.cpp`, `paired_alloc.cpp` | `mmap(MAP_ANONYMOUS | MAP_POPULATE)` + `VK_EXT_external_memory_host`; `mlock` in tests | `VirtualAlloc` (+ `VirtualLock`, which needs a larger working-set minimum via `SetProcessWorkingSetSize`); whether the Windows driver offers `VK_EXT_external_memory_host` with the needed alignment must be checked on a Windows driver (not checked). |
| GPU monitor | `core/link/gpu_monitor.cpp` | NVML through `dlopen("libnvidia-ml.so.1")`; PCIe error counters (AER) and link state from `/sys/bus/pci/devices/` | NVML is `nvml.dll` (`LoadLibrary`); link width and speed from NVML; AER counters have no user-mode source on Windows (the stop rule would need another signal, e.g. NVML Xid events). |
| Host clock and GPU clock calibration | `core/vk/clock.h`, `core/vk/device.cpp` | `CLOCK_MONOTONIC`; `VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR` for calibrated GPU timestamps | `QueryPerformanceCounter` and `VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR`, so frame logs and GPU timestamps share one clock. mingw's `clock_gettime` builds and ran under Wine; whether it is the same clock as the QPC time domain on Windows is not checked. |
| Sleeping until a show time | `tools/afrtest/src/main.cpp` (pacer sleep, `nanosleep`) | sub-millisecond sleeps | Default Windows timers are 1-15.6 ms coarse: a high-resolution waitable timer (`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`) plus the existing final spin (`--spin-us`). On a real swapchain the present mode paces instead. |
| Runners and guard | `tools/afrtest/run_*.sh`, `tools/bench`, the GPU guard | bash, sysfs, `nvidia-smi` | Linux tools; a Windows test setup needs its own (out of scope here). |
| App | `tools/app` | PySide6, sysfs, gamescope, Wine/Proton launch | Linux app; on Windows the game runs natively, so most of the launcher does not apply. |

Portable already: everything under `core/afr` and `core/metrics` except the
ring, the frame CSV and summary formats, and the Python readers (standard
library only; the ring reader uses `mmap`, which Python also has on Windows,
but the ring writer does not exist there yet).
