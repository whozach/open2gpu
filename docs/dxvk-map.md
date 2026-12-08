# DXVK v3.2 code map for a two-GPU AFR fork (W3)

> This describes code in a fork that is not published yet.

Source: upstream DXVK tag `v3.2` (commit `1011dd97`), the base of our local fork branch `o2g/main`.
Paths are relative to DXVK's `src/`. `file:line` is the function start unless noted; line numbers are for v3.2 and will drift.
**[inferred]** = a conclusion, not stated in the code. Read-only study; spot-checked against the source (createDevice call, buffer Unmap, CB memory flags, BDA usage, push-data VA, `trackId`, `vkQueuePresentKHR`).
Plan built on this map: `docs/dxvk-afr-plan.md`.

---

## 1. Instance / adapter / device creation

**DxvkInstance (one per process)**
- `dxgi/dxgi_factory.cpp:12`: `static Singleton<DxvkInstance> g_dxvkInstance`. `DxgiFactory::DxgiFactory` (`:82`) acquires it. Every factory shares one VkInstance, and it can already see both GPUs.
- `dxvk/dxvk_instance.cpp:25` `DxvkInstance::DxvkInstance`: loads the config (`Config::getUserConfig` merged with the app config), builds `DxvkOptions`, then `initVulkanInstance` and `initAdapters`.
- `dxvk/dxvk_instance.cpp:287` `DxvkInstance::initAdapters`: calls `vkEnumeratePhysicalDevices` and wraps each device in `new DxvkAdapter`. It filters with `DxvkDeviceFilter::testAdapter`, then `stable_sort`s by type (discrete < integrated < virtual). `dxvk.hideIntegratedGraphics` truncates the list to the dGPUs. If there is exactly 1 dGPU and 1 iGPU, it calls `linkToDGPU` (display enumeration only, `dxvk_adapter.h:297`). Two dGPUs keep the Vulkan enumeration order within their rank.
- `dxvk/dxvk_instance.cpp:72/79/91`: `enumAdapters(i)`, `findAdapterByLuid`, `findAdapterByDeviceId`.
- `dxvk/dxvk_device_filter.cpp:18` `DxvkDeviceFilter::DxvkDeviceFilter`: reads env `DXVK_FILTER_DEVICE_NAME` (falls back to `dxvk.deviceFilter`) and env `DXVK_FILTER_DEVICE_UUID`. Either one disables CPU-device skipping. `:43` `testAdapter` does substring matching on the name and UUID. For AFR the filter has to leave both GPUs visible (or the fork needs its own selection logic).

**DxvkAdapter**
- `dxvk/dxvk_adapter.cpp:24` ctor: builds `DxvkDeviceCapabilities` and opens a D3DKMT adapter by LUID.
- `dxvk/dxvk_adapter.cpp:199` `DxvkAdapter::createDevice()`: tries normal mode, then "safe mode".
- `dxvk/dxvk_adapter.cpp:212` `createDevice(bool safeMode)`: queries features, extensions and queues from caps, calls `vkCreateDevice`, fetches the graphics/transfer/sparse `VkQueue`s via `getDeviceQueue` (`:10`), then `new DxvkDevice(...)` (`:305`). Calling this a second time on another adapter is the obvious way to get device #2.
- `dxvk/dxvk_device_info.cpp:695` `DxvkDeviceCapabilities::enableQueues`:
  - graphics = the first family with GRAPHICS|COMPUTE;
  - transfer = a TRANSFER-only family if one exists, else a compute-only family, else the graphics family;
  - sparse = the graphics family if it has SPARSE_BINDING, else any sparse family.
  - The `DxvkDeviceQueueSet` (graphics/transfer/sparse) is stored in `DxvkDevice::m_queues` (`dxvk_device.h:756`).
- `dxvk/dxvk_device_info.cpp:494` `disableUnusedFeatures`: picks the binding model per driver. It is **per-device**: descriptor heap is used on RADV/NVK/llvmpipe/ANV and on NV >= 595.84; descriptor buffer on some others; otherwise legacy sets. Two different GPUs/drivers can therefore end up on different binding models.
- `dxvk/dxvk_device_info.cpp:910`: `bufferDeviceAddress` is required (`ENABLE_FEATURE(vk12, bufferDeviceAddress, true)`).

**DxvkDevice**
- `dxvk/dxvk_device.cpp:8` ctor: stores instance, adapter, vkd and queues. It builds:
  - `m_objects` (`DxvkObjects`, `dxvk_objects.h:21`): memory allocator, sampler pool, pipeline manager, GPU event and query pools, `DxvkUnboundResources`, lazy meta blit/clear/copy/resolve/mipgen objects;
  - `m_submissionQueue` (`DxvkSubmissionQueue`, which starts 2 threads).
  - It also acquires `m_shaderCache = DxvkShaderCache::getInstance()` (a process singleton) and calls `determineShaderOptions()` (`:736`).
- Member list at `dxvk/dxvk_device.h:748-774`, including `m_statCounters` and `m_recycledCommandLists`.

**D3D11 / DXGI side**
- `d3d11/d3d11_main.cpp:18` `D3D11InternalCreateDevice`:
  - gets `DxvkAdapter` + `DxvkInstance` from the `IDXGIDXVKAdapter` (`dxgi/dxgi_adapter.cpp:392/397`); non-DXVK adapters fall back to LUID / device-ID / index 0;
  - **`dxvkAdapter->createDevice()` at `:69`, exactly one DxvkDevice**;
  - then `new D3D11DXGIDevice(pAdapter, nullptr, nullptr, dxvkInstance, dxvkAdapter, dxvkDevice, ...)` at `:95`.
