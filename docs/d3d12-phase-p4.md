# P4: D3D12 games through VKD3D-Proton (design note and build status)

> This describes code in a fork that is not published yet.

Goal: the same two pieces as the D3D11 work, i.e. a **tee** that mirrors the game's API calls onto a hidden second device on GPU1, and the **frame link** that brings GPU1's frames to GPU0. This time inside VKD3D-Proton (D3D12 on Vulkan) instead of DXVK. This note lists what carries over, what differs, and the order to build it in. Source line numbers are for VKD3D-Proton commit `0959f0e4` ("meta: Changelog for 3.2"), the build Proton Experimental 11.0 (2026-12-03) ships. The DXVK side refers to the fork on branch `o2g/afr`. Guesses are marked.

## 1. What carries over unchanged

- **The frame link** (`core/link`): it needs only Vulkan devices, a queue per GPU and `VK_EXT_external_memory_host`. W13 showed that winevulkan offers host-memory import on both GPUs. VKD3D-Proton itself already maps D3D12's cross-adapter heaps to that extension (`libs/vkd3d/heap.c:286-292`). `OpenExistingHeapFromAddress1` imports a host pointer as a `D3D12_HEAP_FLAG_SHARED_CROSS_ADAPTER` heap when the extension is present (`libs/vkd3d/device.c:7641-7678`). So the link's mechanism is one the D3D12 layer already relies on.
- **GPU-free parts of the DXVK fork:** the AFR router (weighted round robin), the frame CSV, the step F tracker (`d3d11_o2g_detect.h`), snapshot statistics (`d3d11_o2g_snapshot.h`), the teardown order (`d3d11_o2g_teardown.h`) and the test tools (guard, ramp, hash check).
- **DXGI:** DXVK's `dxgi.dll` stays in place. For a D3D12 queue it asks the queue for `IDXGIVkSwapChainFactory` (DXVK `src/dxgi/dxgi_factory.cpp:556`). VKD3D-Proton answers with its own swap chain (`libs/vkd3d/command.c:23535`).

## 2. What differs from DXVK

