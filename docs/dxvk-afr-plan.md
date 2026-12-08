# DXVK AFR plan: smallest change that runs frame N on GPU N%2 (W4)

> This describes code in a fork that is not published yet.

Base: DXVK v3.2 (fork branch `o2g/main`, local). Code references: `docs/dxvk-map.md` (section numbers below point there).
Link facts used here: the link builder's P0 results (`docs/P0-RESULTS.md` on branch `p0`): one host buffer imported into both GPUs works both ways and is coherent; GPU1 copy-out of a 1440p RGBA8 frame takes 2.06 ms (7.15 GB/s, Gen4 x4), GPU0 copy-in 0.5 ms; cross-GPU sync costs 0.02–0.06 ms (CPU timeline wait or sync_fd); same buffer address on both GPUs works with capture/replay; opaque-fd VRAM import silently returns wrong data (never use).
Status (P2 round 2): step A done; step B's correctness gate done **with a different design than section 2 describes**: a D3D11-level broadcast tee instead of DxvkContext-level mirrors. Step D (AFR routing) done in the tee (W9); step E done with a D3D11-level transport, the Vulkan link is the next step (W10). See section 7. Step C is optional for the tee; step F not started.

## 1. The idea in one paragraph

Keep DXVK's D3D11 front end and command stream exactly as they are, and run the stream on **two DxvkContexts, one per GPU**. Every D3D11 resource gets a **mirror**: the same DxvkBuffer/DxvkImage/view/sampler created on both devices, linked to each other. The second context swaps each object for its mirror when it executes a command. **State and upload commands run on both GPUs; "action" commands (draw, dispatch, clear, GPU-to-GPU copy, resolve, mip generation, queries) run only on the GPU that owns the current frame** (`frame % 2`). All memory the CPU writes directly (Map pointers, dynamic and staging buffers) is allocated **once in host RAM and imported into both GPUs**, so CPU writes reach both without any copy. At present, a frame rendered on GPU1 is copied through a shared host buffer to GPU0, which presents it.

Why this is the smallest change: the hundreds of `EmitCs` lambdas in the D3D11 layer stay untouched (map 4); per-device details that break naive replay (buffer device addresses, descriptor bytes, sampler indices, pipelines, layouts; map 7, risks 5/6/13) disappear because each GPU records its own Vulkan commands from its own objects. The D3D11 layer only changes where it writes memory from the app thread (map 3) and where it waits for the GPU.

## 2. Changes, in build order (each step is testable on its own)

### Step A: two devices, no behaviour change
- `d3d11/d3d11_main.cpp:69` `D3D11InternalCreateDevice`: when `O2G_AFR=1`, also call `createDevice()` on the second adapter (pick by `DXVK_FILTER_DEVICE_UUID`-style UUID, since both cards have the same name). Keep it in a new `O2gDeviceGroup` held next to `D3D11DXGIDevice::m_dxvkDevice` (map 1).
- DXGI: in AFR mode enumerate only the primary adapter to the game, so it never tries its own multi-adapter tricks.
- Turn off what assumes one device: `dxvk.enableMemoryDefrag=False` (risk 14), interop/NVX/CUDA/shared-handle paths return "not supported" (risk 15), sparse/tiled resources report tier 0.
- Test: d3d11smoke and a game still run, GPU1 idle, same frame hash.

### Step B: mirrored objects
- `DxvkDevice::createBuffer/createImage/createSampler` (`dxvk_device.cpp:223/230/237`), `DxvkImage::createView`, `DxvkBuffer::createView`, shader/pipeline objects: in AFR mode create the twin on device 1 and store `m_mirror` (a raw link plus an `Rc` owned by the primary).
- Device 1's `DxvkContext` gets `m_deviceIndex = 1` and resolves every object argument to `obj->mirror()` at its public entry points (`dxvk_context.h`, about 100 functions; mechanical). Resolve views by version (`m_version` bumps on rename, map 2).
- Discard/rename (`DiscardSlice`, `invalidateBuffer`, `invalidateImage`): allocate the mirror's slice at the same time; both contexts apply the rename when they execute the command.
- Use tracking: `isInUse`/`WaitForResource`/`waitForResource` (map 4, risk 8) must check the object **and** its mirror.
- Test: still one GPU executing; mirrors exist; VRAM on GPU1 grows like GPU0.

### Step C: shared host memory for everything the CPU writes
- New memory path in `DxvkMemoryAllocator` (`dxvk_memory.cpp:978` `createBufferResource`): for HOST_VISIBLE, non-render-target buffers in AFR mode, allocate chunks with `mmap`, import them into **both** devices (VK_EXT_external_memory_host, as `core/link` `allocHostRegion` + `importHost` do), and return a pair of slices that share one CPU pointer. Covers: dynamic buffers, staging buffers, `DxvkStagingBuffer` ring, initializer staging, Map READ staging (map 3 list items 1, 4, 5, 6).
- DEFAULT constant buffers: drop HOST_VISIBLE in AFR mode (`d3d11_buffer.cpp:337`), so `UpdateSubresource` goes through the CS path (`UpdateBuffer`, inline `updateBuffer` or staging copy) and is broadcast (risk 2).
- DIRECT-mapped (linear host-visible) textures: set `d3d11.disableDirectImageMapping=True` in AFR mode so they use staging + GPU copy at Unmap (CS-side, broadcast).
- Host-visible device memory (ReBAR) is no longer used for these buffers, so GPU reads of dynamic data go over PCIe. Measure it (on GPU1 that is the x4 link).
- Test ("broadcast mode"): run **every** command on both contexts (actions too), present from GPU0 only, read back GPU1's back buffer and compare hashes with GPU0 for every frame. 2x work, no speed-up, but it proves the mirrors and uploads are right. This is the most important correctness gate.

