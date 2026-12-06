# DXVK AFR plan: smallest change that runs frame N on GPU N%2 (W4)

Base: DXVK v3.2 (fork branch `o2g/main`, local). Code references: `docs/dxvk-map.md` (section numbers below point there).
Link facts used here: the link builder's P0 results (`docs/P0-RESULTS.md` on branch `p0`): one host buffer imported into both GPUs works both ways and is coherent; GPU1 copy-out of a 1440p RGBA8 frame takes 2.06 ms (7.15 GB/s, Gen4 x4), GPU0 copy-in 0.5 ms; cross-GPU sync costs 0.02–0.06 ms (CPU timeline wait or sync_fd); same buffer address on both GPUs works with capture/replay; opaque-fd VRAM import silently returns wrong data (never use).
Status: plan only. No multi-GPU code written.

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
4. GPU0 also drives the desktop (70–98 % busy in P0/the perf tester runs), so GPU0 is the slow side of every AFR pair. Even AFR then waits on GPU0.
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
7. Licensing/build glue: `core/` is MIT + CMake, DXVK is zlib + meson. Plan: build the few core files as a meson static library inside the fork with their MIT headers kept (both licences permissive; legal research to confirm).

For the team:
8. First P2 target: our own `tools/d3d11smoke` extended with a swap chain inside headless gamescope (fully under our control, exact hashes), then Unigine Heaven D3D11 (Windows build; see `docs/dxvk-test-titles.md`).