| Area | DXVK (D3D11, as built) | VKD3D-Proton (D3D12) | Consequence for the tee |
|---|---|---|---|
| Where calls go | one immediate context, D3D11 calls in order | the app records **command lists** (often on many threads) and submits them with `ExecuteCommandLists` (`command.c:24065`). Each queue has its own submission worker thread (`command.c:26537`) | Mirror every command-list call into a twin list on GPU1 when it is recorded, with a lock per list, not per device. Route per frame at `ExecuteCommandLists`: the owner's list is submitted, the other one is dropped. Recording happens twice (CPU cost, to be measured) |
| Device | the tee creates a second `D3D11DXGIDevice` | one `d3d12_device` per adapter LUID (`d3d12_find_device_singleton`, `device.c:3411`). `GetNodeCount` returns 1 (`device.c:4103`) | The shadow device is the D3D12 device of GPU1's LUID. The app never sees it, and node masks stay 1 |
| Queues | DXVK queue 0, plus queue 1 for the link (fork change `e311e65d`) | the app creates direct, compute and copy queues, mapped to VKD3D's queue families (`vkd3d_private.h:5905`) | One twin queue per app queue on GPU1. The link's queue needs the same "extra queue in the graphics family" change in VKD3D's device creation |
| Fences | internal to DXVK | **app-visible** `ID3D12Fence`: app-chosen values, CPU waits (`SetEventOnCompletion`), waits between queues. VKD3D keeps a virtual value over internal timelines (`struct d3d12_fence`, `vkd3d_private.h:666-700`) | The hardest part. In AFR, the app's fence for frame N is reached on the owning GPU, but the app waits on one fence. The tee needs a merged fence: the app's value only advances when the owning GPU (and, for GPU1 frames, the link copy) has got there. Waits between queues must be routed the same way |
| Resource addresses | not visible to D3D11 apps | `GetGPUVirtualAddress` returns the Vulkan buffer device address (`resource.c:2612`, `memory.c:1245`). Apps use these addresses in root arguments, vertex/index buffer views and indirect argument buffers | GPU1's addresses differ. Addresses passed in API calls can be translated by the tee. **Addresses stored in GPU memory** (ExecuteIndirect arguments, buffers of pointers) cannot be translated on the CPU. VKD3D turns off `bufferDeviceAddressCaptureReplay` (`device.c:2628`). Guess: allowing it, plus allocating GPU1's buffers at the same opaque address, could give identical addresses on two GPUs of the same model; untested and driver-dependent |
| Descriptors | DXVK binds views per call | app-managed descriptor heaps: handles are offsets into heaps VKD3D owns. **Since v3.2 the default is the `VK_EXT_descriptor_heap` path** on every driver that offers the extension (`CHANGELOG.md` "Descriptor heap now default"; `device.c:145`): a shader-visible heap is a buffer the shaders index directly, its first descriptors are reserved for VKD3D's own meta descriptors, and root CBV/SRV/UAV are raw GPU addresses (`state.c:8122-8135`). The older paths, descriptor buffers or mutable descriptor sets (`device.c:127`, `device.c:1356`), run only with `VKD3D_CONFIG=no_descriptor_heap` or on a driver without the extension. The app fills heaps with `Create*View` and `CopyDescriptors*` | Twin heaps of the same size on GPU1, on the same path as GPU0. Every view creation and descriptor copy is **repeated** on the twin at the same offset, so a handle maps 1:1 by its offset from the heap start; heap bytes are never copied between the cards (2a). Big bindless heaps (up to a million entries) double their memory |
| Resource placement | committed objects | placed resources in app heaps; several resources may share the same memory (aliasing) | Twin heaps and twin placed resources at the same offsets keep aliasing identical. Step F needs D3D12's barriers and aliasing barriers as write/discard events |
| Swap chain | DXVK presents the back buffer | VKD3D's own swap chain (`swapchain.c`). Back buffers are app-visible committed resources (`swapchain.c:299`, `:778`). `Present` (`swapchain.c:1074`) queues a blit from the back buffer into the Vulkan swapchain image (`swapchain.c:239-243`) | Same hook point as DXVK step E: in `Present`, before the blit, GPU1's twin back buffer goes through the link into GPU0's back buffer, and the blit waits for the link's timeline |

### 2a. Descriptor pitfalls for the twin

Each one breaks a plain 1:1 copy of GPU0's descriptor heaps. Sources: VKD3D-Proton `0959f0e4`, and the research note on descriptor pitfalls (2026-12-08).

1. **Never copy heap bytes between the cards.** A descriptor is device-specific bits (addresses, handles); only the same description on the same `VkDevice` is promised to give the same bits. The twin repeats each `Create*View` and `CopyDescriptors*` call on its own heap. The same holds for the per-heap UAV-counter buffer (item 3).
2. **GPU descriptor handles come from a per-device counter.** A handle is `(unique << 32) | byte offset`; `unique` comes from `descriptor_heap_gpu_next` with a list of returned values for reuse (`device.c:3611-3650`); with embedded mutable descriptors it is shifted once more and tagged by heap type. The app stores these handles (root tables, its own buffers). A twin with its own counter hands out other values as soon as heaps are created on several threads or freed and reused. So the twin heap takes **GPU0's handle**, and the twin looks its heaps up by GPU0's value.
3. **UAV counters hold device addresses.** With raw-address UAV counters, each heap keeps one counter address per descriptor in a host-visible buffer, and `CopyDescriptors` copies those addresses (`resource.c:5018-5019`, `5091-5092`). The twin keeps its **own** table with GPU1's addresses (translated through P4-B) and repeats each copy between its own tables. GPU0's table is never copied to it.
4. **Reserved first descriptors.** Every shader-visible heap starts with meta descriptors the app does not see (descriptor QA, robustness redzone, raw-address UAV counters). Their size follows the device's own descriptor sizes and reserved ranges (`state.c:8046-8070`, `device.c:1811-1818`). Offsets stay 1:1 only when both devices report the same sizes, alignments and reserved ranges, which holds for two cards of the same model. If they differ, the app-visible increment size can only match one of them, so the twin refuses and AFR stays off.
5. **Raw GPU addresses for root CBV/SRV/UAV.** On the heap path every root descriptor is a raw address. P4-B translates addresses that API calls pass. Addresses the game writes into its own memory are not covered: that remains a gpu0-only case (section 5).

