# What the tee does not handle yet: broadcast (W9) and AFR (W12)

> This describes code in a fork that is not published yet.

Scope: the fork's `O2G_AFR=broadcast` mode (branch `o2g/afr`, design in `docs/dxvk-afr-plan.md` section 7). A second D3D11 device on GPU1 repeats every immediate-context call with twin objects; GPU0 presents. d3d11smoke passes (every frame equal on both GPUs). A real game uses more of D3D11. This list is what would go wrong, ordered by how likely a tier-1 benchmark (Unigine Heaven/Valley, simple D3D11 titles) hits it, and the plan for each.

"Counted" means the fork logs the call once by name (`O2G: ... not mirrored`) and the exit summary gives the total, so a game run shows which items it hits. "Silent" means nothing is logged today.

## A. Likely in ordinary games

| # | Feature | What goes wrong in broadcast | Today | Plan |
|---|---|---|---|---|
| 1 | **Deferred contexts** (`CreateDeferredContext*`, `FinishCommandList`, `ExecuteCommandList`) | Multithreaded engines record work there; GPU1 never sees it, so its frame misses draws | Counted ("deferred contexts") | Give each deferred context a twin deferred context on the shadow device and forward its calls the same way (`O2G_FORWARD` works per context); `FinishCommandList` links the two command lists; `ExecuteCommandList` forwards the twin list. Next step after a game that needs it. |
| 2 | **Map READ / readback** (staging copy, then `Map(READ)`) | Correct in broadcast. In AFR the data must come from the GPU that ran the copy | **Done in step D** (round 2): the tee remembers which GPU wrote each STAGING resource; `Map(READ)` of a GPU1-written one copies GPU1's bytes into GPU0's mapping (d3d11smoke's own readback of a GPU1 frame passes). Limit: per resource, not per subresource or region | Per-subresource bookkeeping when a title copies into one staging resource from two frames; later, staging in shared host memory (step C) avoids the extra CPU copy. |
| 3 | **`Map(WRITE_NO_OVERWRITE)` on big dynamic buffers** (vertex/index rings) | Correct, but at Unmap the **whole** buffer is copied to the twin because we do not know which bytes the app wrote. A 4 MB ring mapped 200 times a frame would copy 800 MB per frame | Silent (cost only) | Track written ranges: compare with a shadow copy only for pages written since the last Unmap (Wine has `GetWriteWatch`; native can use `mprotect`), or use the paired host allocator so both GPUs read the same memory and nothing is copied. Measure on a real game first. |
| 4 | **Queries: `GetData`** (occlusion, pipeline stats, timestamps, events) | Broadcast: `GetData` reads GPU0 | **Done in step D**: timestamp, occlusion, statistics and stream-out queries run on the owner and `GetData` reads the GPU that ran `End`; event and timestamp-disjoint queries run on both and are done when both are (disjoint flags ORed) | Open: a query whose `Begin` and `End` fall in different frames (owners) reads half a query; timestamps of two frames come from two GPU clocks, so an app subtracting timestamps across frames gets nonsense. Fix when a title shows it: keep such a query on one GPU for its whole life. |
| 5 | **Predication** (`SetPredication`) | Broadcast: each GPU uses its own result; they agree | **Wrong in AFR today**: the predicate query ran only on the frame that owned it, so the other GPU predicates with a query it never finished (or an old result) | AFR: pass the 8-byte result from the GPU that ran the query (CPU read, one frame of lag, like SLI) or ignore predication on the non-owner (always draw: correct, slower). |
| 6 | **Swap chain back buffer twin** | Created lazily on first use (no `CreateTexture2D` call). Tested only with one flip-model swap chain, 2 buffers, RGBA8 | Logged once | `ResizeBuffers` and multiple swap chains: test; drop twins with the old buffers (private data does that) and check the count in the log. |
| 7 | **`DYNAMIC` / `STAGING` textures with Map** | Copied row by row at Unmap; block-compressed and 3D textures are handled by pitch but not tested | Untested | Add a BC and a 3D case to d3d11smoke. |
| 8 | **`UpdateSubresource`, `CopySubresourceRegion`, `GenerateMips`, `ResolveSubresource`** | Forwarded with twins; should be correct | Untested | Add to d3d11smoke (and MSAA). AFR: see section D (GPU copies and `GenerateMips` run on the owner only). |
| 9 | **`ID3D11Fence`** (`Signal`/`Wait`, D3D11.4) | GPU1 does not wait/signal; only matters with multiple contexts or D3D12 interop | Counted | Twin fence on the shadow device; forward `Signal`/`Wait`. Rare in D3D11 games. |
| 10 | **CPU cost of double calls** | Every call runs twice on the app thread. Smoke test: about 6 % lower fps (~27 µs per frame for ~12 calls; broadcast mode, 2 runs each, so about the size of their noise. AFR mode without the frame copy showed no visible cost in the W15 empty-shader runs (DXVK 3.2 base, descriptor heaps on; 1067 and 1302 vs 1088 and 1082 fps); with the link or staging copy the CPU cost is large (371-412 fps). Not measured on a game). A game with 5,000 calls per frame could lose several ms | Measured on smoke only | Move the shadow forwarding to its own thread (queue the calls, like DXVK's CS thread), or record once and replay the CS chunks on both devices (plan section 2, step B). Measure on a game first. |

## B. GPU-written data that can differ between the GPUs

Broadcast assumes both GPUs compute bit-identical results from identical input. With two identical cards and the same driver that holds for normal rendering (and d3d11smoke shows it). It breaks where the result depends on execution order:

| # | Feature | Why it diverges | Plan |
|---|---|---|---|
| 11 | **UAV counters, `AppendStructuredBuffer`/`ConsumeStructuredBuffer`** | The order of appends depends on thread scheduling; counts match, element order may not | AFR: such buffers must be broadcast-written (writers run on both GPUs) and consumers must not depend on order; otherwise copy the buffer from the owner (step F). The verify CSV shows whether a title hits it. |
| 12 | **Atomics on floats / `InterlockedAdd` results used for indexing** | Float additions in a different order give different bits | Same as 11. |
| 13 | **Async/overlapping compute** | D3D11 has no async compute queue; DXVK may overlap work but keeps API order. Not a separate issue in D3D11 (it is in D3D12/vkd3d) | None needed for D3D11. |
| 14 | **Stream output** (`SOSetTargets`, `DrawAuto`) | Forwarded; the buffer filled size is per GPU but identical | Test with a SO title. |

## C. Not supported by the tee (unlikely in benchmarks)

| # | Feature | Today | Plan |
|---|---|---|---|
| 15 | Tiled resources (`UpdateTiles`, `CopyTiles`, `UpdateTileMappings`, `CopyTileMappings`, `ResizeTilePool`, `TiledResourceBarrier`) | Counted | Report tiled resources tier 0 in broadcast/AFR mode so games do not use them. |
| 16 | Shared resources (`OpenSharedResource*`, `OpenSharedFence`; creating a shared handle is silent) | Counted | Not mirrorable (another process owns them). AFR off for titles that need them, or GPU0-only content (launchers, overlays). |
| 17 | Vulkan interop (`ID3D11VkInteropDevice`, DXVK-specific) | Counted | Same as 16. |
| 18 | DXVK NVAPI extension context (`MultiDrawIndirect*`, `SetDepthBoundsTest`, `SetBarrierControl`, `LaunchCubinShaderNVX` / CUDA) | Counted | Forward the first four through the shadow context's extension interface (mechanical); CUDA cubin launches: not mirrorable, AFR off. |
| 19 | Video context (`VideoProcessorBlt`, in-game video through Media Foundation) | Counted; other video calls silent | Video playback is mostly menus/cutscenes: run the video frame on GPU0 and copy the output texture to GPU1 if it is sampled later, or treat as step F. |
| 20 | `CreateCounter` (vendor counters) | Counted | Return not supported in AFR mode. |
| 21 | `SwapDeviceContextState` | Counted | Mirror the state object and forward; rare (D3D10/11 mixed apps). |
| 22 | D3D10 / D3D10.1 games | D3D10 calls go through DXVK's D3D11 methods, so the outermost D3D11 call should be forwarded once | Untested; add a D3D10 case to d3d11smoke. |
| 23 | D3D11On12 / mixed D3D12 | Not covered (needs vkd3d-proton in the loop) | Out of scope. |
| 24 | DXVK HUD | Drawn by the presenter on GPU0 after the back buffer, so it does not affect the verify hash | None. |

## D. What AFR adds on top (step D/E as built in round 2)

AFR runs action calls (draws, dispatches, clears, `GenerateMips`, resolves, copies from GPU-writable sources) only on the GPU that owns the frame; state, uploads and Map/Unmap still run on both. Everything a GPU **writes** during a frame therefore exists only on that GPU. The rows below are what that breaks, most likely first. "Step F" is plan section 2's inter-frame dependency work.

| # | Pattern | What goes wrong in AFR | Plan |
|---|---|---|---|
| 25 | Render targets / UAVs read in a later frame: TAA and upscaler history, auto exposure, reflection/shadow caches, decals, GPU particles, `CopyResource(history, current)` | The next frame runs on the other GPU and reads its own **older** copy: flicker, ghosting, two particle systems | Step F v1: detect and log (below). v2: copy the resource through the link before the read, or mark it "broadcast" so its writers run on both GPUs. |
| 26 | `GenerateMips` at run time, render-to-texture once (menus, minimaps), level-load renders after the first present | Only one GPU has the result | Warm-up covers loading before the first present (`O2G_WARMUP`). Later loads: step F, or broadcast every action while the app shows a loading screen (detect: no present for N ms). |
| 27 | Copies from a DEFAULT resource without RT/DS/UAV/SO bind flags that was itself written by an owner-only copy | Classified as an upload (runs on both) but the source differs per GPU | Step F tracking also covers this (copy destination = written on that GPU only). |
| 28 | Frame boundary = `Present` | Two swap chains (editor/tool windows, some launchers) advance the frame twice per app frame; rendering without any present (benchmarks that render offscreen, then present once) stays in one frame | Count frames on the swap chain the app presents most; offscreen tools: AFR off. |
| 29 | Event queries run on both GPUs | An app waiting on an event now waits for both GPUs: correct, a little slower | Measure on a game; could wait on the owner only. |
| 30 | Present path (step E first version) | The app thread waits in `Present` for GPU1's frame (CPU wait), and the frame crosses host memory twice with a CPU copy | Replace with the link (FrameLink on DXVK's own devices): GPU-side wait, one host ring; needs `VK_EXT_external_memory_host`, `VK_KHR_external_semaphore_fd` (native) and back-buffer images shared with the copy queue family; plan section 7. |
| 31 | `ID3D11Fence`, deferred contexts, NVAPI extension calls (items 1, 9, 18) | Still not routed: in AFR they would run on GPU0 only, also in GPU1's frames | Same plans as above; deferred contexts first (multithreaded engines). |
| 32 | CPU cost | Every state call still runs twice on the app thread; Map/Unmap copies; step E's CPU wait | W11 (plan section 7): not visible for d3d11smoke's ~12 calls per frame; on shared GPUs (W11) step E's staging copy cost 4–17 ms wait + 7–10 ms copy per GPU1 frame at 2560x1440 and made AFR 0.89x; on an idle pair (W15; DXVK 3.2 base, descriptor heaps on) staging gives 1.23x and the link 1.21x of GPU1 alone (no-copy bound 1.28x), on our own smoke test, not a game, with no frame pacer in that build. Later: forwarding thread, or step B's CS-chunk replay, measured on a game. |

### Step F, version 1: detect, do not fix (recommended design for the tee)

The tee already sees every bind, so it can track, without touching DXVK internals:
- **Bound state shadow**: the RTVs, DSV and UAVs bound at each routed draw/dispatch, and the SRVs bound to each stage (the tee forwards these calls anyway; keep a copy of the arrays).
- **Writes**: at every action call that runs on GPU g in frame f, mark each bound RTV/DSV/UAV resource and every copy/resolve destination `writtenOn = g, frame = f`. A full overwrite (Clear of the whole view, `DiscardResource`/`DiscardView`, a full-size copy) resets the resource to "valid only on g"; a partial write keeps an "also needs the other GPU's part" flag.
- **Reads**: at every action call on GPU g, check every bound SRV (and UAV, which also reads): if its last write was on the other GPU and g has not overwritten it since, log once per resource: `O2G: GPU1 reads <format WxH, bind flags, usage> last written on GPU0 in frame f (n bytes)`, and count per frame.
- **Output**: a per-frame count in the verify CSV and a summary line at exit: how many resources per frame cross between GPUs and how many bytes. That number is the per-title "AFR safe?" answer, and the size tells whether copying is affordable on GPU1's link (about 7 GB/s at Gen4 x4: 1 ms per 7 MB).

**As built (fork `o2g/afr`, `O2G_DETECT=1`, afr mode only):** the tee reads the bound state from the primary context at every routed draw (VS/HS/DS/GS/PS SRVs, vertex and index buffers, RTVs, DSV, OM UAVs) and dispatch (CS SRVs and UAVs). It does not shadow the binds: the get calls are cheaper to get right, and this mode is for diagnosis, not speed. Clears and `CopyResource`/`ResolveSubresource` count as full overwrites. Draws into RTV/DSV/UAV, `CopySubresourceRegion`, `GenerateMips`, `ClearView` with rectangles and `CopyStructureCount` count as partial writes, so they also count as reads. `DiscardResource`/`DiscardView` drop the dependency. The first cross-GPU read of each resource is logged as `O2G: step F: GPUg reads <desc> (<KiB>) via <binding> in frame f; last written on GPUw in frame f'`. Every such read counts per frame (`cross_count,cross_bytes` columns in `O2G_VERIFY_CSV`), and a `step F detection summary` line is written at exit. The tracking logic is a GPU-free class (`src/d3d11/d3d11_o2g_detect.h`) with CPU tests (`tests/o2g/run.sh`: TAA-style history, clears, partial writes, broadcast writes, discard, reused addresses, a 100-frame AFR history case). Limits: it sees bindings, not shader use (a bound but unused SRV counts); a clear covers the whole resource even for one mip/layer view. `d3d11smoke --history` binds the previous frame as a texture to produce exactly one cross per frame for testing.

Version 2 then picks per resource: copy before the read (through the link, on GPU1's copy queue), or broadcast its writers, or give up AFR for the title.

## How to see which items a game hits

Run it with `O2G_AFR=broadcast O2G_VERIFY_CSV=<file>`: the DXVK log lists every counted feature once, the exit line gives `unmirrored calls N`, and the CSV shows the first frame where the GPUs disagree. Then `O2G_AFR=afr` with the same file: a game has no expected hashes, so compare GPU0's presented hash of each frame with the broadcast run's hash of the same frame (deterministic benchmarks only, e.g. a fixed camera path). Only on games without anti-cheat, headless, per the team rules.

## What to do next (recommendation, round 2)

1. **Step E with the link** (plan section 7): on shared GPUs (W11) the staging copy made AFR 0.89x against 1.84x without the copy; on an idle pair (W15; DXVK 3.2 base, descriptor heaps on) staging gives 1.23x and the link 1.21x of GPU1 alone (no-copy bound 1.28x), on our own smoke test, with no frame pacer in that build. Needs the fork to enable `VK_EXT_external_memory_host` (both GPUs), give the link a queue of its own (copy family queue 1), a second GPU0 graphics queue for presenting, and the back buffer images shared with the copy family. Under Wine it runs in the link's CPU-wait mode; first check that winevulkan exposes `VK_EXT_external_memory_host` to the Windows DLL.
2. **Step F version 1** (detection only, section D above), then run Unigine Heaven D3D11 (no anti-cheat, headless) in broadcast and AFR to get the first real list of resources that cross between GPUs per frame.
3. Small fixes found in this round: predication in AFR (item 5), deferred contexts (item 1) as soon as a test title uses them.