- `d3d11/d3d11_main.cpp:110` `D3D11InternalCreateDeviceAndSwapChain` -> `:182` creates the device, then `dxgiFactory->CreateSwapChain`. `D3D11CreateDevice` (`:240`) and `D3D11CoreCreateDevice` (`:221`) both funnel here.
- `d3d11/d3d11_device.cpp:3768` `D3D11DXGIDevice::D3D11DXGIDevice`: holds `Rc<DxvkInstance>`, `Rc<DxvkAdapter>` and **`Rc<DxvkDevice> m_dxvkDevice`** (`d3d11_device.h:1003-1005`), and embeds `D3D11Device m_d3d11Device` plus the interop, video, reflex, 11on12 and swap-chain-factory sub-objects.
- `d3d11/d3d11_device.cpp:42` `D3D11Device::D3D11Device`:
  - copies `m_dxvkDevice` from the container (`const Rc<DxvkDevice>`, `d3d11_device.h:500`);
  - creates `m_initializer = new D3D11Initializer(this)` and `m_context = new D3D11ImmediateContext(this, m_dxvkDevice)`.
- More holders of `Rc<DxvkDevice>`:
  - `D3D11CommonContext::m_device` (`d3d11_context.h:788`);
  - `DxvkCsThread::m_device` / `m_context`;
  - `D3D11Initializer::m_device`;
  - `D3D11SwapChain::m_device`;
  - every `DxvkContext::m_device`;
  - `Presenter`, `Hud`, `DxvkSwapchainBlitter`.
  - Resources hold `DxvkBuffer` / `DxvkImage`, which keep a `vk::DeviceFn` and an allocator pointer from that device (`dxvk_buffer.cpp:9`).
- **Count: 1 DxvkDevice per D3D11 device, 1 DxvkContext + 1 CS thread per immediate context.**

---

## 2. Resource creation

**DxvkDevice factories** (`dxvk/dxvk_device.cpp`)
- `:223` `createBuffer` -> `new DxvkBuffer(this, info, m_objects.memoryManager(), memFlags)`. `:230` `createImage`, same pattern.
- `:237` `createSampler` -> `samplerPool().createSampler`.
- `:544/:553` `importBuffer` / `importImage` (11on12, swapchain images).
- `:250` `createSparsePageAllocator`.
- `:211` `createRawQuery`, `:203` `createGpuQuery`, `:198` `createGpuEvent`, `:217` `createFence`.
- There is **no `createImageView` / `createBufferView` on DxvkDevice**. Views come from:
  - `DxvkImage::createView` (`dxvk_image.cpp:262`);
  - `DxvkBuffer::createView` (`dxvk_buffer.cpp:109`).
  - D3D11 views call these: `d3d11_view_srv.cpp:73,180`, `d3d11_view_uav.cpp:55`, `d3d11_view_rtv.cpp:126,151,169`.

**DxvkBuffer storage / renaming**
- `dxvk/dxvk_buffer.cpp:9` ctor: registers with the allocator. It **unconditionally adds `SHADER_DEVICE_ADDRESS` usage** (`:30`), then `assignStorage(allocateStorage())`.
- `dxvk/dxvk_buffer.h:279` `allocateStorage(cache)` -> `DxvkMemoryAllocator::createBufferResource` (`dxvk_memory.cpp:978`). That suballocates from chunk-wide "global" buffers (alignment `GlobalBufferAlignment`), so each slice is `{VkBuffer, offset, mapPtr, gpuAddress}` (`dxvk_buffer.h:216-222`).
- `dxvk/dxvk_buffer.cpp:71` `DxvkBuffer::assignStorage`: swaps `m_storage`, refreshes `m_bufferInfo` (including `mapPtr` and `gpuAddress`), bumps `m_version` (which implicitly invalidates views), and returns the old allocation.
- `dxvk/dxvk_context.cpp:1307` `DxvkContext::invalidateBuffer`: CS-thread side of a discard. It calls `assignStorage`, tracks the old allocation in the cmdlist, `resetTracking()`, and dirties the descriptor/VB/IB/XFB state.
- `dxvk/dxvk_buffer.cpp:103` `canRelocate` (false if mapped, stable-address or sparse); `:125` `relocateStorage` (defrag).
- `dxvk/dxvk_context.cpp:9066` `relocateQueuedResources`: called from `endRecording`. It moves resources the allocator queued for defrag, using GPU copies.

**DxvkImage**
- `dxvk/dxvk_image.cpp:120` ctor, `:273` `allocateStorage`, `:352` `assignStorage`.
- The image also carries CPU-side **layout and initialization state**: `queryLayout` `:473`, `trackLayout` `:518`, `isInitialized` `:431`.
- `dxvk/dxvk_context.cpp:1359/1367` `invalidateImage` / `invalidateImageWithUsage`: discard path for images (D3D11 MAP_WRITE_DISCARD on DIRECT textures, back-buffer rotation).

**Memory allocator** (`dxvk/dxvk_memory.*`, `dxvk/dxvk_allocator.*`)
- `DxvkMemoryAllocator` (`dxvk_memory.h:1176`), one per device inside `DxvkObjects`. Sub-allocators: `DxvkPageAllocator` / `DxvkPoolAllocator` (`dxvk_allocator.h:22/219`).
- `dxvk_memory.cpp:1333` `createAllocationCache` gives a per-context local cache for small mapped allocations. `D3D11CommonContext` owns one (`m_allocationCache`) for DISCARD slices.
- `dxvk_memory.cpp:2857` `performTimedTasks`: runs every 500 ms from the submit thread (`dxvk_queue.cpp:196`). It does budget updates, frees empty chunks, and **defrag/eviction of device-local memory** (`:2879`).
- `dxvk_memory.cpp:2397` `lockResourceGpuAddress` pins an allocation. `:2411` `getBufferDeviceAddress` calls `vkGetBufferDeviceAddress`.

**DxvkSparse**
- `dxvk/dxvk_sparse.h:445` `DxvkPagedResource` is the base class of `DxvkBuffer` and `DxvkImage`. It holds the ref/use counts, cookie and trackId (see section 6).
- `DxvkSparsePageAllocator` + `DxvkContext::updatePageTable` (`dxvk_context.cpp:3019`) are driven by the D3D11 tiled APIs `UpdateTileMappings` (`d3d11_context.cpp:2911`) and `CopyTileMappings` (`:2778`).