Also: a descriptor is read when the shader runs, not when it is written. So the twin repeats a write at the moment of the app's call, before any later submit on the twin. Shaders that index the whole heap (SM 6.6 `ResourceDescriptorHeap[]`, bindless tables) need every slot filled, so the "in no heap the device knows" count (section 4) must be zero before a D3D12 AFR run.

**Real-game D3D12 runs set `VKD3D_CONFIG=no_descriptor_heap` in both arms** (R0 = Proton's own VKD3D-Proton, R1 = the fork with `O2G_AFR` unset), as D3D11 runs set `dxvk.enableDescriptorHeap = False`. The reason is the same family of risk as the D3D11 descriptor-heap hang, with weaker evidence: one public NVIDIA forum report of `VK_ERROR_DEVICE_LOST` on the heap path (driver 610, VKD3D-Proton 3.1 with the path forced on), and none found for the driver used here. `tools/d3d12run/vkd3d-env.sh` sets the flag (it keeps other flags), `VKD3D_DEBUG=info` and the log file. `tools/d3d12run/vkd3d-info.sh` writes `vkd3d-info.txt` next to the run: which path the device really used (from VKD3D-Proton's log line), the flag, and the DLL. `vkd3d-info.sh --compare` refuses a pair whose arms used different paths, used the heap path, or lack the flag. Cost: these runs use the older descriptor path, so the twin design must cover both paths (it follows GPU0's).

## 3. Proposed order (each step testable on its own)

1. **P4-A: shadow device and broadcast.**
   - A `d3d12smoke` test, the same image and hash rules as `d3d11smoke`, with one direct queue and one command list per frame.
   - The tee creates GPU1's device and mirrors command lists, descriptor heaps and resources.
   - Every list is submitted on both GPUs. GPU0's and GPU1's hashes must match the expected hash.
   - Calls that are not mirrored are listed, as in DXVK.
2. **P4-B: addresses.**
   - Translate GPU addresses passed in API calls (root CBV/SRV/UAV, vertex and index buffer views, stream output).
   - Log ExecuteIndirect with address arguments as "not mirrorable", rather than guessing.
   - Test whether capture/replay gives identical addresses (CPU-readable result: two devices, compare `GetGPUVirtualAddress`).
3. **P4-C: AFR routing and merged fences.** The frame owner's list goes to its queue, and the merged fence follows section 2. This needs test cases for CPU waits, queue-to-queue waits and fence values that go down.
4. **P4-D: present through the link.** Hook `Present` before the blit, reusing DXVK's step E code (slot images, timelines). In Wine it runs in CPU-wait mode, as in W13/W14a.
5. **P4-E: step F detection.** Reuse the tracker, with D3D12 barriers as the read/write/discard events.
6. **P4-F: twin-device plan.** Classify every D3D12 object for the second device (mirrored, recomputed, copied each frame, or blocking AFR) and estimate the per-frame cost, as a model before any GPU work (section 5).

## 4. Build status (local fork, CPU only)

The local VKD3D-Proton fork (branch `o2g/afr-d3d12` on `0959f0e4`, not published) holds the GPU-free parts and a skeleton that runs them next to the real code. **Every command list still runs on GPU0.** With `O2G_TWIN=1` (off by default) a second device is created on GPU1 and the twin objects are made ready, but nothing is submitted to it and no D3D12 call makes a twin object yet. With `O2G_AFR` unset or `0`, every hook is skipped. Nothing here has run on a GPU.

| Part | Built | Not built yet |
|---|---|---|
| Settings (`O2G_AFR`, `O2G_SPLIT`, `O2G_WARMUP`, `O2G_PACER`, `O2G_PACER_HZ`), same names and values as the DXVK fork | read once per device, logged; router (weighted round robin, same pattern as DXVK), tick grid, routing state (`libs/vkd3d/vkd3d_o2g.h`); tick pacing at `Present`: each present waits for the next free tick, only with `O2G_AFR=afr`, `O2G_PACER=tick`, a rate, a second device and AFR on (one GPU is never held); a hold over two periods (clock jump) is skipped; the summary gives presents held and the measured hold time. Tested with a fake clock | pacing has never run with a real second device |
| P4-A routing | `ExecuteCommandLists` and `Present` count frames and lists per GPU; summary at device destroy | GPU1 device, twin lists, broadcast submission; `d3d12smoke` (tools/d3d11smoke: one queue, one command list per frame, `Present` with `--swapchain`) is cross-built but has never run |
| P4-B addresses | address table GPU0 range → GPU1 range with overlap rules for placed buffers, shadow resource map, ExecuteIndirect check (`vkd3d_o2g_va.h`). In the skeleton: every GPU0 allocation range is listed, and every address an API call passes (root CBV/SRV/UAV, index/vertex buffer views, stream output, `WriteBufferImmediate`) is looked up and counted as translatable, null, unknown or straddling. ExecuteIndirect signatures whose argument buffer holds addresses (VBV, IBV, CBV, SRV, UAV, DispatchRays, unknown types) are logged as not mirrorable | GPU1 copies (twin addresses), actually rewriting addresses, the capture/replay test (needs two GPUs) |
| P4-C merged fence | model (`vkd3d_o2g_fence.h`): signals apply in app order once every GPU they ran on reached them; values that go down apply as set; CPU `Signal` sets at once; waits fire the moment the value reaches them; queue waits classified as satisfied / local / cross-GPU / before signal; per-GPU tickets wrap-safe; pending signals capped (65536, then the model is dropped and counted). In the skeleton each real fence carries the model, fed with the frame's routing mask; its value is compared with the real fence value after every update | per-GPU fences, CPU resolution of cross-GPU waits, link copy in the merged value |
| P4-D present through the link | — | not started (needs GPUs) |
| P4-E step F detection | model (`vkd3d_o2g_detect.h`, the same model as the DXVK fork's tracker): per command list, barrier events recorded while the app records it (write full / write partial / read / read state on / off / discard), applied at `ExecuteCommandLists` with the frame's routing mask. A resource left in a read state gets a pending read at the next frame start, decided by that frame's first event on it (catches "written in frame N, read in N+1 without a barrier"). Hooks: `ResourceBarrier` (before its trivial-copy early return), `Barrier` (before its no-op check), whole-resource `DiscardResource`, list `Reset` / `Release`, submit, resource destroy. Counts only; summary at device destroy | acting on it (per-title AFR off or copies), per-draw bindings (render-target blending reads, reads through implicit promotion from `COMMON`, raw-address writes are not seen) |
| P4-F twin-device plan | model (`vkd3d_o2g_twin.h`, section 5): class and per-frame cost of every D3D12 object on a second device | nothing calls it yet; the flags it needs come from P4-B, P4-E and creation calls |
| Twin objects (P4-A input) | `vkd3d_o2g_twin_objects.h`, made from GPU0's own create infos on the second device: queues (only those GPU0 made), command pools and primary command buffers (begin and end), fences as timeline semaphores (same initial value; a CPU `Signal` repeated only when the value goes up), heaps (`vkAllocateMemory` with GPU0's memory type, nothing tied to GPU0's objects in the chain, all twin memory under `O2G_TWIN_MEM_MB`, default 4096), descriptor heaps on GPU0's path (heap path and descriptor buffers: buffer + memory; descriptor sets: a pool) with GPU0's GPU handle and a twin-only UAV-counter table (2a). Ready only when every function loads, the memory types and heaps match, and on the heap path the descriptor sizes and reserved ranges match; otherwise the second device is destroyed and AFR is off. The first failed creation stops all later ones. Every object is destroyed before the second device (end of the run, or GPU1 handed to a VM). Without a twin (no second GPU, GPU1 in a VM, plain one-GPU mode) every call is a no-op with no Vulkan call. No submit, present or wait-idle function is loaded. Tests: a fake device that counts misuse (`o2g_twin_objects_test.c`: classes, failures, GPU0-only fallback, GPU handles from two threads with reuse, UAV-counter copies, descriptor sizes, 4 threads); the hook test runs it through `o2g.c` | D3D12 calls that make twin objects, recording into twin lists, submission |
| Descriptor writes (P4-F input) | counted at the device's `Create*View`, `CreateSampler*` and `CopyDescriptors*` entry points with `O2G_AFR` on (count only, thread-safe): before the first present and after it (per frame), by heap type, and how many by copies; and by the heap each write lands in (shader-visible, CPU-only, or in no heap the device knows: heaps are listed by CPU address range at creation and dropped at their last release; a `CopyDescriptors` range counts by the heap it starts in); one line at device destroy (`O2G: descriptor writes a twin would repeat: ...`). Tests: header and hook tests (off, load vs per frame, NULL range sizes, heap ranges and their ends, a heap removed, 4 threads), 17 mutations (all caught) | bytes (the handle stride is not the descriptor's real size in every heap mode); a range that crosses from one heap into another counts by its first heap |

Tests (`o2g/check.sh`: native build, then all CPU tests): settings/router/state 372 checks, address table 2463 (including a 1000-range scan), fence model 12130 (in-order completion, both-GPU signals, values going down and `UINT64_MAX` → 0, CPU signal, queue waits, ticket wrap, a 20000-frame run with random completion order, the pending limit, strict vs own traces), detection 523, twin plan 99 (a 44-row classification table, routing periods, the example frame below), hook test 245 (the real `o2g.c` built against the fork's headers, called in VKD3D-Proton's order, including a 200-frame AFR trace through the barrier hooks: G-buffer, TAA ping-pong, UAV accumulator, static upload, enhanced barriers from `UNDEFINED`, barrier kinds that must record nothing). The win64 cross build (the DLLs Proton loads) also builds without warnings in these files.

**Finding from the model, to decide before P4-C runs on two GPUs:** with strict app-order completion, a queue wait for the frame two back becomes cross-GPU as soon as three frames are in flight, because that frame's signal sits behind the other GPU's older one. In AFR the frames are independent, so a looser rule (a wait on GPU g needs only the signals routed to GPU g) would keep such waits local. That rule is only safe when step F finds no cross-frame dependency. The skeleton counts waits under the strict rule only; its log shows how many are cross-GPU once a D3D12 game runs with `O2G_AFR=afr`.

**Decision (correctness first):**
- The strict in-order merged fence is the default, and it stays the only rule in use until the looser rule is proven.
- The looser per-GPU rule may be built only as a setting that is off by default.
- It may be turned on for a title only after step F (the fork's detection, with D3D12 barrier events) shows no cross-frame dependency for that title.
- Its gain over the strict rule must be measured on GPUs before anyone recommends it.
- Built (local fork): `O2G_FENCE=strict|own`, default `strict`. `own` only relaxes waits that `strict` calls cross-GPU, so it never waits longer than `strict`. The skeleton counts every queue wait under both rules and acts on neither. The app-visible fence value keeps app order under both rules, because `own` only changes what a queue wait waits for.
- Comparison on the same traces (`tests/o2g/o2g_fence_test.c`, AFR 1:1). The app-order check: does a GPU go on before the app-visible value reached the target?

  | Trace | Waits | Same | Looser under `own` | Ahead of app order: strict / own |
  |---|---|---|---|---|
  | 2 frames in flight, wait for f-2 | 998 | 998 | 0 | 0 / 0 |
  | 3 frames in flight, wait for f-2 | 998 | 1 | 997 | 0 / 0 |
  | 3 frames in flight, wait for f-1 | 999 | 999 | 0 | 0 / 0 |
  | random completion order, wait for f-2 | 2998 | 2151 | 847 | 0 / 812 |
  | random completion order, wait for f-3 | 2997 | 2162 | 835 | 0 / 797 |
  | random order, some values go down | 2998 | 2326 | 672 | 0 / 656 |

  Reading:
  - `strict` never runs ahead.
  - When the frames finish in app order, `own` turns cross-GPU waits into GPU-side waits and never runs ahead.
  - When the GPUs finish out of order, most relaxed waits release before the app-visible value got there. A frame that reads the other GPU's older frame would then read stale data. Hence step F per title first, and measurement before any recommendation.

## 5. P4-F: twin-device plan (model, no GPU)

What a second D3D12 device must hold for AFR, object by object, and what it costs per frame. Model: `libs/vkd3d/vkd3d_o2g_twin.h`, test `tests/o2g/o2g_twin_test.c`. Nothing creates a second device yet.

**Classes.** Every object the app creates gets exactly one:

| Class | What the twin does | Per-frame cost | Objects |
|---|---|---|---|
| immutable | created on both devices from the same description | none (creation twice) | root signatures, PSOs, state objects, command signatures, device-memory heaps |
| mirror-writes | every CPU write is repeated on the twin | CPU only, no link traffic | descriptor heaps (the twin's descriptor points at the twin's resource, same offset), upload memory (none with shared host memory), command lists (recorded on both: the GPU is known only at submit) |
| upload-once | contents set at load, uploaded to both | load time only | textures and meshes never written by the GPU, reserved resources mapped once |
| recompute | each GPU writes its own every frame | none | targets and buffers that step F shows are rewritten before any read (G-buffer, depth, shadow maps, post chains, draw-only indirect args), acceleration structures rebuilt from mirrored inputs |
| copy-across | the writer's copy goes to the other GPU whenever the next frame runs there | resource size per GPU switch | GPU-written contents read by the next frame (TAA history, UAV accumulators, exposure), **and every GPU-written resource step F has not cleared** (strict default) |
| present-copy | GPU1's frames go to the display GPU | back buffer size per GPU1 frame | swap chain images |
| per-gpu | each device keeps its own; the frame's GPU is used | none | fences (merged model, P4-C), query heaps (two clocks for timestamps), readback memory |
| gpu0-only | cannot be mirrored in v1 | AFR off for the title | see below |

AFR cannot keep one object on GPU0 only: GPU1's frames would need it too. So one gpu0-only object turns AFR off for the whole title.

**What forces gpu0-only (v1):**
- shared resources, heaps and fences (another process, device or adapter);
- video decode, encode and motion estimation;
- contents holding GPU addresses (indirect arguments with views, address tables), unless both devices give each resource the same address (the capture/replay idea of section 2, untested);
- shader tables, unless both devices give the same shader identifiers (not verified);
- reserved (tiled) resources whose tile mappings change during the run;
- acceleration structures updated in place from the previous frame's structure (opaque, so they cannot be copied to the other device);
- aliased placed memory whose contents are kept across frames;
- with a copy budget set: a cross-frame resource larger than the budget.

UAV-written resources read by the next frame are **copy-across** in the model, not gpu0-only: a copy is correct for any resource, so only its size decides. The copy budget turns large ones gpu0-only (the test has both cases); the budget value is open.

**Example frame (example data, not measured):** a deferred renderer at 2560x1440 with TAA (two RGBA16F history buffers), an auto-exposure UAV, a 4096² shadow atlas, 3.5 GiB of static assets, an 8 MiB/frame upload ring and 20000 descriptor writes per frame (32 bytes each, assumed; a real title's count now comes from the fork's descriptor line).

| | AFR 1:1 | AFR 2:3 |
|---|---|---|
| link bytes per frame (average) | 35.2 MiB (28.2 copies, 7.0 presents) | 31.0 MiB |
| out of GPU1 per period | 44.3 MB (period of 2 frames) | 103.4 MB (period of 5) |
| into GPU1 per period | 29.6 MB | 59.1 MB |
| CPU writes done twice per frame | 8.6 MiB (0.6 MiB with shared host memory) | same |
| extra VRAM on GPU1 | 3.86 GiB (mostly the static assets) | same |
| uploaded to GPU1 at load | 3.5 GiB | same |

Reading, with P0's measured 7.15 GB/s out of GPU1 over its Gen4 x4 link (the copy-out stage alone; end to end 5.4-6.2 GB/s under load) (`docs/P0-RESULTS.md`): at 1:1 the 44.3 MB out of GPU1 per period take about 6.2 ms per GPU1 frame, against 12.1 ms per GPU per frame at 165 Hz. That fits, with little room left for the Gen2 dips P0 saw. The 29.6 MB into GPU1 take about 4.1 ms if that direction is limited the same way (not measured in P0). One FP16 history buffer is affordable; anything G-buffer-sized that crosses frames is not. This agrees with P0's budget note.

**Where the flags come from:** heap type, resource kind, shared and video flags from creation calls; "rewritten each frame" from step F (P4-E); addresses in indirect arguments from P4-B's ExecuteIndirect check; aliasing from placed-resource overlap and aliasing barriers; tile updates from `UpdateTileMappings`; in-place updates from acceleration structure build flags.

**Model limits:**
- A next-frame read is assumed to happen in the frame right after the write. Reads two frames later are not modelled.
- Addresses the CPU writes into mapped memory cannot be seen from API calls, so no hook can set that flag. Equal addresses on both devices is the only general fix.
- The CPU cost of recording every command list twice is not modelled (W11 measured the D3D11 tee's cost as invisible; D3D12 records far more).

## 6. Risks

- Fences, and addresses stored in GPU memory, decide whether real games can run with AFR at all. Both need a working prototype before a game is tried.
- Double recording on many threads may cost more CPU than D3D11's tee (W11 measured that cost as invisible for D3D11 at ~12 calls per frame).
- D3D12 games with async compute (several queues per frame) need routing per queue, not just per frame.
- The safety rules for the hardware apply as before: guard on every run, ramp, gentle teardown (`O2G_GENTLE_EXIT`), no anti-cheat titles.

## Sources

- VKD3D-Proton, commit `0959f0e4` (v3.2 changelog), the version Proton Experimental 11.0 (2026-12-03) ships in `files/lib/wine/vkd3d-proton/version`: `libs/vkd3d/device.c`, `heap.c`, `memory.c`, `resource.c`, `command.c`, `swapchain.c`, `vkd3d_private.h`, `libs/d3d12core/main.c` (adapter matched by LUID, lines 485-512).
- DXVK fork, branch `o2g/afr`: `src/dxgi/dxgi_factory.cpp:556`, `src/dxvk/dxvk_device_info.cpp` (link queue), `src/d3d11/d3d11_o2g*.h`.
- This repo: `docs/dxvk-afr-plan.md` (W13: link under Wine; W14a: step E over the link; W15: numbers), `docs/dxvk-unmirrored.md` (step F).