### Step D: AFR routing
- The frame boundary is `DxvkContext::endFrame` (called in the present lambda, `d3d11_swapchain.cpp:526`), so both contexts count frames identically. `owner = frame % 2` (the core builder's `FrameRouter::deviceFor`).
- The non-owner context skips actions: `draw*`, `dispatch*`, `clear*`, GPU-to-GPU `copy*`/`resolve*`/`blit*`/`generateMipmaps`, query begin/end/timestamps, `updatePageTable`. It still executes binds, uploads from shared host memory (`copyBuffer`/`copyBufferToImage` whose source is shared host memory), `initBuffer`/`initImage`, renames and `signal`s. Before the first present (loading) and for N warm-up frames, everything runs on both (broadcast).
- CS execution: the first version runs each chunk on context 0 then context 1 in the one `dxvk-cs` thread (DxvkCsChunk flag changed from SingleUse to multi-use, `dxvk_cs.cpp:20`; audit lambdas that move out of captures). Later: one CS thread per device.
- Queries: `D3D11Query` keeps one DxvkQuery per device and reads the one whose device ran the last `End` (risk 9). Timestamps stay within one GPU.
- Readback: staging resources live in shared host memory, so the owner GPU's copy lands where the app reads; `WaitForResource` checks both devices.
- Test: synthetic D3D11 scene (d3d11smoke with a swap chain), both GPUs busy, frame hash per frame equals a 1-GPU run.

### Step E: present frames from GPU1 on GPU0
- In the present lambda (`d3d11_swapchain.cpp:526`) on device 1 for frames it owns: copy the back buffer to a shared host buffer on GPU1's **copy queue** and signal a timeline/sync_fd (the link builder's `core/link`).
- On device 0 for that frame: wait (GPU-side, sync_fd import, P0 M5) and copy into its mirror back buffer, then the normal blitter + `presentImage`.
- Problem to solve: device 0 presents on its graphics queue (`dxvk_presenter.cpp:292`); if the frame-N present waits for GPU1 on the same queue, GPU0's frame N+1 rendering queues behind it and AFR serialises. Options: copy-in + blit + present on a second graphics queue of GPU0, or submit frame N+1 rendering first. (Question 3.)
- Pacing: call the core builder's pacer (`core::makeShowPacer`, setting `pacer` / `O2G_PACER`, default `tick`; `ema` = `FramePacer`, opt-in) with `schedule(gpu, readyNs)` before `vkQueuePresentKHR` (submit thread, `dxvk_queue.cpp:159`); frame-latency signal (`SyncFrameLatency`, `d3d11_swapchain.cpp:713`) must allow at least 2 frames in flight.