**D3D11 side**
- `d3d11/d3d11_buffer.cpp:8` `D3D11Buffer::D3D11Buffer`:
  - maps bind flags to Vulkan usage;
  - calls `GetDXVKDevice()->createBuffer(info, GetMemoryFlags())` (`:109`) and caches `m_mapPtr = m_buffer->mapPtr(0)`;
  - TILE_POOL buffers get only a sparse page allocator (`:115`); stream-output buffers also get a counter buffer (`:378`).
- `d3d11/d3d11_buffer.cpp:325` `GetMemoryFlags`. **HOST_VISIBLE (directly mapped) buffers are:**
  - all DYNAMIC buffers;
  - all STAGING buffers;
  - DEFAULT buffers that are **constant buffers** or have CPUAccessFlags.
  - `cachedDynamicResources` turns these into cached system memory. `DetermineMapMode` (`:401`) gives DIRECT if HOST_VISIBLE, else NONE.
- `d3d11/d3d11_buffer.h:163` `D3D11Buffer::DiscardSlice(cache)`: `m_buffer->allocateStorage(cache)` and updates `m_mapPtr` **on the app thread**.
- `d3d11/d3d11_texture.cpp:11` `D3D11CommonTexture` ctor:
  - `DetermineMapMode` (`:558`) chooses NONE / BUFFER (DEFAULT + CPU access) / STAGING (buffer only, no image) / DYNAMIC (temporary staging buffer per Map) / DIRECT (linear host-visible image: 1-row images, video-like aspect ratios, >1 MiB).
  - Creates the image via `createImage` (`:243`) or `importImage` (`:245`).
  - Mapped buffers come from `CreateMappedBuffer` (`:842`, `createBuffer` at `:881`).
- `d3d11/d3d11_device.cpp:88` `D3D11Device::CreateBuffer` -> `new D3D11Buffer` (`:111`) + `m_initializer->InitBuffer` (`:114`). Textures follow the same pattern (`:161, :249, :336`).
- `d3d11/d3d11_initializer.cpp`:
  - `:30` `InitBuffer`: host-visible buffers use `InitHostVisibleBuffer` (`:146`), a **plain `memcpy`/`memset` into the mapped pointer on the app thread**. Others use `InitDeviceLocalBuffer` (`:116`): staging copy + `ctx->uploadBuffer`.
  - `:43` `InitTexture`: DIRECT textures use `InitHostVisibleTexture` (`:249`), a memcpy into the mapped linear image followed by `initImage`. Others use `InitDeviceLocalTexture` (`:159`): staging + `ctx->uploadImage` (`:221`).
  - `:357` `AllocStagingBuffer` creates a fresh HOST_VISIBLE buffer per upload, with a throttle.
  - `:417` `FlushCsChunkLocked` **injects into the immediate context's CS thread via the HighPriority queue** (`InjectCsChunk`). Init commands therefore run on the same `DxvkContext` as rendering.
  - `:333` `SyncSharedTexture` flushes and waits for shared textures.

---

## 3. Upload paths (who writes GPU-visible memory from the app thread)

**Immediate context Map/Unmap** (`d3d11/d3d11_context_imm.cpp`)
- `:286` `Map` dispatches to `MapBuffer` / `MapImage`. `:311` `Unmap` **does nothing for buffers**; it only calls `UnmapImage` for textures. **There is no hook at buffer Unmap time today.**
- `:329` `MapBuffer`:
  - WRITE_DISCARD: `DiscardSlice(&m_allocationCache)`, returns `mapPtr` of the **new slice**, then `EmitCs(invalidateBuffer)`.
  - NO_OVERWRITE: returns `GetMapPtr()` of the current slice with no sync at all.
  - WRITE / READ_WRITE: may promote to discard + CPU `memcpy` preserve (`:378-412`) when the GPU only reads. Otherwise `WaitForResource` and the current pointer.
  - READ: `WaitForResource` (waits for GPU writes), then the pointer.
  - **In every case the app writes straight into HOST_VISIBLE GPU memory owned by one VkDevice.**
- `:432` `MapImage`:
  - DIRECT: the image memory itself is mapped; discard goes through `DiscardStorage` + `invalidateImage`.
  - BUFFER / DYNAMIC / STAGING: a host-visible `DxvkBuffer` per subresource is mapped. BUFFER mode with DEFAULT usage first does `ReadbackImageBuffer` (`:665`, GPU `copyImageToBuffer`).
- `:630` `UnmapImage`: for BUFFER / DYNAMIC modes, `UpdateDirtyImageRegion` (`:689`) emits `copyBufferToImage` from the mapped buffer. **This is a CS-side upload, so it could be replayed per device.**
- `:740` `UpdateMappedBuffer`: discard (or no-overwrite) + **`memcpy` on the app thread**.
- `:879` `WaitForResource`: `isInUse` check -> `ExecuteFlush` + `DxvkDevice::waitForResource`.

**UpdateSubresource** (`d3d11/d3d11_context.cpp`)
- `:969/:1010` `UpdateSubresource` / `UpdateSubresource1` -> `:5793` `UpdateResource`.
- Buffers with DIRECT map mode (all CBs, dynamic, staging) go to **`UpdateMappedBuffer` (app-thread memcpy)** at `:5818/:5839`.
- Otherwise `:5594` `UpdateBuffer`:
  - <=64 B: inline data in the CS chunk -> `ctx->updateBuffer` (vkCmdUpdateBuffer, `dxvk_context.cpp:2688`);
  - larger: `AllocStagingBuffer` + memcpy (app thread, into a host-visible staging buffer) -> `ctx->copyBuffer`.
- Textures: `:5652` `UpdateTexture` packs into the staging buffer (app thread), then `:5707` `UpdateImage` -> `ctx->copyBufferToImage` or `copyPackedBufferImage`.
- `:3192` `AllocStagingBuffer` -> `DxvkStagingBuffer::alloc` (`dxvk/dxvk_staging.cpp`): a ring of HOST_VISIBLE buffers created with `m_device->createBuffer`, reset per flush (`ResetStagingBuffer`, `d3d11_context.cpp:5002`).

**Copies**: `d3d11_context.cpp:365` `CopyResource`, `:253/:286` `CopySubresourceRegion(Base)` -> `:4213` `CopyBuffer` (`ctx->copyBuffer` / `copyBufferRegion`) and `:4259` `CopyImage`. All are GPU-side and CS-recorded.

