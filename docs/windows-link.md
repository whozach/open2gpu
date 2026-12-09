# The link on Windows: what each part needs

Status: design note plus the parts that can be built and tested without
Windows and without a GPU. Nothing here has run on Windows itself or on a
GPU. Tests ran on Linux and, for the Windows build, under Wine (CPU only,
graphics DLLs disabled, no Vulkan driver); see [portability.md](portability.md)
for the rest of the core.

The link is the code under `core/link/`: `paired_alloc` (memory mirrored on
both GPUs), `frame_link` (a finished frame from GPU1 to GPU0 through pinned
host memory) and `gpu_monitor` (NVML and link state), plus `link_health`
(new: a GPU's link before and after a run, against the stop rule).

## Summary

| Part | Linux today | Windows needs | State |
|---|---|---|---|
| Pinned host memory (`frame_link`'s ring, `paired_alloc`'s host heap) | `mmap(MAP_ANONYMOUS \| MAP_POPULATE)`, imported with `VK_EXT_external_memory_host` | `VirtualAlloc`, every page touched; `VirtualLock` only if a driver wants it, after raising the working-set minimum | **done**: `core/platform/host_memory.h`; both users switched. Tested on Linux and under Wine |
| Hand-off between the GPUs (`frame_link`) | sync_fd: the copy-out's semaphore exported, imported on GPU0, GPU0 waits on the GPU | no GPU-side hand-off between two different GPUs is allowed by the spec (below); the CPU-wait worker instead | **already there**: `SyncMode::CpuWait`, chosen by itself where sync_fd is missing |
| Hand-offs in the layer (`layer/`) | sync_fd for every cross-GPU wait of the game's submits, and for the link | the same limit: a CPU wait per cross-GPU dependency | **seam built, Windows side a stub**: `layer/src/sem_handoff.h` keeps routing off on Windows; the CPU-wait path is design only (below) |
| NVML (`gpu_monitor`) | `dlopen("libnvidia-ml.so.1")` | `nvml.dll`: the system folder (current drivers), then the NVSMI folder of older ones; never the current or program folder | **done**: `core/platform/dynlib.h`, `defaultNvmlLibraries()`. Tested against a fake NVML DLL under Wine |
| Link generation and width | sysfs: `current_link_*` of the port above the GPU, `max_link_*` of the GPU capped by the port's | NVML: `nvmlDeviceGetCurrPcieLinkGeneration/Width`, `...MaxPcieLink...` | **done**: `Nvml::link()`; `GpuMonitor` uses it where sysfs has no answer |
| PCIe error counters (AER), the stop rule | sysfs `aer_dev_*` of the GPU and of the port above it | no user-mode AER source; replacements below | **partly done**: `link_health` (sysfs on Linux, NVML replay counter on Windows); event log reading is design only |
| Run guard (pre/post checks, journal) | bash, sysfs, `journalctl`, `nvidia-smi` | its own tool (the C++ part is `link_health`; the event log through `EvtQuery`) | design only |
| Two-GPU test program (`o2g_link_test`) | `mlock`, `/proc` | `VirtualLock`, `GetProcessMemoryInfo` | not ported (GPU tests) |

## Pinned host memory

`allocHostMemory(bytes, lock)` returns zeroed, committed, read-write memory
of whole pages:

- Linux: `mmap(MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE)`; `lock` adds
  `mlock` (limited by `RLIMIT_MEMLOCK`; the GPU import does not need it:
  imports of 4 GiB into both GPUs worked with an 8 MiB limit).
- Windows: `VirtualAlloc(MEM_COMMIT | MEM_RESERVE)`, then one write per page
  so the pages are backed before the import, as `MAP_POPULATE` does. `lock`
  raises the working-set minimum and maximum by the block and calls
  `VirtualLock` (it can only pin what fits into the minimum); `free` undoes
  both.
- Address alignment: the page size on Linux, the allocation granularity
  (64 KiB) on Windows. The ring and the heap round their size up to the
  import alignment (`minImportedHostPointerAlignment`, at least 4096), so an
  alignment up to 64 KiB needs no padding on Windows.
- A failed lock leaves the block usable and says why; nothing locks by
  default (as today on Linux).

To check on a Windows driver: that `VK_EXT_external_memory_host` is offered
and its `minImportedHostPointerAlignment`; whether a large import needs the
working set raised (then `frame_link` would pass `lock = true`).

## The hand-off between two GPUs

On Linux the copy-out's binary semaphore is exported as a sync_fd and
imported into GPU0; GPU0's copy-in waits on the GPU. The Vulkan spec's table
"External Semaphore Handle Types Compatibility" allows sync_fd between any
two devices, but requires the **same `driverUUID` and `deviceUUID`** for every
handle type Windows has (`OPAQUE_WIN32`, `OPAQUE_WIN32_KMT`, `D3D12_FENCE`).
Two physical GPUs have different `deviceUUID`s, so sharing a semaphore by
handle between them is outside the spec on Windows (earlier notes listed
`OPAQUE_WIN32` as an option; it is not one). What stays:

- **CPU wait** (`SyncMode::CpuWait`, in `frame_link` today): a worker thread
  waits for the copy-out's timeline value on GPU1 (in 100 ms slices, so a
  shutdown can stop it) and then submits the copy-in on GPU0. No export, no
  import. `frame_link` picks it by itself when sync_fd is missing
  (`syncFdSupported()` is false on Windows). Cost: one thread wake-up per
  frame; the Wine runs of the DXVK fork in this mode measured about 0.1 ms of
  application-thread time per GPU1 frame (not a Windows measurement).