### Step F: inter-frame dependencies (needed for any game with temporal effects)
- Per device and per resource keep `validOn` (bitmask) and the last writing frame. Hook `DxvkCommandList::track` / `DxvkPagedResource::trackId` (`dxvk_cmdlist.h:348`, the write bit), plus render-pass load ops (`renderPassBindFramebuffer`, `dxvk_context.cpp:6551`) to see full overwrites (clear, DONT_CARE, discard).
- Version 1: **detect and log only**: "GPU1 read resource R (size, format, bind flags) that only GPU0 has valid". This tells us per title whether AFR is safe, which is what SLI profiles did by hand.
- Version 2: copy R from the valid GPU through shared host memory before the read (stall cost = size / 7 GB/s on GPU1's link), or mark R "broadcast" so its writers run on both GPUs.

## 3. What is mirrored and what is per device

| Object | AFR handling |
|---|---|
| Buffers/images in VRAM (DEFAULT, IMMUTABLE, render targets, depth, UAVs) | Mirrored: one per GPU, same contents kept by broadcast uploads; GPU-written contents are per GPU (step F) |
| Dynamic, staging, constant-buffer upload memory, Map pointers | **One copy in host RAM, imported into both** (step C) |
| Views, samplers, shaders, pipelines, descriptor heaps, sampler indices, BDA values | Per device; each GPU builds its own from its own objects (no address sharing needed for D3D11) |
| Swap chain, presenter, blitter, HUD | GPU0 only; GPU1 has a back-buffer mirror plus the copy-out path |
| Queries / events | Per device, read from the device that ran them |
| Fences: submission IDs, staging fence, frame-latency signal, `ID3D11Fence` | Must cover both devices (wait for both, or for the owner) (risk 7) |
| Process singletons (instance, shader IR cache) | Shared |

## 4. Where history and temporal data break (and what each needs)

| Pattern | Example | What breaks with plain AFR | Fix |
|---|---|---|---|
| Temporal AA / upscaler history | TAA, FSR2, DLSS (via NVAPI) | Frame N+1 on GPU1 reads history that GPU0 wrote | Copy history each frame (1440p FP16 = 29.5 MB, ~4 ms on GPU1's link) or refuse AFR |
| Eye adaptation / auto exposure | 1x1 luminance texture | Brightness flicker between GPUs | Copy (tiny) |
| Persistent render targets not cleared each frame | Reflection probes, impostors, cached shadow maps, decals | Stale or missing on the other GPU | Step F detect; copy on change |
| GPU particle / simulation state | UAV buffers updated every frame | Each GPU simulates every other frame: wrong motion | Broadcast the writing dispatches or refuse AFR |
| Append/consume and stream-out counters | Particle counts, SO geometry | Diverging counters | Broadcast writers |
| Occlusion queries used next frame / predication | Culling | Result from the other GPU arrives later; per-GPU results | Read from owner; accept one extra frame of lag |
| CPU readback of GPU results | Picking, GPU-driven LOD, screenshots | Data comes from whichever GPU ran it | Shared staging + wait on the right device (step D) |
| One-time GPU generation inside a frame | `GenerateMips` at runtime, render-to-texture at level load mid-game | Only one GPU has it | Step F; broadcast during loading screens |

Tier-1 benchmarks without temporal effects (Unigine Heaven/Valley, our own scene) should need only steps A–E.

## 5. Risks specific to this plan

1. Shared host memory for dynamic/constant data moves GPU reads from VRAM/ReBAR to system RAM over PCIe; on GPU1 that is Gen4 x4 shared with the frame copies. Could cost more than expected in draw-heavy games. Measure in step C.
2. Running every state command twice doubles CS-thread CPU time; CPU-bound games get slower. Two CS threads later.
3. VRAM: everything mirrored, so usable VRAM is one card's. Today's tests are capped at 1 GB per GPU because of the LLM server.
4. GPU0 also drives the desktop (70–98 % busy in the P0 and performance runs), so GPU0 is the slow side of every AFR pair. Even AFR then waits on GPU0.
5. GPU1's link drops to Gen2 in ~200 ms windows under light load (P0): frame copies take 8.1 ms instead of 2.06 ms there. Visible stutter unless the pacer or a keep-alive handles it.
6. DXVK upstream moves fast (descriptor heap code is new in 3.x); keep the fork's diff small and in few files so rebasing stays cheap.

## 6. Open questions

For the link builder (core/link):
1. Can `core/link` give DXVK an allocator for **paired imports**: one mmap'd chunk imported into two VkDevices, sub-allocated, with lifetime tracked on both? DXVK has its own Vulkan loader (`vk::DeviceFn`), so the API should take raw `VkDevice` + function pointers.
2. Does the NVIDIA host-pointer import count against `RLIMIT_MEMLOCK` (`ulimit -l` is 8 MiB here)? P0 imported ≥ 30 MB, so probably not; please confirm, because dynamic-buffer pools would be tens to hundreds of MB.
3. Present path on GPU0: can the copy-in + blit + present for a GPU1 frame run on a second GPU0 queue so GPU0's next frame does not queue behind the wait? Which queue families support present on GPU0?
4. Is there a way to keep GPU1's link at Gen4 between copies (the Gen2 windows), without system changes?

For the core builder (core/afr):
5. `FramePacer::schedule` is meant to be called where? DXVK presents on its `dxvk-submit` thread; sleeping there blocks other submissions. Would the pacer run its own present thread, or should DXVK delay the present differently?
6. With GPU0 slower (desktop load), should the router support uneven splits (e.g. GPU1 takes 2 of 3 frames) or is the pacer enough?
7. Licensing/build glue: `core/` is MIT + CMake, DXVK is zlib + meson. Plan: build the few core files as a meson static library inside the fork with their MIT headers kept (both licences permissive; to be confirmed).

For the project:
8. First P2 target: our own `tools/d3d11smoke` extended with a swap chain inside headless gamescope (fully under our control, exact hashes), then Unigine Heaven D3D11 (Windows build; see `docs/dxvk-test-titles.md`).

## 7. As built: step A, the broadcast gate (P2 round 1, W6–W8) and AFR routing (round 2, W9)

**Repeat the checks** (fork at `$HOME/Projects/dxvk-o2g`, branch `o2g/afr`; `<proton>` = the Proton Experimental folder, `<prefix>` = a private Wine prefix made once with `wineboot -i` as in `docs/dxvk-build.md` section 6):
```sh
cd "$HOME/Projects/dxvk-o2g" && git switch o2g/afr
PATH="$HOME/Projects/toolchains/llvm-mingw-20261202/bin:$PATH" nice -n 19 ninja -C build.win64 -j 12 install
cd <this repo>/tools/d3d11smoke            # needs bin/d3d11smoke.exe: ./build.sh win64
export WINE="<proton>/files/bin/wine" WINEPREFIX=<prefix> \
       DXVK_DLLS="$HOME/Projects/dxvk-o2g/out/win64/bin" OUT_DIR=/tmp/o2g-check
./afr-check.sh broadcast 300 64 1280x720   # W7: GPU0 = GPU1 = expected, 300/300
./afr-check.sh afr 300 64 1280x720         # W9: owner's image = expected, 150 frames per GPU
./afr-check.sh afr 300 64 1280x720 -- O2G_SPLIT=2:3
CHECK_COLUMN=gpu0 ./afr-check.sh afr 300 64 1280x720   # W10: what GPU0 presents = expected, every frame
```
Each run prints the smoke result (`PASS`, exit 0), the fork's `O2G:` log lines and `check-hashes: PASS column=... frames=300 ... mismatches=0`. Files land in `$OUT_DIR/<mode>/` (`verify.csv`, `expected.csv`, `frames.csv`, DXVK logs). gamescope may print a segfault while shutting down; the `d3d11smoke exit=0` line is the result.

Fork branch `o2g/afr` (local). All changes are behind `O2G_AFR`; unset means upstream behaviour.

| `O2G_AFR` | What happens |
|---|---|
| unset / `0` | Upstream DXVK |
| `1` / `device` | Step A: a second `DxvkDevice` is created on the other GPU next to the first and kept idle |
| `broadcast` | Broadcast gate: a complete second D3D11 device on GPU1 repeats every call; GPU0 presents |
| `afr` | Step D: like broadcast, but action calls run only on the GPU that owns the frame (below) |

Other variables: `O2G_GPU1` (PCI address of the second GPU; default = first other GPU of the same vendor in PCI order; never picked by name, both cards have the same name), `O2G_VERIFY_CSV` (hash both back buffers at every present: `frame,owner,hash_gpu0,hash_gpu1,hash_owner,match`), `O2G_FRAMES_CSV` (one row per present in the [metrics.md](metrics.md) format; `gpu` = the frame's owner), `O2G_SPLIT=a:b` (afr: frames per GPU in each round, default `1:1`, spread like `core::FrameRouter`), `O2G_WARMUP=N` (afr: the first N frames run everything on both GPUs, default 1), `O2G_CLOCK_OFFSET_NS` (Windows build under Wine only, see below).

### Why the tee instead of mirrors inside DxvkContext

Section 2's step B mirrors DXVK's own objects and runs the CS stream on two `DxvkContext`s. That needs every DXVK object constructor and ~100 context entry points changed, plus multi-use CS chunks, before anything can be tested. The tee does the same job one layer up, with far less code:

- `d3d11_main.cpp` creates a **shadow** `D3D11DXGIDevice` on GPU1 (its own `DxvkDevice`, CS thread, allocator, pipelines) next to the app's device on GPU0.
- Every app-visible object created on the primary device gets a **twin** on the shadow device. The link is two private-data entries on the primary object (a raw pointer and an owning reference), so no DXVK class layout changes.
- Every immediate-context call (71 methods) is repeated on the shadow context with each object argument swapped for its twin (`O2G_FORWARD`). A thread-local depth counter repeats only the outermost API call, not calls DXVK makes into itself.
- Map/Unmap: the CPU writes go to GPU0's mapping; at Unmap the bytes are copied into the twin's own mapping (WRITE_DISCARD on the twin, row by row for textures).
- Present: the swap chain's back buffer gets a twin on first use. `onPresent` flushes the shadow context; with `O2G_VERIFY_CSV` it reads both back buffers back and writes `frame,hash_gpu0,hash_gpu1,match`.
- Calls the tee cannot repeat (deferred contexts, `ID3D11Fence`, tiled resources, shared handles, Vulkan interop, `CreateCounter`, `SwapDeviceContextState`) are counted and logged once each as `unmirrored`. See `docs/dxvk-unmirrored.md`.

What this gives up: the CPU cost of every call is paid twice on the app thread (section 5 risk 2, measured below), and GPU1 cannot use GPU0's memory directly. For step C/D this design still fits: AFR becomes "skip action calls on the device that does not own the frame", decided in the same forwarding lines. Step C (shared host memory) is optional for the tee because it copies Map data explicitly.

### Results (d3d11smoke, Proton 11 Wine + fork DLLs, headless gamescope, 2026-12-05)

| Check | Result |
|---|---|
| W6 offscreen 1280x720, 300 frames: hash env off vs `O2G_AFR=1` (Wine and native) | identical, `rgb 6a9b123638951183`, `rgba 77ec386f8a620b83`, PASS |
| W6 second device | log names GPU0 and GPU1 by PCI address; GPU1 VRAM up to +51 MiB while it exists, GPU1 otherwise idle |
| W7 broadcast, swap chain, 300 frames, 64 loops | 300/300 frames: GPU0 hash = GPU1 hash = CPU-computed expected hash; 0 unmirrored calls |
| W7 broadcast, swap chain, 120 frames, 2048 loops (0.66 ms GPU per frame) | 120/120 frames equal and as expected; 0 unmirrored calls |
| W8 frame CSV | 300 rows `frame,present_ns,gpu`, frames 0..299, intervals strictly increasing, last row 60–100 ms before the file was closed (so the clock is CLOCK_MONOTONIC, not RAW) |
| Broadcast CPU overhead (swap chain, 2000 frames, no verify, 2 runs each) | 2304 fps off vs 2167 fps broadcast: about 6 % (~27 µs per frame for ~12 calls); idle second device: no change (2350 fps) |

Clock note: Wine's `QueryPerformanceCounter` is Linux `CLOCK_MONOTONIC_RAW` (10 MHz), and a PE DLL cannot read `CLOCK_MONOTONIC`. `run-wine.sh` passes `O2G_CLOCK_OFFSET_NS = MONOTONIC - MONOTONIC_RAW` (about 375 ms on this PC) and the fork adds it. The native build reads `CLOCK_MONOTONIC` directly.

Not checked yet: a real game; MSAA, UAVs, compute, deferred contexts in the smoke test; vsync/FIFO pacing (headless gamescope presents immediately); `O2G_GPU1` override with another value; GPU0 as the second GPU.

### Step D in the tee: AFR routing (W9)

Owner of frame f = `deviceFor(f)` of a smooth weighted round robin over `O2G_SPLIT` (the same algorithm as `core::FrameRouter`; 1:1 gives 0,1,0,1…). The frame boundary is `Present`: the tee's present hook closes frame f and opens f+1. Frames before `O2G_WARMUP` run every call on both GPUs (loading uploads, `GenerateMips` at load) and are owned by GPU0.

| Call | Runs on |
|---|---|
| `Draw*`, `Dispatch*`, `Clear*View`, `ClearView`, `GenerateMips`, `ResolveSubresource`, `CopyStructureCount` | owner only |
| `CopyResource`, `CopySubresourceRegion(1)` from a GPU-writable source (bind flags RT, DS, UAV or SO) | owner only |
| the same copies from CPU-filled sources (STAGING, DYNAMIC, IMMUTABLE, DEFAULT without those flags) | both (resource update) |
| `Begin`/`End` of timestamp, occlusion, statistics, stream-out queries | owner only; `GetData` reads the device that ran `End` |
| `Begin`/`End` of event and timestamp-disjoint queries | both; `GetData` = done when both are done (disjoint flag ORed) |
| state, binds, `UpdateSubresource*`, `Map`/`Unmap` (bytes copied at Unmap), `Discard*`, `ClearState`, `Flush` | both |
| `Map(READ)` of a STAGING resource whose last copy ran only on GPU1 | GPU0's mapping gets GPU1's bytes (tee maps the twin, waits, copies) |

How it is wired: action methods use `O2G_ROUTE(isAction, note, call)` instead of `O2G_FORWARD`: it repeats the call on the shadow context if GPU1 runs it and returns early on the primary if GPU0 does not. GPU0 still presents every frame; until step E, an odd frame on GPU0's screen is the previous even frame (GPU1's image never crosses).

Results (d3d11smoke, swap chain, Proton 11 Wine + fork `0e5de21b`, headless gamescope, 1280x720, 2026-12-05; another test was using both GPUs at the same time, so the wall rates are not clean and are dominated by the per-frame verify readback):

| Run | Result |
|---|---|
| broadcast, 300 frames, 64 loops (regression) | PASS: 300/300 GPU0 = GPU1 = expected; 0 unmirrored |
| afr 1:1, 300 frames, 64 loops | PASS: 300/300 owner hash = expected; owners 150/150; `frames.csv` `gpu` column 0,1,0,1…; the app's own last-frame readback (`CopyResource` on GPU1 + `Map(READ)`) PASS through 1 staging pull |
| same run: non-owner image | 299/299 frames: the non-owner's back buffer equals the expected hash of the previous frame, so the non-owner really skipped clear and draw |
| afr 2:3, 300 frames | PASS 300/300; owners GPU0 121, GPU1 179 (frame 0 is warm-up on GPU0) |
| afr 1:1, 120 frames, 2048 loops (0.67 ms GPU) | PASS 120/120; 60/60; per-frame timestamps read from the owner (0.672 ms avg, same as one GPU) |

Limits of step D as built: query `Begin` and `End` must fall in the same frame (true for timestamps; an occlusion query spanning a present would read a half query); staging bookkeeping is per resource, not per subresource; `ID3D11Fence`, deferred contexts and the other round-1 unmirrored calls are still not routed.

### Step E, first version: GPU1 frames reach GPU0 through D3D11 staging (W10)

In `afr` mode (unless `O2G_CROSS=0`), the present hook of a frame owned by GPU1 does, before GPU0's present:
1. GPU1: `CopySubresourceRegion` of the back buffer's twin into a STAGING texture (host memory) on the shadow device;
2. CPU: `Map(READ)` of that staging texture, which flushes GPU1 and waits for it;
3. GPU0: `UpdateSubresource` of the app's back buffer from the mapped bytes (DXVK copies them into its own upload memory and records the upload before the present blit), then `Unmap`.

GPU0 then presents as usual, so the swap chain, the blitter and the presenter stay on GPU0 only. It uses no Vulkan below DXVK and works the same in the Windows DLL under Wine and in the native build.

Why not the link (`core/link` FrameLink) yet: the version that takes existing Vulkan handles (`o2g::link::ExternalDevice` instead of `core::Device`) was not ready during this work; it is now in main (`core/link`, test `core/link/tests/external_test.cpp`), with a check that lists everything a device lacks before it creates anything (`core/link/README.md`, "Requirements for external devices"). Its link copy queue should be a queue only the link uses: the copy-engine family has 2 queues on these cards, so DXVK can create both and leave queue 1 to the link instead of sharing DXVK's queue under a lock. And the Windows DLL runs under Wine, so two parts of FrameLink need a Windows form there: host memory from `VirtualAlloc` instead of `mmap` (whether winevulkan imports it into two devices is not tested yet), and a semaphore hand-off without `sync_fd` (the CPU-wait mode, or `VK_KHR_external_semaphore_win32`).

What DXVK's two devices need for FrameLink (DXVK 3.2, `src/dxvk/dxvk_device_info.cpp`):

| Need | DXVK 3.2 today | Change in the fork |
|---|---|---|
| `VK_EXT_external_memory_host` (host ring imported into both GPUs) | not enabled | enable on both devices when `O2G_AFR` is set (add to the extension list, optional) |
| `VK_KHR_external_semaphore_fd` (GPU-side hand-off, native build) | not enabled (DXVK enables the Win32 form for Wine) | enable for the native build; the Windows DLL uses the CPU-wait mode or `VK_KHR_external_semaphore_win32` (already enabled when present) |
| features `timelineSemaphore`, `synchronization2` | required by DXVK, always on | none |
| `hostQueryReset`; `VK_KHR_calibrated_timestamps` (link timings) | on; enabled when present | none |
| a copy queue for the link | DXVK has a dedicated transfer queue but submits its own uploads to it | pass `DxvkDevice::lockSubmission`/`unlockSubmission` as the link's `lockTransferQueue`/`unlockTransferQueue` |
| `VkImage` of the back buffer twin (GPU1) and of GPU0's back buffer, usable from the copy family | DXVK images are EXCLUSIVE to the graphics family | create the back buffer twin (and GPU0's copy target) with concurrent sharing, or add a queue-family hand-off |
| a second GPU0 graphics queue (family 0, queue 1) to present GPU1's frames without queueing behind GPU0's rendering (`docs/present-gpu0.md`) | DXVK creates one graphics queue | create 2 queues in the graphics family on GPU0 in AFR mode |

Results (d3d11smoke swap chain, Wine, headless gamescope, fork `o2g/afr` with step E; the per-frame verify readback is on):

| Run | Result |
|---|---|
| afr 1:1, 300 frames, 64 loops, 1280x720, `CHECK_COLUMN=gpu0` | PASS: 300/300 frames, **GPU0's presented back buffer = expected**, including the 150 frames GPU1 rendered; app's last-frame check PASS |
| afr 2:3, 300 frames | PASS 300/300 on GPU0; 179 frames copied from GPU1 |
| afr 1:1, 120 frames, 2048 loops, 2560x1440 | PASS 120/120 on GPU0 |

Timing (not clean): during these runs two other tests kept **both GPUs at 100 % busy**, so GPU1's time was shared. The CPU wait for GPU1's frame (flush + render + copy-out) was 9.6 ms on average at 1280x720 and 41.6 ms at 2560x1440. `UpdateSubresource` on GPU0 took 0.39–0.46 ms (1280x720) and 1.35 ms (2560x1440) of CPU time. Clean numbers: W11.

What this version costs by design, wherever it runs:
- The app thread waits in `Present` until GPU1 has finished its frame (CPU wait instead of a GPU-side wait). GPU0's frames do not wait, so the GPUs still overlap (GPU0 renders its frame while GPU1 finishes the one before), but the app cannot queue more than one GPU1 frame ahead.
- The frame crosses twice through host memory with a CPU copy in between (GPU1 → staging, CPU → DXVK upload memory, upload → GPU0). FrameLink does one host ring and GPU copies only.

### Numbers: 1 GPU vs AFR (W11)

No frame pacer in W11 or W15: both predate the fork's `O2G_PACER`, and headless presents are immediate.

**Not clean: both GPUs were shared with another program (a game under Proton, on GPU1, 1.36 GB, about 18 % load before the runs), and GPU0 drives the desktop (11–36 % load before each run).** The headline rows will be repeated on an idle pair. Headless gamescope presents immediately (no vsync), so these frame intervals show when frames were submitted, not what a display would show.

How: `tools/d3d11smoke/bench-afr.sh` (all runs through `tools/bench`, frame CSV from the fork, NVML at 10 Hz, first 2 s skipped). d3d11smoke swap chain, 2560x1440, `--loops 9340` (11.9–12.1 ms GPU per frame on one GPU, from its own timestamps), 1500 frames per run, no per-frame verify. Fork `o2g/afr` with the D3D11 staging transport.

| Run | avg FPS | 1% low | p50 ms | interval CV | runts | GPU0 / GPU1 util | vs GPU0 alone |
|---|---|---|---|---|---|---|---|
| GPU0 alone (fork, O2G off) | 67.0 | 14.9 | 13.31 | 0.78 | 378 | 97 % / 10 % | 1.00x |
| GPU1 alone (pinned) | 74.0 | 11.7 | 10.91 | 1.00 | 479 | 33 % / 89 % | 1.10x |
| **AFR, GPU1 frames copied to GPU0** (`O2G_AFR=afr`) | **59.5** | 12.5 | 18.53 | 0.95 | 698 | 66 % / 45 % | **0.89x** |
| AFR, no copy (`O2G_CROSS=0`; GPU0 shows older frames: upper bound) | 123.2 | 23.5 | 4.73 | 1.03 | 525 | 94 % / 75 % | 1.84x |
| CPU cost, empty shader: fork, O2G off | 590.1 | 67.6 | 0.86 | 1.25 | 63 | 28 % / 9 % | |
| CPU cost: AFR, no copy | 719.4 | 95.1 | 0.84 | 1.09 | 86 | 20 % / 4 % | |
| CPU cost: AFR with copy | 122.6 | 29.6 | 7.73 | 0.88 | 615 | 21 % / 16 % | |

AFR runs: 750 frames per GPU, 0 same-GPU repeats. The fork's own counters (CPU time on the app thread per GPU1 frame): AFR at 12 ms, wait for GPU1 16.5 ms average (max 50.7), `UpdateSubresource` 10.0 ms average (max 85.3); empty shader, wait 4.3 ms, copy 7.2 ms.

What the numbers say:
- **The split works; the transport is the bottleneck.** Without the copy, two GPUs give 1.84x GPU0's rate on the same 12 ms frame. With the D3D11 staging copy, AFR is 11 % slower than one GPU: per GPU1 frame the app thread waits for GPU1 to finish (no overlap left for that frame) and then spends about 10 ms copying 14.7 MB through DXVK's upload path. Even with an empty shader the copy path alone caps the rate at about 120 fps.
- **The tee's CPU cost is not visible at this call count** (about 12 calls per frame): AFR without the copy ran at 719 fps against 590 fps off (each GPU presents/renders half). Round 1 measured about 27 µs per frame for broadcast. Games with thousands of calls per frame still need measuring (unmirrored list, item 32).
- **Pacing is not judged here:** even one GPU shows an interval CV of 0.78–1.0 and hundreds of runts with the game sharing the GPUs and immediate presents.

Next for step E (recommended): replace the staging transport with the link on DXVK's own devices (the link builder's `ExternalDevice`): GPU1's copy engine writes the frame into the host ring, GPU0's copy engine reads it, and the present waits on the GPU (native build) or on a link thread (Windows build, CPU-wait mode), not on the app thread. Target: close to the no-copy row minus GPU0's copy-in (about 0.5 ms). Then step F detection (`docs/dxvk-unmirrored.md`).