**DxvkContext upload primitives** (`dxvk/dxvk_context.cpp`)
- `:2713` `uploadBuffer`: records into **`DxvkCmdBuffer::SdmaBuffer`** (transfer-queue cmd buffer) and tracks the src as Read and the dst as Write.
- `:2742` `uploadImage` -> `uploadImageHw` (`:6073`) / `uploadImageFb` (`:6041`).
- `:2688` `updateBuffer` (vkCmdUpdateBuffer, out-of-order in InitBuffer if possible).
- `:933` `initBuffer`, `:989` `initImage`.

**App-thread writes into device memory (must reach BOTH devices):**
1. `MapBuffer` pointers (DISCARD, NO_OVERWRITE, WRITE) for every host-visible D3D11 buffer. No Unmap hook.
2. `MapImage` on DIRECT textures (linear host-visible image) and on BUFFER / DYNAMIC / STAGING mapped buffers. For BUFFER / DYNAMIC the GPU copy at Unmap is CS-side, but the CPU bytes sit in one device's buffer.
3. `UpdateMappedBuffer` (UpdateSubresource on any DIRECT buffer, including DEFAULT constant buffers).
4. `D3D11Initializer::InitHostVisibleBuffer` / `InitHostVisibleTexture` memcpy, and the memcpy into initializer staging buffers.
5. `DxvkStagingBuffer` memcpy for `UpdateBuffer` / `UpdateTexture`. The bytes land in one device's staging buffer; the CS lambda only captures that `DxvkBufferSlice`.
6. Deferred contexts: `D3D11DeferredContext::MapBuffer` (`d3d11_context_def.cpp:273`) `AllocSlice` + returns mapPtr. Same problem.
7. `DxvkUnboundResources::createBuffer` memsets a mapped null buffer (`dxvk_unbound.cpp`), once per device, which is fine.

---

## 4. Recording and submission

**D3D11 -> CS thread**
- `d3d11/d3d11_context_imm.cpp:15` `D3D11ImmediateContext` ctor:
  - `m_csThread(Device, Device->createContext())`: one `DxvkContext` per device, executed by the "dxvk-cs" thread;
  - `m_submissionFence` (`sync::CallbackFence`) and `m_stagingBufferFence`;
  - the first chunk calls `ctx->beginRecording(cDevice->createCommandList())`.
- `d3d11/d3d11_context.h:1203` `EmitCs` (lambda into `m_csChunk`), `:1221` `EmitCsCmd` (with inline data), `:1238` `FlushCsChunk`.
- `d3d11_context_imm.cpp:933` `EmitCsChunk`: `FlushInitCommands`, then `m_csThread.dispatchChunk`, which returns `m_csSeqNum`.
- `:923` `InjectCsChunk` is used by the initializer and swap chain (HighPriority queue).
- `dxvk/dxvk_cs.cpp:117` `DxvkCsThread::dispatchChunk` (ordered queue, throttled at 256 chunks), `:137` `injectChunk`, `:169` `synchronize(seq)`, `:196` `threadFunc` (drains high-priority first, then `chunk->executeAll(m_context)`).
- `dxvk/dxvk_cs.cpp:20` `DxvkCsChunk::executeAll`: SingleUse chunks (immediate context) **destroy each command after executing it**. Multi-use chunks (deferred-context command lists, flag 0 at `d3d11_context_def.cpp:10`) can be re-executed. Replaying immediate chunks on 2 contexts needs a flag change, and every lambda captures device-specific `Rc<DxvkBuffer/Image/...>`.

**Flush**
- `d3d11_context_imm.cpp:1068` `ConsiderFlush`: heuristic via `m_flushTracker`.
- `:1082` `ExecuteFlush`:
  - throttles at `MaxNumQueuedCommandBuffers`;
  - `ApplyDirtyNullBindings`;
  - emits `ctx->signal(m_submissionFence, id)`, `ctx->signal(m_stagingBufferFence, bytes)` and `ctx->flushCommandList(label, submissionId)`;
  - `FlushCsChunk`; optional `waitForSubmission`; `ResetStagingBuffer`; `NotifyContextFlush`.
- `:1206` `RequestFlush` (ID3D11DeviceContext::Flush, `:166`).
- `:1153` `ThrottleAllocation`, `:1173` `ThrottleDiscard`: staging and discard memory throttling against `m_stagingBufferFence`.
- `:852` `SynchronizeCsThread`, `:864` `SynchronizeDevice` (`waitForIdle`).

**DxvkContext recording** (`dxvk/dxvk_context.cpp`)
- `:13` ctor:
  - picks `DxvkResourceDescriptorHeap` (descriptor heap or descriptor buffer) or `DxvkDescriptorPool` (legacy), per device;
  - creates `m_trackingFence = createFence()` (a timeline semaphore, `:79`).
- `:91` `beginRecording`: `m_trackingId += 1` per command list. `:113` `endRecording` (`relocateQueuedResources`, `finalize`). `:128` `endFrame` (`m_frameCount++`).
- `:140` `flushCommandList`: waits/signals `m_trackingFence`, sets the descriptor sync handle, `m_device->submitCommandList(endRecording(), id)`, then `beginRecording(new cmdlist)`.
- `:9285/:9336` `beginCurrentCommands` / `endCurrentCommands`.

**DxvkCommandList / submission**
- `dxvk/dxvk_cmdlist.cpp:248` `DxvkCommandList::submit`. Per sub-submission it:
  - binds sparse on the sparse queue, waiting on and signalling the graphics/transfer timelines;
  - runs SDMA cmd buffers on the **transfer queue** (if dedicated), signalling the transfer timeline;
  - makes the graphics submission wait on the WSI acquire semaphore;
  - submits InitBarriers / InitBuffer / ExecBuffer on the **graphics queue**, signalling the graphics timeline plus WSI present and user semaphores;
  - for `syncSdma`, makes the transfer queue wait on graphics.
