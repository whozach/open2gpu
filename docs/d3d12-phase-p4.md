# P4: D3D12 games through VKD3D-Proton (design note and build status)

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
| Descriptors | DXVK binds views per call | app-managed descriptor heaps: handles are offsets into heaps VKD3D owns (descriptor buffers or mutable descriptors, `device.c:127`, `device.c:1356`). The app fills them with `Create*View` and `CopyDescriptors*` | Twin heaps of the same size on GPU1. Every view creation and descriptor copy is mirrored at the same offset, so a handle maps 1:1 by its offset from the heap start. Big bindless heaps (up to a million entries) double their memory |
| Resource placement | committed objects | placed resources in app heaps; several resources may share the same memory (aliasing) | Twin heaps and twin placed resources at the same offsets keep aliasing identical. Step F needs D3D12's barriers and aliasing barriers as write/discard events |
| Swap chain | DXVK presents the back buffer | VKD3D's own swap chain (`swapchain.c`). Back buffers are app-visible committed resources (`swapchain.c:299`, `:778`). `Present` (`swapchain.c:1074`) queues a blit from the back buffer into the Vulkan swapchain image (`swapchain.c:239-243`) | Same hook point as DXVK step E: in `Present`, before the blit, GPU1's twin back buffer goes through the link into GPU0's back buffer, and the blit waits for the link's timeline |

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

## 4. Build status (local fork, CPU only)

The local VKD3D-Proton fork (branch `o2g/afr-d3d12` on `0959f0e4`, not published) holds the GPU-free parts and a skeleton that runs them next to the real code. **No second device is created yet: every command list still runs on GPU0, and nothing on the GPUs changes.** With `O2G_AFR` unset or `0`, every hook is skipped. Nothing here has run on a GPU.

| Part | Built | Not built yet |
|---|---|---|
| Settings (`O2G_AFR`, `O2G_SPLIT`, `O2G_WARMUP`, `O2G_PACER`, `O2G_PACER_HZ`), same names and values as the DXVK fork | read once per device, logged; router (weighted round robin, same pattern as DXVK), tick grid, routing state (`libs/vkd3d/vkd3d_o2g.h`) | pacing is not applied (presents are not held) |
| P4-A routing | `ExecuteCommandLists` and `Present` count frames and lists per GPU; summary at device destroy | GPU1 device, twin lists, broadcast submission, `d3d12smoke` |
| P4-B addresses | address table GPU0 range → GPU1 range with overlap rules for placed buffers, shadow resource map, ExecuteIndirect check (`vkd3d_o2g_va.h`). In the skeleton: every GPU0 allocation range is listed, and every address an API call passes (root CBV/SRV/UAV, index/vertex buffer views, stream output, `WriteBufferImmediate`) is looked up and counted as translatable, null, unknown or straddling. ExecuteIndirect signatures whose argument buffer holds addresses (VBV, IBV, CBV, SRV, UAV, DispatchRays, unknown types) are logged as not mirrorable | GPU1 copies (twin addresses), actually rewriting addresses, the capture/replay test (needs two GPUs) |
| P4-C merged fence | model (`vkd3d_o2g_fence.h`): signals apply in app order once every GPU they ran on reached them; values that go down apply as set; CPU `Signal` sets at once; waits fire the moment the value reaches them; queue waits classified as satisfied / local / cross-GPU / before signal; per-GPU tickets wrap-safe; pending signals capped (65536, then the model is dropped and counted). In the skeleton each real fence carries the model, fed with the frame's routing mask; its value is compared with the real fence value after every update | per-GPU fences, CPU resolution of cross-GPU waits, link copy in the merged value |
| P4-D, P4-E | — | not started |

Tests (`o2g/check.sh`: native build, then all CPU tests): settings/router/state 364 checks, address table 2463 (including a 1000-range scan), fence model 79 (in-order completion, both-GPU signals, values going down and `UINT64_MAX` → 0, CPU signal, queue waits, ticket wrap, a 20000-frame run with random completion order, the pending limit), hook test 28 (the real `o2g.c` built against the fork's headers, called in VKD3D-Proton's order). The win64 cross build (the DLLs Proton loads) also builds without warnings in these files.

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

## 5. Risks

- Fences, and addresses stored in GPU memory, decide whether real games can run with AFR at all. Both need a working prototype before a game is tried.
- Double recording on many threads may cost more CPU than D3D11's tee (W11 measured that cost as invisible for D3D11 at ~12 calls per frame).
- D3D12 games with async compute (several queues per frame) need routing per queue, not just per frame.
- The safety rules for the hardware apply as before: guard on every run, ramp, gentle teardown (`O2G_GENTLE_EXIT`), no anti-cheat titles.

## Sources

- VKD3D-Proton, commit `0959f0e4` (v3.2 changelog), the version Proton Experimental 11.0 (2026-12-03) ships in `files/lib/wine/vkd3d-proton/version`: `libs/vkd3d/device.c`, `heap.c`, `memory.c`, `resource.c`, `command.c`, `swapchain.c`, `vkd3d_private.h`, `libs/d3d12core/main.c` (adapter matched by LUID, lines 485-512).
- DXVK fork, branch `o2g/afr`: `src/dxgi/dxgi_factory.cpp:556`, `src/dxvk/dxvk_device_info.cpp` (link queue), `src/d3d11/d3d11_o2g*.h`.
- This repo: `docs/dxvk-afr-plan.md` (W13: link under Wine; W14a: step E over the link; W15: numbers), `docs/dxvk-unmirrored.md` (step F).