### Can the link run under Wine? (W13)

**Yes.** Under Proton Experimental's Wine (winevulkan), both of the fork's DXVK devices expose everything FrameLink needs, and one host allocation imports into both GPUs. Checked with `O2G_PROBE_LINK=1` (fork, `O2G_AFR=1`; it logs the device features and imports a 4 MiB `VirtualAlloc` block into each device with `VkImportMemoryHostPointerInfoEXT`), d3d11smoke through Wine in headless gamescope, and the same probe in the native build:

| | Wine (Windows DLL) | native build |
|---|---|---|
| `VK_EXT_external_memory_host` | yes, both GPUs | yes, both GPUs |
| one host allocation imported into both GPUs | yes (memory type 2, `memoryTypeBits` 0xc) | yes |
| `timelineSemaphore`, `synchronization2`, `hostQueryReset` | yes | yes |
| `VK_KHR_external_semaphore_fd` (GPU-side hand-off) | **no** (winevulkan offers the Win32 form instead) | yes |
| `VK_KHR_calibrated_timestamps` | yes | yes |

So the Windows DLL runs the link in its CPU-wait mode: the link's own worker thread waits for GPU1's copy-out and then submits GPU0's copy-in. The app thread does not wait. W14b (pipelined staging) is not needed.

### Step E over the frame link (W14a)