- `dxvk/dxvk_device.cpp:610` `DxvkDevice::submitCommandList` -> `m_submissionQueue.submit`, and merges the cmdlist stat counters.
- `dxvk/dxvk_queue.cpp:6` `DxvkSubmissionQueue` ctor creates 2 timeline semaphores (`graphics`, `transfer`) and threads `dxvk-submit` (`submitCmdLists`, `:126`) and `dxvk-queue` (`finishCmdLists`, `:201`).
  - `submitCmdLists` calls `cmdList->submit` (`:155`) **or `presenter->presentImage` (`:159`)**, signals `m_submitTimeline`, and runs `performTimedTasks`.
  - `finishCmdLists` does `vkWaitSemaphores` on both timelines (`:241`), `notifyObjects` (`:270`, which releases tracked refs, so `isInUse` drops), then recycles the cmdlist.
- `dxvk_device.cpp:628` `waitForSubmission`, `:633` `waitForFence`, `:649` `waitForResource` (spins `synchronizeUntil(!isInUse)`), `:667` `waitForIdle`.

**Fences / signals**
- `dxvk/dxvk_fence.cpp:6` `DxvkFence` (a VkSemaphore timeline, shareable via Win32 handle, with a waiter thread). Used by `ID3D11Fence` and keyed mutexes.
- `util/sync/sync_signal.h:89/134` `sync::Fence` / `CallbackFence` are CPU-side. They are signalled from the CS thread via `DxvkContext::signal` (`dxvk_context.cpp:3175`) and handed to the cmdlist so the completion thread signals them **[inferred from `notifyObjects`]**.
- `d3d11_context_imm.cpp:178/202` `Signal` / `Wait` (ID3D11Fence) -> `ctx->signalFence` / `waitFence`.

**Resource tracking**: see section 6. `DxvkCommandList::track(...)` is at `dxvk_cmdlist.h:316-363`.

**Queries / readback**
- `d3d11/d3d11_query.cpp:6` `D3D11Query` ctor. EVENT uses `createGpuEvent`; others use `createGpuQuery`.
- `:189/:205` `Begin` / `End` (`ctx->signalGpuEvent`, `writeTimestamp`, `beginQuery` / `endQuery`). `:244` `GetData` uses `DxvkEvent::test` (`dxvk_gpu_event.cpp:40`, `vkGetEventStatus`) or `DxvkQuery::getData` (`dxvk_gpu_query.cpp:31`, `vkGetQueryPoolResults` at `:96`).
- `dxvk_gpu_query.cpp:75` `DxvkQuery::addGpuQuery`: one D3D11 query may span several cmdlists, and results are accumulated.
- `d3d11/d3d11_query.cpp:344` `GetTimestampQueryFrequency` uses **this device's** `timestampPeriod`.
- `d3d11_context_imm.cpp:75` `GetData` calls `ConsiderFlush` if not ready; `:117/:135` `Begin` / `End` emit to CS.
- Readback is `MapImage` / `MapBuffer` with READ on STAGING resources. The data was written by a GPU copy (`copyImageToBuffer` / `copyBuffer`) recorded on the current `DxvkContext`. `WaitForResource` waits on **that device's** `isInUse(Write)`.

---

## 5. Presentation

- `dxgi/dxgi_swapchain.cpp:344` `DxgiSwapChain::PresentBase`: applies `dxgi.syncInterval`, does HDR / frame-rate updates, then `m_presenter->Present(...)` (`:370`). `m_presenter` is the `IDXGIVkSwapChain` = `D3D11SwapChain`.
- `d3d11/d3d11_device.cpp:3685` `DXGIVkSwapChainFactory::CreateSwapChain` -> `new D3D11SwapChain(m_container, m_device, pSurfaceFactory, pDesc)`.
- `d3d11/d3d11_swapchain.cpp:61` ctor: `m_device = pDevice->GetDXVKDevice()`, then `CreateFrameLatencyEvent`, `CreatePresenter`, `CreateBackBuffers`, `CreateBlitter`.
- `:256` `Present`: checks device status; `PresentImage`; then **`SyncFrameLatency` always**.
- `:444` `PresentImage` (app thread):
  1. `EndFrame` + `ExecuteFlush`;
  2. `m_presenter->acquireNextImage(sync, backBuffer)` (`:461`, **app thread**);
  3. `m_frameId++`;
  4. `EmitCs` lambda (`:526`): `hud->update`, `ensureImageCompatibility`, `beginExternalRendering`, `blitter->present(...)`, `ctx->endFrame()`, `ctx->synchronizeWsi(sync)` (`dxvk_context.h:87`, sets WSI semaphores on the cmdlist), `ctx->flushCommandList` (`:563`), `cDevice->presentImage(...)` (`:565`);
  5. `RotateBackBuffers` (`:577`, swaps storage between sequential back buffers via `invalidateImage`).
- `:628` `CreateBackBuffers`: `new D3D11Texture2D(m_parent, this, &desc, dxgiUsage)`, so back buffers are ordinary D3D11 textures on **the D3D11 device's single DxvkDevice**. They are initialised via `InjectCs(HighPriority, initImage)`.
- `:607` `CreatePresenter`: `new Presenter(m_device, m_frameLatencySignal, desc, surfaceCreateCallback)`. The surface is created with `cAdapter->vki()->instance()` / `cAdapter->handle()`.
- `:713` `SyncFrameLatency`: `m_frameLatencySignal->wait(m_frameId - GetActualFrameLatency())`. `:726` `GetActualFrameLatency` takes the min of DXGI max latency (`D3D11DXGIDevice::GetMaximumFrameLatency`), `dxgi.maxFrameLatency` (`m_frameLatencyCap`) and BufferCount.
- `dxvk/dxvk_presenter.cpp:19` `Presenter` ctor:
  - `:82` `acquireNextImage` (vkAcquireNextImageKHR on `m_vkd`);
  - `:673` `createSwapChain` (`vkCreateSwapchainKHR` `:925`; swap images wrapped with `m_device->importImage` `:964`);
  - `:1914` `createSurface`.
