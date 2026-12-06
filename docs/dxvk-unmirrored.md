# What the broadcast tee does not mirror correctly (W9)

Scope: the fork's `O2G_AFR=broadcast` mode (branch `o2g/afr`, design in `docs/dxvk-afr-plan.md` section 7). A second D3D11 device on GPU1 repeats every immediate-context call with twin objects; GPU0 presents. d3d11smoke passes (every frame equal on both GPUs). A real game uses more of D3D11. This list is what would go wrong, ordered by how likely a tier-1 benchmark (Unigine Heaven/Valley, simple D3D11 titles) hits it, and the plan for each.

"Counted" means the fork logs the call once by name (`O2G: ... not mirrored`) and the exit summary gives the total, so a game run shows which items it hits. "Silent" means nothing is logged today.

## A. Likely in ordinary games

| # | Feature | What goes wrong in broadcast | Today | Plan |
|---|---|---|---|---|
| 1 | **Deferred contexts** (`CreateDeferredContext*`, `FinishCommandList`, `ExecuteCommandList`) | Multithreaded engines record work there; GPU1 never sees it, so its frame misses draws | Counted ("deferred contexts") | Give each deferred context a twin deferred context on the shadow device and forward its calls the same way (`O2G_FORWARD` works per context); `FinishCommandList` links the two command lists; `ExecuteCommandList` forwards the twin list. Next step after a game that needs it. |
| 2 | **Map READ / readback** (staging copy, then `Map(READ)`) | Correct in broadcast: the app reads GPU0's data and GPU1's copy is simply not read. In AFR the frame's owner may be GPU1, so the data must come from the GPU that ran the copy | Not needed yet | Step D: remember which GPU ran the last write to each staging resource and Map that one (wait on that device); or put staging in host memory imported into both GPUs (step C, the link builder's paired allocator). |
| 3 | **`Map(WRITE_NO_OVERWRITE)` on big dynamic buffers** (vertex/index rings) | Correct, but at Unmap the **whole** buffer is copied to the twin because we do not know which bytes the app wrote. A 4 MB ring mapped 200 times a frame would copy 800 MB per frame | Silent (cost only) | Track written ranges: compare with a shadow copy only for pages written since the last Unmap (Wine has `GetWriteWatch`; native can use `mprotect`), or use the paired host allocator so both GPUs read the same memory and nothing is copied. Measure on a real game first. |
| 4 | **Queries: `GetData`** (occlusion, pipeline stats, timestamps, events) | `Begin/End` run on both GPUs; `GetData` reads GPU0 only. Occlusion counts and events are the same on both. Timestamps differ per GPU (own clocks) but the app sees one consistent set from GPU0 | OK for broadcast | AFR (step D): read from the frame's owner; timestamp pairs must come from one GPU; `TIMESTAMP_DISJOINT` should report disjoint when the pair spans GPUs. |
| 5 | **Predication** (`SetPredication`) | Each GPU uses its own occlusion result; with identical rendering they agree | OK | AFR: predicate from the GPU that rendered the query frame (one frame of lag, like SLI). |
| 6 | **Swap chain back buffer twin** | Created lazily on first use (no `CreateTexture2D` call). Tested only with one flip-model swap chain, 2 buffers, RGBA8 | Logged once | `ResizeBuffers` and multiple swap chains: test; drop twins with the old buffers (private data does that) and check the count in the log. |
| 7 | **`DYNAMIC` / `STAGING` textures with Map** | Copied row by row at Unmap; block-compressed and 3D textures are handled by pitch but not tested | Untested | Add a BC and a 3D case to d3d11smoke. |
| 8 | **`UpdateSubresource`, `CopySubresourceRegion`, `GenerateMips`, `ResolveSubresource`** | Forwarded with twins; should be correct | Untested | Add to d3d11smoke (and MSAA). |
| 9 | **`ID3D11Fence`** (`Signal`/`Wait`, D3D11.4) | GPU1 does not wait/signal; only matters with multiple contexts or D3D12 interop | Counted | Twin fence on the shadow device; forward `Signal`/`Wait`. Rare in D3D11 games. |
| 10 | **CPU cost of double calls** | Every call runs twice on the app thread. Smoke test: about 6 % lower fps (~27 µs per frame for ~12 calls). A game with 5,000 calls per frame could lose several ms | Measured on smoke only | Move the shadow forwarding to its own thread (queue the calls, like DXVK's CS thread), or record once and replay the CS chunks on both devices (plan section 2, step B). Measure on a game first. |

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

## D. What the AFR step adds on top

Broadcast makes both GPUs equal by doing everything twice. AFR (step D) skips the action calls (draws, dispatches, clears, GPU copies) on the GPU that does not own the frame, so every item above that is about *GPU-written* data (2, 4, 5, 11, 12, plus render targets that are not cleared every frame) turns into the inter-frame dependency problem of plan section 4. Plan: step F detection first (log which resources one GPU reads that only the other GPU wrote), then per resource copy or broadcast.

## How to see which items a game hits

Run it with `O2G_AFR=broadcast O2G_VERIFY_CSV=<file>`: the DXVK log lists every counted feature once, the exit line gives `unmirrored calls N`, and the CSV shows the first frame where the GPUs disagree. Only on games without anti-cheat, headless, per the team rules.