The fork builds the link sources (`core/link`: `frame_link`, `link_device`, `keep_alive`, `vk/check`) as a static library with `-DO2G_LINK_NO_CORE`, so every Vulkan call goes through DXVK's own loader. `O2G_CROSS=link` is now the default in `afr` mode. `O2G_CROSS=staging` keeps the W10 path, and `O2G_CROSS=0` keeps no copy. If the link cannot start, the fork logs why and falls back to staging by itself.

What the fork changes for it:
- **Queue:** with `O2G_AFR` set (and `O2G_CROSS` not `0`/`staging`), each DXVK device also creates queue 1 of the graphics family; the link records its copies there. It is the same family as DXVK's queue 0, so DXVK's EXCLUSIVE images need no queue-family hand-off. It is a separate queue, so DXVK's submissions never take a lock or wait for the link.
- **Images:** 3 slot images per GPU (`DxvkImage`, kept in `GENERAL`, transfer use only, 3.5 MiB each at 1280x720 and 14 MiB at 2560x1440) plus the link's pinned host ring (3 slots, 10 MiB at 720p, 42 MiB at 1440p).
- **Sync:** DXVK timeline fences on both sides, plus `DxvkFence` wrappers around the link's own timelines (a new borrowed-semaphore constructor that does not destroy the semaphore).