- `dxvk/dxvk_presenter.cpp:189` `Presenter::presentImage`: **`vkQueuePresentKHR(m_device->queues().graphics.queueHandle)` at `:292`**, called from `DxvkSubmissionQueue::submitCmdLists` (`dxvk_queue.cpp:159`) on the **`dxvk-submit` thread**. After a successful present it pre-acquires the next image (`:343`, same thread). `:366` `signalFrame` is called from `finishCmdLists` and drives the frame-latency `CallbackFence`. `:2134` `runFrameThread` is the "dxvk-frame" thread for present-wait.
- `dxvk/dxvk_device.cpp:589` `DxvkDevice::presentImage` queues a present entry and increments `QueuePresentCount`, which `getCurrentFrameId` (`:573`) reads.
- `dxvk/dxvk_swapchain_blitter.cpp:13` ctor (per device: pipelines, sampler, gamma/cursor/HUD images); `:32` `present` draws the back buffer into the swap image on the given cmdlist.

---

## 6. Hazard / state tracking

- `dxvk/dxvk_access.h:17` `enum DxvkAccess { None, Read, Write, Move }`. `:87` `DxvkObjectTracker` is the per-cmdlist list of refs released on completion.
- `dxvk/dxvk_sparse.h:445` `DxvkPagedResource`:
  - `m_useCount` packs one counter per access with 20 bits each (`getIncrement`, `:~760`); `acquire` / `release`;
  - `:523` `isInUse(access)`: true while any cmdlist holding that access ref is not yet complete;
  - `:568` `trackId(id, access)` stores `(id<<1) | isWrite` and only increases. **For the current cmdlist the LSB therefore says whether the resource was written at least once** (a read after a write does not clear it);
  - `:554` `getTrackId`, `:587` `isTracked`, `:599` `resetTracking` (on rename);
  - `:620` `trackGfxStores` / `:609` `hasGfxStores`: sticky "ever written by graphics UAV / XFB".
  - `cookie()` is a process-unique id (`s_cookie`).
- `dxvk/dxvk_cmdlist.h:348-363` `DxvkCommandList::track(obj, access)`: `if (obj->trackId(m_trackingId, access)) m_objectTracker.track<DxvkResourceRef>(obj, access)`. **This is the single choke point where every resource used by a cmdlist is recorded with Read/Write.** It is the natural hook for building per-frame written-sets for AFR.
- Write-tracking call sites in `dxvk_context.cpp`:
  - render targets `:6551` (`renderPassBindFramebuffer`);
  - copies / uploads `:2738`, `:4904`, `:6115`;
  - XFB `:6630`, `:7909`;
  - `acquireResources` batch `:9817` / `:9862` (Write if the access mask has write bits);
  - descriptor bindings via `trackBufferViewBinding` / `trackImageViewBinding` (`dxvk_context.h:2233/2247`), which pick Write for writable bindings with write access;
  - page tables `:3106`.
  - The `Move` access (`:8792`, `:8800`) is used for relocation.
- `dxvk/dxvk_barrier.h:198` `DxvkBarrierTracker`: a per-context hash + RB-tree of `DxvkAddressRange` (`:104`: `resource` = `getResourceId()` 48-bit, byte range or subresource range) with Read/Write. It is **cleared at every `flushBarriers`** (`dxvk_context.cpp:10377`), so it only holds pending unsynchronised accesses, **not frame history**.
- `dxvk/dxvk_barrier.h:300` `DxvkBarrierBatch` collects `VkMemoryBarrier2` / `VkImageMemoryBarrier2` per cmd buffer (`m_sdmaBarriers`, `m_initBarriers`, `m_execBarriers`).
- `dxvk_context.cpp`: `:10199-10318` `accessBuffer*`, `:9955-10142` `accessImage*` (insert into the tracker), `:10394` `resourceHasAccess`, `:8428` `checkResourceHazards`, `:8558/:8576` compute/graphics hazard checks, `:9927` `syncResources` = `acquireResources` (`:9754`) + `releaseResources` (`:9884`), `:10518-10686` `prepareOutOfOrderTransfer/Transition` (decide whether a copy can go to the Init/SDMA buffers).
- D3D11-side sequence numbers: `D3D11ImmediateContext::TrackBufferSequenceNumber` / `TrackTextureSequenceNumber` (`d3d11_context_imm.cpp:952/942`) and `D3D11CommonContext::TrackResourceSequenceNumber` (`d3d11_context.cpp:5572`). Only resources with `HasSequenceNumber()` (mappable ones) record the CS chunk sequence for Map sync.
- **Per-frame written-vs-read [inferred]:** nothing persists a per-frame write set today. The cheapest source is to hook `DxvkCommandList::track` / `DxvkPagedResource::trackId` for `access >= Write` and accumulate cookies per frame (frame boundary = `DxvkContext::endFrame`). `hasGfxStores` is sticky, so it is not useful per frame.

---

## 7. State tied to one device

- **Pipelines**:
  - `dxvk/dxvk_pipemanager.cpp:176` `DxvkPipelineManager`, one per device. Workers at `:8`, thread count from `numCompilerThreads` at `:90`.
  - `dxvk_device.cpp:578/583` `registerShader` / `requestCompileShader`.
  - The shader IR cache is a **process singleton**: `dxvk/dxvk_shader_cache.cpp:671` `DxvkShaderCache::getInstance`, path from `DXVK_SHADER_CACHE_PATH` `:613`, disabled with `DXVK_SHADER_CACHE=0` (`dxvk_device.cpp:38`). It is device-agnostic IR and probably shareable **[inferred]**.
  - `determineShaderOptions` (`dxvk_device.cpp:736`) is per-device, so the SPIR-V and pipelines must be built per device.
  - D3D11 shader objects are deduplicated in `D3D11Device::m_shaderModules` (`d3d11_device.h:517`).
- **Descriptors**:
  - `DxvkResourceDescriptorHeap` (`dxvk_descriptor_heap.cpp:42/112`) is a HOST_VISIBLE DxvkBuffer heap whose `gpuAddress` gets bound (`dxvk_cmdlist.cpp:991` `bindDescriptorBuffers`; heap variant `:980`).
  - Sampler heap: `DxvkSamplerDescriptorHeap` (`dxvk_sampler.cpp:172`).
  - Legacy: `DxvkDescriptorPool` (`dxvk_descriptor_pool.cpp:34`).
  - `DxvkDescriptorCopyWorker` thread (`dxvk_descriptor_worker.cpp:105`) writes raw descriptors, including **raw BDA values** (`:155`, `:187`, `:216-217`).
  - `DxvkImageView::getDescriptor` (`dxvk_image.h:956`) caches **driver-encoded descriptor bytes** (`DxvkDescriptor`, `dxvk_descriptor.h:26`, 256 B) per view.