- A GPU-side wait on a value in host memory would need an extension neither
  GPU offers for this; not pursued.

**The layer** (`layer/`) uses sync_fd for more than the link: every
cross-GPU dependency of the game's submits (a frame on GPU1 that waits for
GPU0's work and the way back) is a sync_fd hand-off, and the layer refuses
the link's CPU-wait mode because that worker would submit to the order queue
outside the layer's submit lock. On Windows the layer would need:

1. a host wait per cross-GPU dependency (the layer already has the host-wait
   path for a failed hand-off: wait the source timeline, then submit), done
   on a worker that takes the layer's submit lock before it submits, so the
   strict app order holds;
2. the link's CPU-wait worker under the same lock (a callback into the
   layer, or the layer drives the copy-in itself).

Both cost a thread wake-up per crossing and add latency; neither is built.

What is built is the seam: `layer/src/sem_handoff.h` holds the hand-off per
platform (`kHandoffBackend`: `SyncFd` on Linux, `Win32` on Windows). The
layer asks it which extension the twin requests, which handle type its
hand-off semaphores are exported with, whether the two GPUs can hand off at
all (`handoffBlocker`), and to do a hand-off (`handOff`). The Windows backend
is a stub: `handoffBlocker` always answers "no GPU-side hand-off between two
GPUs on Windows (every Win32 semaphore handle type needs the same deviceUUID
on both sides; the Windows hand-off is a stub)", so a Windows build of the
layer stays off and the game runs on GPU0 as without it, and `handOff` calls
nothing. `handoff_test_sync_fd` and `handoff_test_win32` test both backends'
answers and the sync_fd hand-off's calls on stand-in commands;
`layer_steps_win32_handoff_test` runs the layer built with the Windows choice
(`O2G_LAYER_HANDOFF_FORCE_WIN32`, test only) on the fake loader and driver:
routing off with that note, the game's submissions byte for byte as with no
layer, no semaphore fd command called. `tools/ci/win-layer-check.sh` links the
Windows DLL. The CPU-wait backend (points 1 and 2) would replace the stub.
Native Windows games use D3D, not Vulkan, so the layer only reaches Vulkan
games there; the DXVK path runs under Wine on Linux and keeps sync_fd.

## GPU monitor and NVML

- `Nvml::load(candidates)` tries each library in turn. Default:
  `libnvidia-ml.so.1` on Linux; on Windows `nvml.dll` from the system folder
  (`LoadLibraryExW` with `LOAD_LIBRARY_SEARCH_SYSTEM32`, so a planted DLL in
  the current or program folder is not loaded), then
  `%ProgramW6432%\NVIDIA Corporation\NVSMI\nvml.dll` (older drivers). A
  candidate with a folder loads that file (tests use this for the fake).
- The functions are the same on both systems. New:
  `link()` (current and maximum generation and width) and `replayCounter()`.
- `Nvml::calls()` counts every NVML function called for a GPU, handle
  lookups included. NVML queries go to the GPU's firmware, and a stalled
  firmware call is a suspect of the GPU1 hang, so this count is what a run
  should report (see [link-aer-risks.md](link-aer-risks.md)).
- `GpuMonitor::start()` takes the library list too (`MonitorOptions`); on
  Windows the link generation comes from NVML (sysfs has no answer there),
  so only for a GPU given an NVML interval: by default no NVML call is made.

To check on a Windows driver: where `nvml.dll` is on the installed driver;
which queries GeForce cards answer there (NVML answers some queries with
NOT_SUPPORTED on GeForce; the replay counter is the one that matters here).

## What replaces the AER checks on Windows

On Linux the guard reads the AER counters of each GPU and of the PCIe port
above it (sysfs `aer_dev_correctable`, `aer_dev_nonfatal`, `aer_dev_fatal`)
and the kernel journal (Xid lines, AER blocks). Windows offers no user-mode
read of the AER registers. In order of what can be built:

1. **NVML PCIe replay counter** (`nvmlDeviceGetPcieReplayCounter`): the
   number of times the GPU's link layer had to resend, i.e. the link errors
   the GPU's end corrected. It stands in for the correctable counter of the
   GPU. **Built**: `NvmlHealth` reads it with the link state;
   `stopReasons()` treats a rise of more than 10 like more than 10
   correctable AER errors. It reads each GPU at most once per interval
   (default 5 s in the tools that adopt it) and returns the previous reading
   in between.
2. **The System event log**: WHEA-Logger events for PCIe errors (a corrected
   one is logged as an event; an uncorrectable one usually ends in a bug
   check and is logged after the restart) and the display driver's events
   (the Windows counterpart of Xid lines, and the timeout-and-recovery event
   when Windows resets a GPU). A normal user can read the System log
   (`EvtQuery`, or `wevtutil` / `Get-WinEvent` from a script). **Design
   only**; the event IDs and sources must be confirmed on a Windows machine
   before a guard relies on them.
3. **NVML Xid events** (`nvmlDeviceRegisterEvents` with the critical Xid
   event type, waited on an event set): reports Xids to a running program.
   It keeps an NVML session on GPU1 open, which the after-reboot order adds
   only step by step; design only.

Not covered on Windows: **the port above the GPU**. All corrected errors
seen on this machine so far were logged on the chipset port above GPU1, not
on the GPU. NVML sees only the GPU's end of the link; the port's errors
reach user mode only as WHEA events (item 2). Until that is built, a Windows
run's stop rule is: GPU gone (no NVML handle, NVML failing), the replay
counter up by more than 10, or any display-driver reset.

Windows also resets a GPU whose work runs longer than about 2 s (timeout
detection and recovery). The link's copies take milliseconds; a GPU reset
shows up in our process as a lost device, which the link and the layer
already handle (`frame_link`'s drain fails and abandons its objects; the
layer goes to its "lost" state).

## The abstraction (`core/link/link_health.h`)

```cpp
struct LinkHealth { bool present; LinkState link; AerCounts device, upstream; int64_t replays; ... };
class HealthSource { virtual bool read(const std::string& pci, LinkHealth&) = 0; };
SysfsHealth  // Linux: link state, AER of the GPU and of the port above (plain file reads)
NvmlHealth   // NVML: link state and replay counter, one read per GPU per interval at most
makeHealthSource(nvml, interval)        // sysfs on Linux, NVML on Windows
stopReasons(before, after, limit = 10)  // the stop rule on two readings
```

`stopReasons` says stop when the GPU is gone, any non-fatal or fatal AER
counter rose, or the correctable counters or the replay counter rose by more
than the limit; a smaller rise, a narrower link than before, a counter that
went down (a reboot in between) or one that could not be read are notes.

## Tests (no GPU)

- `o2g_link_health_unit` (ctest, 70 checks on Linux; 57 under Wine without
  the sysfs part): AER file parsing; the stop rule (each counter, the limit
  itself, gone, narrower link, counters going down, replays); `SysfsHealth`
  on a fake `/sys` tree (bus link to the device folder inside its port's
  folder; the card's Gen5 x16 capped by a Gen4 x4 slot; an error on the
  port; the GPU disappearing); `DynamicLibrary` (missing libraries, the first
  that loads, missing symbols); `Nvml` against `tests/fake_nvml.cpp` (a
  library exporting the NVML functions, answering for made-up devices and
  counting calls): a failing init, every query, the call count equal to what
  the fake saw; `NvmlHealth`'s interval (100 reads in one interval are one
  NVML read); `GpuMonitor` with the link state from NVML. The test only ever
  loads the fake, never the system's NVML, and uses PCI addresses in a
  domain no machine here has.
- `o2g_platform_tests`: host memory (sizes rounded to pages, alignment,
  zeroed, writable to the last byte, the lock held or explained, 16 blocks
  freed out of order). Under Wine: page 4096, alignment 65536, the 64 KiB
  lock held.
- `tools/ci/win-cross-check.sh`: builds `gpu_monitor`, `link_health`, the
  fake NVML DLL and the health test for Windows and runs it under Wine;
  syntax-checks `frame_link`, `paired_alloc`, `link_device`, `present` and
  `teardown` against the Vulkan headers.

## To check on Windows (needs a Windows machine with the two GPUs)

1. `VK_EXT_external_memory_host` on the NVIDIA Windows driver, its
   alignment, and an import of a ring of 3 frames on both GPUs.
2. `frame_link` in CPU-wait mode between the two GPUs: the copy-in after the
   copy-out, the latency per crossing.
3. Where `nvml.dll` is; whether GeForce answers the replay counter and the
   link generation.
4. The event log's sources and IDs for corrected PCIe errors and display
   driver resets, read by a normal user.