Per frame GPU1 renders (present hook):
1. GPU1, DXVK queue 0: wait until the link has read slot k last time (GPU wait on the link's source timeline), copy the back buffer twin into slot k, then signal fence1. This goes in its own command list after GPU1's frame, so the wait never holds back GPU1's rendering.
2. Link: GPU1 queue 1 waits for fence1 and copies slot k into the host ring. Then GPU0 queue 1 copies it into GPU0's slot k and signals the link's destination timeline. It waits for that slot's last read on GPU0 first. Under Wine the link's worker thread does this hand-off; in the native build it is a sync_fd.
3. GPU0, DXVK queue 0: submit what is recorded so far, then a command list that waits on the destination timeline on the GPU, copies slot k into the back buffer and signals fence0. The present follows on the same queue.

No step waits on the app thread except when all 3 slots are still in flight.

Results (d3d11smoke swap chain, Wine, headless gamescope, 300 frames, 64 loops, per-frame verify readback on, `CHECK_COLUMN=gpu0`, i.e. **GPU0's presented image** must equal the expected hash):

| Run | Frames over the link | Result | App-thread time per GPU1 frame (avg / max) |
|---|---|---|---|
| afr 1:1, 1280x720 | 150 | PASS 300/300 | 0.08 / 4.4 ms |
| afr 2:3, 1280x720 | 179 | PASS 300/300 | 0.07 / 4.6 ms |
| afr 1:1, 2560x1440 | 150 | PASS 300/300 | 0.12 / 10.0 ms |
| afr 1:1, 1280x720, `O2G_CROSS=staging` (fallback) | (staging: 150) | PASS 300/300 | wait 0.87 + copy 0.54 ms |

The per-frame verify readback waits for both GPUs every frame, so these runs check correctness only. The maxima above include the first frame (link and image setup). Timing (W15) comes from `bench-afr.sh` without verify, on an idle pair: runs `afr` (link) and `afr-staging`, next to `gpu0`, `gpu1` and `afr-nocross`.

Known limits of this version:
- Only single-plane, uncompressed, single-sample back buffers (all swap chain formats). Others fall back to staging.
- The link's copies run on a graphics queue, not the copy engine. The copy-engine family would need concurrent sharing or a queue-family hand-off on DXVK's images.
- GPU0 waits for the link on its main queue just before the present. GPU0's next frame queues behind that wait, so a GPU1 frame that arrives late delays GPU0 by that much (no second present queue yet, see the table above).

### Numbers on an idle pair: link vs staging vs one GPU (W15)

No frame pacer in W15 either (see the W11 note). DXVK 3.2 base, descriptor heaps on (`VK_EXT_descriptor_heap` enabled); newer upstream DXVK turns them off on this GPU generation, so a rebased fork may measure differently.

Same settings as W11 (`bench-afr.sh`: d3d11smoke swap chain, 2560x1440, `--loops 9340`, 1500 frames, no per-frame verify), fork with the W14a link, Proton Experimental's Wine, headless gamescope. GPU1 idle (0 % before every run). GPU0 also drives the desktop and a game-streaming host (87–90 % load before every run), which is why GPU0 alone is slower than GPU1 alone. Wall-clock FPS per repeat; only runs with no other GPU or CPU test on the machine are counted (two later repeats of all runs, plus a third repeat of the GPU-bound runs; a first round overlapped another test and is left out, though it was within 2 % of the others).

| Run | Repeats (FPS) | Mean | vs GPU1 alone |
|---|---|---|---|
| GPU1 alone (pinned) | 82.6 / 82.6 / 82.6 | 82.6 | 1.00x |
| GPU0 alone (fork, O2G off) | 57.8 / 58.5 / 58.3 | 58.2 | 0.70x |
| **AFR, GPU1 frames over the link** (`O2G_AFR=afr`) | 100.0 / 100.6 / 100.3 | **100.3** | **1.21x** |
| AFR, D3D11 staging (`O2G_CROSS=staging`) | 101.4 / 100.9 / 102.2 | 101.5 | 1.23x |
| AFR, no copy (`O2G_CROSS=0`, upper bound, image not valid) | 105.0 / 106.2 | 105.6 | 1.28x |
| CPU cost, empty shader: O2G off | 1088 / 1082 | | |
| CPU cost: AFR, no copy | 1067 / 1302 | | |
| CPU cost: AFR over the link | 371 / 371 | | |
| CPU cost: AFR, staging | 390 / 409 | | |

AFR runs: 750 frames per GPU. The link logs 0.065 ms of app-thread time per GPU1 frame on average.

What the numbers say:
- **AFR beats the faster single GPU by about 21 %** on this 12 ms frame, both over the link and over staging. Moving GPU1's frames to GPU0 costs about 5 % against the no-copy bound.
- **The link is not faster than staging here.** On an idle pair the staging path's CPU wait overlaps GPU0's own frame, so both land within about 1 %. W11's staging loss (0.89x) came from the shared GPUs in that run, not from staging itself.
- **CPU-bound work still loses with AFR:** with an empty shader, crossing every second 1440p frame caps the rate at about 370–410 FPS (about 2.5 ms per crossed frame in the link's CPU-wait mode, or staging's copy). A game near its CPU limit gains nothing until the hand-off runs off the critical path on the GPU (sync_fd, native build only).
- Timing runs do not verify the image. Correctness for the same paths comes from the W14a hash runs and the same checks on the 32-bit build (afr 1:1, 2:3, 2560x1440 and broadcast, GPU0 hashes all PASS).

The series ended early: GPU1 hung during a later repeat (driver timeouts, the GPU needed a reset). All runs from that point on were discarded. Runners now check the kernel log for GPU errors after every run and stop at the first one.

### Teardown and load edges (after the GPU1 hang, 2026-12-06)

The second GPU's device appears and disappears at sharp moments. What the fork does at each one:
- **Start:** GPU1's DXVK device and the shadow D3D11 device are created inside `D3D11CreateDevice`, before the first frame. The link (host ring of 3 slots, 42 MiB at 2560x1440, plus 3 slot images per GPU) is created lazily on the first GPU1 present, i.e. in the first frames of the run, at full load. Not changed yet. Moving it before the first frame needs the back buffer size, which is known at swap chain creation.
- **End, default:** the primary device's destructor releases the tee. The link waits for its own copies, then the shadow device is released at once. GPU1 may still be finishing its last frame, so its device is destroyed on the falling load edge.
- **End, `O2G_GENTLE_EXIT=<ms>`** (`1` = 500 ms; fork commit `5760929e`):
  - Flush GPU1's and GPU0's immediate contexts and wait until both devices are idle.
  - Keep everything alive for `<ms>` with the GPUs idle.
  - Then destroy the link and release GPU1's device.
  - The order is a GPU-free header (`d3d11_o2g_teardown.h`) with a CPU test (`tests/o2g/teardown_test.cpp`).
  - It does nothing during DLL detach (process exit without releasing the device): DXVK skips all waits there, because its worker threads are already gone.
- Test programs add `--ramp N` (d3d11smoke) so the load itself rises and falls over N frames.
- Untested on the GPUs (all GPU work is stopped). First guarded check after the restart: logs and the guard result with and without the switch.

### Pacing in the fork (`O2G_PACER`)

Before fork commit `9599767f` the fork did no pacing of its own. Each present went out as soon as the tee had queued the frame's hand-off (for GPU1 frames, the link copy). The only waits in the present path were DXVK's own:
- the frame latency wait (`SyncFrameLatency`, max frames in flight);
- the optional built-in frame rate limiter and present timing (`dxgi.maxFrameRate`, presenter target times);
- NVIDIA low-latency sleep, when the app uses it.
The O2G code added none of these.

Now `O2G_PACER=tick|ema|off`, default `tick`, in `afr` mode only:
- **`tick`:** after the tee's present hook, the app thread is held until the present's release tick. The ticks lie on a fixed grid at `O2G_PACER_HZ`: tick 0 is the first present, and each later present takes the first tick at or after the moment it was presented, never the same tick as the one before. While the caller waits for each release, a hold is never longer than one period (CPU-tested). "Ready" is the present call, not GPU completion; the D3D11 layer does not see when the GPU finishes a frame. So this is a CPU-side release grid, not a measurement of frame completion.
  - **Without `O2G_PACER_HZ` the default `tick` holds nothing.** The fork does not guess a display rate: headless runs have none.
- **`ema`:** the frame-time-average pacer exists only in the core library and is not in the fork. The setting is logged, and nothing is held.
- **`off`:** nothing is held.
- Code: `src/d3d11/d3d11_o2g_pacer.h` (setting and grid, no D3D11 types), `O2gTee::pace()`, called from `D3D11SwapChain::Present`. Test: `tests/o2g/pacer_test.cpp`. The default path has no `ema` code to reach, and the test checks that no default setting selects it.
- Untested on the GPUs.