- **Samplers**: `DxvkSamplerPool` (`dxvk_sampler.cpp:501`, `createSampler` `:535`) hands out a per-pool `samplerIndex` that is baked into push data (`dxvk_context.cpp:7570`; other `samplerIndex` uses at `:3437`, `:5296`, `:5394`). `D3D11SamplerState` holds one `Rc<DxvkSampler>` (`d3d11_sampler.cpp:61`).
- **BDA baked into commands**:
  - `DxvkContext::updatePushDataBindings` (`dxvk_context.cpp:7520`) memcpys `slice.getSliceInfo().gpuAddress` into push constants (`:7541`, `:7547`); also `:5393` (`atomicCounterVa`).
  - Heap / buffer descriptors are built from `gpuAddress` (`dxvk_cmdlist.cpp:670`, `:758`; `dxvk_context.cpp:7386`).
  - Exported to the app: `D3D11VkInteropBuffer::GetVulkanBufferInfo` (`d3d11_buffer.cpp:483`), `D3D11DeviceExt::GetResourceHandleGPUVirtualAddressAndSizeNVX` (`d3d11_device.cpp:3081`).
  - Pinning: `ensureBufferAddress` (`dxvk_context.cpp:1348`).
- **Interop / sharing**:
  - `D3D11VkInterop::GetVulkanHandles` / `GetSubmissionQueue` / `LockSubmissionQueue` (`d3d11_interop.cpp:40/59/95`) expose the single VkDevice / VkQueue.
  - `d3d11_cuda.*` (NVX binary import, `CubinShaderWrapper`) is per device.
  - Shared resources: `D3D11Device::OpenSharedResource*` (`d3d11_device.cpp:1443/1530`), `D3D11CommonTexture` export plus `DxvkKeyedMutex` (`d3d11_texture.cpp:253`), and D3DKMT handles from `adapter->kmtLocal()` (`dxvk_device.cpp:28`).
- **Singletons per device**: `DxvkObjects` (`dxvk_objects.h:21`) holds memory, samplers, pipelines, event/query pools, `DxvkUnboundResources` (`dxvk_unbound.cpp`: null buffer and sampler, lazily created) and the meta objects. `DxvkCheckpointBuffer`, `m_statCounters`, `m_recycledCommandLists`.
- **HUD**: `hud::Hud::createHud(device)` (`dxvk/hud/dxvk_hud.cpp:59`), created by `D3D11SwapChain::CreateBlitter` (`d3d11_swapchain.cpp:698`). It reads stats from one device. Config: `DXVK_HUD` (`hud/dxvk_hud_item.cpp:31`) or `dxvk.hud`.
- **Stats / frame id**: `DxvkDevice::getStatCounters` (`dxvk_device.cpp:506`); `getCurrentFrameId` = present count (`:573`).
- **Process-global**: `g_dxvkInstance` (`dxgi_factory.cpp:12`), the shader cache, and `DxvkPagedResource::s_cookie`.

---

## 8. Config knobs

- Config loading: `util/config/config.cpp:1754` `Config::getUserConfig` (`DXVK_CONFIG_FILE`, `DXVK_CONFIG`) and `:1728` `getAppConfig`. They are merged in `DxvkInstance` ctor (`dxvk_instance.cpp:32-34`).
- `dxvk/dxvk_options.cpp`:
  - `dxvk.numCompilerThreads` (`:8`)
  - `dxvk.enableDescriptorHeap` (`:10`) / `enableDescriptorBuffer` (`:11`)
  - `dxvk.hud` (`:21`)
  - `dxvk.hideIntegratedGraphics` (`:23`)
  - `dxvk.deviceFilter` (`:27`)
  - `dxvk.enableMemoryDefrag` (`:7`)
  - `dxvk.enableNvCudaInterop` (`:16`)
  - `dxvk.maxMemoryBudget` (`:31`)
  - `dxvk.tilerMode` (`:29`)
- Env:
  - `DXVK_FILTER_DEVICE_NAME` / `DXVK_FILTER_DEVICE_UUID` (`dxvk_device_filter.cpp:21-22`)
  - `DXVK_LOG_LEVEL` (`util/log/log.cpp:155`), `DXVK_LOG_PATH` (`:125`)
  - `DXVK_HUD` (`hud/dxvk_hud_item.cpp:31`)
  - `DXVK_DEBUG` (`dxvk_instance.cpp:168`)
  - `DXVK_SHADER_CACHE` (`dxvk_device.cpp:38`) and `DXVK_SHADER_CACHE_PATH` (`dxvk_shader_cache.cpp:613`)
  - `DXVK_HDR` (`dxgi_options.cpp:238`)
- `dxgi/dxgi_options.cpp`: `dxgi.customVendorId` / `customDeviceId` / `customDeviceDesc` (`:207-209`; applied in `DxgiAdapter::GetAdapterDesc`, `dxgi_adapter.cpp:410-414`), `dxgi.maxDeviceMemory` (`:212`), `dxgi.syncInterval` (`:217`), `dxvk/dxgi.maxFrameRate` (`:215`), `dxgi.hideNvidiaGpu` / `hideAmdGpu` / `hideIntelGpu` (`:225-236`).
- `d3d11/d3d11_options.cpp`:
  - `dxgi.maxFrameLatency` (`:28`): important for AFR pacing
  - `d3d11.enableContextLock` (`:26`)
  - `d3d11.reproducibleCommandStream` (`:30`; also disables the submission timeout, `d3d11_device.cpp:57`)
  - `d3d11.disableDirectImageMapping` (`:31`; forces DYNAMIC instead of DIRECT texture mapping)
  - `d3d11.ignoreExplicitFlush` (`:32`)
  - `d3d11.cachedDynamicResources` (`:37`)
  - `dxgi.deferSurfaceCreation` (`:27`)
  - `d3d11.exposeDriverCommandLists` (`:29`)

---

## Risk list for AFR

1. **Mapped buffers written directly by the app.** `MapBuffer` returns raw `mapPtr`s for DISCARD, NO_OVERWRITE and WRITE (`d3d11_context_imm.cpp:329`), and `Unmap` is a no-op for buffers (`:311`). Mirroring needs a CPU shadow plus copy at Unmap, a forced-sync point, or treating the data as owned by the frame's device. NO_OVERWRITE means partial writes into a buffer the *other* GPU may be reading.
2. **`UpdateSubresource` on constant buffers is a memcpy, not a GPU op.** All DEFAULT CBs are HOST_VISIBLE (`d3d11_buffer.cpp:337-341`) and go through `UpdateMappedBuffer` (`d3d11_context.cpp:5818`). Without a fix, per-draw CB updates are invisible to device 1.
3. **Discard renaming is decided on the app thread against one allocator.** `DiscardSlice` / `DiscardStorage` allocate from device 0's allocator before the CS lambda runs. With two devices each D3D11 resource needs a pair of slices, and `invalidateBuffer` must be applied per device.
4. **CS chunks capture device objects and are single-use.** Lambdas hold `Rc<DxvkBuffer/Image/Sampler/View>` from one device, and SingleUse chunks are destroyed while executing (`dxvk_cs.cpp:20`). AFR needs either two resource objects per D3D11 resource selected at emit time, or a translation layer at execute time.
5. **Buffer device addresses differ per device and are baked in.** BDA is enabled on every buffer (`dxvk_buffer.cpp:30`). `gpuAddress` goes into push data (`dxvk_context.cpp:7541`), descriptor heap/buffer writes (`dxvk_descriptor_worker.cpp:155-217`) and app-visible APIs (`d3d11_buffer.cpp:483`, NVX VA `d3d11_device.cpp:3081`). Nothing recorded on one device can be replayed on the other, and app-held VAs cannot be mirrored.
6. **Descriptor bytes, sampler indices and the binding model are per device.** `DxvkImageView::getDescriptor` caches driver-encoded bytes. Sampler indices come from a per-device pool. Descriptor heap vs buffer vs legacy is chosen per driver (`dxvk_device_info.cpp:494`), so two different GPUs may use different code paths in the same `DxvkContext` class.
7. **Timeline, fence and frame-latency logic assume one queue.** `ExecuteFlush` submission IDs, `m_submissionFence`, `m_stagingBufferFence`, `waitForSubmission`, `MaxNumQueuedCommandBuffers` throttling, `DxvkContext::m_trackingFence` / `m_trackingId`, and `D3D11SwapChain::m_frameLatencySignal` (signalled via `Presenter::signalFrame` on one device) are all single-timeline. AFR needs per-device timelines plus a cross-device CPU wait before handing off.
8. **`isInUse` / `WaitForResource` only know one device.** Map sync (`d3d11_context_imm.cpp:879`), `DxvkDevice::waitForResource` and the discard-preserve heuristics read one `m_useCount`. A resource being read by GPU1 while GPU0 is idle would be reported as free.
9. **Queries and readbacks return one GPU's result.** `D3D11Query::GetData` reads `vkGetQueryPoolResults` / `vkGetEventStatus` on the device the query was recorded on. Occlusion and timestamp values are per GPU, and `GetTimestampQueryFrequency` uses one device's `timestampPeriod` (`d3d11_query.cpp:344`). Staging READ maps return whatever device executed the copy, so a copy recorded in frame N lands on GPU N%2.
10. **The swap chain image and presenter live on one device.** The `Presenter` (`vkCreateSwapchainKHR`, `vkQueuePresentKHR` on the graphics queue, `dxvk_presenter.cpp:292`), acquire semaphores (`synchronizeWsi`) and the blitter and HUD are on `m_device`. Frames from device 1 need a cross-device copy into device-0 memory (external memory or host staging) before the blit in the `PresentImage` CS lambda (`d3d11_swapchain.cpp:526`).
11. **Back buffers are ordinary D3D11 textures with rotation.** `CreateBackBuffers` (`d3d11_swapchain.cpp:628`) and `RotateBackBuffers` (`:577`, storage swap via `invalidateImage`) need mirrored per-device images. Frame N's back buffer on device 1 must be the image that is transferred.
12. **Inter-frame dependencies are invisible.** No per-frame written-set is kept. `DxvkBarrierTracker` is cleared per barrier flush, and `hasGfxStores` is sticky. Anything rendered in frame N and read in N+1 (TAA history, shadow caches, GPU particles, UAV counters, stream-out counters) silently diverges unless a write-set is accumulated (hook `DxvkCommandList::track`, `dxvk_cmdlist.h:348`) and copied across.
13. **Per-resource CPU state is device-specific.** `DxvkImage` layout and initialization tracking (`dxvk_image.cpp:473/518/431`), `trackId` / `resetTracking`, `m_version` and view caches are single-valued. A mirrored image needs separate layout state per device.
14. **Background allocator behaviour can move resources.** `performTimedTasks` (defrag/evict, `dxvk_memory.cpp:2879`) and `relocateQueuedResources` (`dxvk_context.cpp:9066`) move resources per device, which changes BDA and VkBuffer handles independently on each GPU. Disabling with `dxvk.enableMemoryDefrag=False` is the easy mitigation.
15. **Init uploads, interop and sharing.**
    - `D3D11Initializer` injects into the single immediate CS thread (`d3d11_initializer.cpp:417`). It must broadcast to both devices, including host-visible memcpy inits (`:146`, `:249`).
    - Interop APIs (`GetVulkanHandles`, `GetSubmissionQueue`, `LockSubmissionQueue`), CUDA/NVX, shared NT/KMT handles, keyed mutexes and `ID3D11Fence` expose or assume a single VkDevice and queue. Simplest is to disable them or pin them to device 0.
    - Sparse/tiled resources (`updatePageTable`, sparse queue in `DxvkCommandList::submit`) need page-table mirroring.
