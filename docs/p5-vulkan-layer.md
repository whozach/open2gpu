# P5: an implicit Vulkan layer for native Vulkan games (design note)

Status: design note. A first part is built in `layer/` and tested without a
GPU only (see "Built so far" below); nothing has run on a real driver. Facts are marked [doc] (Khronos
loader documentation), [disk] (checked on this PC), [code] (this repo or the
DXVK fork). Everything else is a design choice or a guess, marked [guess].

## What it is and why a layer

Native Vulkan games (and Windows Vulkan games under Proton, whose calls reach
the host loader through winevulkan) do not go through DXVK, so the DXVK fork's
AFR cannot help them. A Vulkan layer sits between the game and the driver and
sees every call, so it can do what the fork does inside DXVK: keep a twin of
every object on GPU1, record every command buffer for both GPUs, send each
frame's submits to the GPU that owns the frame, and bring GPU1's frames to
GPU0 over core/link.

There is no shortcut through Vulkan device groups. On these two cards each
GPU is its own device group, with no linked pair (measured, research
`how-to-build.md`). Games do not use device groups anyway.

## Manifest and loading

```json
{
  "file_format_version": "1.0.0",
  "layer": {
    "name": "VK_LAYER_OPEN2GPU_afr",
    "type": "GLOBAL",
    "library_path": "libVkLayer_open2gpu_afr.so",
    "api_version": "1.3.0",
    "implementation_version": "1",
    "description": "Open2GPU alternate-frame rendering on two GPUs",
    "functions": { "vkNegotiateLoaderLayerInterfaceVersion": "vkNegotiateLoaderLayerInterfaceVersion" },
    "enable_environment": { "OPEN2GPU_AFR": "1" },
    "disable_environment": { "DISABLE_OPEN2GPU_AFR": "1" }
  }
}
```

- **Off unless asked.** An implicit layer loads into every Vulkan process,
  including the compositor's clients, the Steam overlay and desktop apps. With
  `enable_environment` it is active only when the player sets
  `OPEN2GPU_AFR=1`, for example in one game's launch options.
  `disable_environment` is required for implicit layers: without it the loader
  does not load the layer [doc]. The installed layers follow the same pattern:
  MangoHud (`MANGOHUD=1` / `DISABLE_MANGOHUD=1`) and gamescope's WSI layer
  (`ENABLE_GAMESCOPE_WSI=1`) [disk].
- **Install paths.** System layers are in `/usr/share/vulkan/implicit_layer.d`
  and per-user layers in `~/.local/share/vulkan/implicit_layer.d` [disk].
  Tests never install: `VK_ADD_IMPLICIT_LAYER_PATH` adds a folder for one
  process only, searched first [doc]. The installed loader is 1.4.363 [disk].
- **Not twice with the DXVK fork.** Under Proton, DXVK's own Vulkan calls also
  pass through implicit layers. The layer turns itself off when
  `VkApplicationInfo::pEngineName` is `"DXVK"` (the value DXVK sets [code]) or
  VKD3D-Proton's [guess: value not checked]. It also turns off when the fork
  says it is doing AFR itself (an env variable the fork sets).
- **Framework.** gamescope's WSI layer is built on the header-only `vkroots`
  library (its symbols name `vkroots::VkDeviceDispatch` [disk]). We use the same
  library, or generate the dispatch from `vk.xml`. Hand-writing several
  hundred entry points is not an option.

## Device creation and sharing the link with core/link

- **Instance:** `vkEnumeratePhysicalDevices` shows the game GPU0 only, so the
  game cannot pick GPU1 itself. The layer keeps GPU1 for its twin. Features,
  limits and memory budgets reported to the game are the smaller of the two
  GPUs: with every object on both, usable VRAM is one card's.
- **`vkCreateDevice` (GPU0):** the layer adds what the link needs to the
  game's create info: `VK_EXT_external_memory_host`, the optional
  `VK_KHR_external_semaphore_fd`, timeline semaphores, synchronization2,
  buffer device address capture/replay, and one extra queue on the copy-engine
  family. The game never sees the extra queue. It then calls down the chain
  (next layer's `vkCreateDevice` from `pfnNextGetInstanceProcAddr`, chain info
  advanced) [doc].
- **Twin device (GPU1):** created by the layer with the same enabled set,
  plus the copy queue. A device the loader's trampoline did not create needs
  its dispatch pointer set with the loader's `pfnSetDeviceLoaderData`
  callback; the same goes for every command buffer and queue the layer creates
  [doc]. [guess] Calling the next `vkCreateDevice` a second time with a copy of
  the chain info is how other multi-device layers do it. Prove it first in the
  pass-through test below.
- **core/link unchanged.** The layer builds two `o2g::link::ExternalDevice`:
  the game's GPU0 device and its own GPU1 twin. It passes the next layer's
  `vkGetInstanceProcAddr`/`vkGetDeviceProcAddr`, the extra copy queues and
  `enabledExtensions`. This is exactly the external-device API that L3a added
  for DXVK [code]. Built with `O2G_LINK_NO_CORE`, the link has no loader
  dependency of its own, so it never calls into the loader above the layer.
  - `FrameLink(gpu1Twin, gpu0Game)` copies frames.
  - `KeepAlive` uses its own small device on GPU1.
  - The paired allocator gives every buffer that has a device address the
    same address on both GPUs. The game's pointers in buffers and push
    constants stay valid; P0 M5 proved paired addresses.
  - `PairedHostHeap` backs the game's HOST_VISIBLE memory, so one CPU write
    reaches both GPUs (P0: coherent, no flushes).
- **What the layer hides** (it cannot mirror them):
  - `VK_EXT_descriptor_buffer`: descriptor bytes differ per device.
  - Device-generated commands.
  - Ray tracing at first: acceleration-structure and shader-group handles
    are per device. Capture/replay exists for them; do this later.
  - External memory/semaphore export to other processes.
  - Sparse binding.
  - HOST_VISIBLE + DEVICE_LOCAL (ReBAR) memory types, unless backed by the
    host heap.

## Calls the layer intercepts

| Group | Calls | What the layer does |
|---|---|---|
| Objects | every `vkCreate*`/`vkDestroy*`, `vkAllocate*`/`vkFree*`, `vkBind*Memory*`, `vkMapMemory*`, `vkUpdateDescriptorSets*`, pipeline caches | create the twin, keep a handle map (handle wrapping, as the validation layers do), use paired memory where an address is visible |
| Recording | every `vkCmd*`, `vkBegin/End/ResetCommandBuffer` | record into the game's buffer and its twin with handles translated: both GPUs can then run any recorded buffer, including reused ones |
| Submission | `vkQueueSubmit`, `vkQueueSubmit2` | frame N goes to GPU `N % 2`; the game's semaphores and fences have twins; a cross-GPU wait becomes a link hand-off (sync_fd, or a CPU wait under Proton) |
| Frames | `vkAcquireNextImageKHR`, `vkQueuePresentKHR` | the present marks the frame boundary; the present path is below |
| Waits | `vkWaitForFences`, `vkGetFenceStatus`, `vkWaitSemaphores`, `vkGetSemaphoreCounterValue`, `vkGetQueryPoolResults`, `vkDeviceWaitIdle`, `vkQueueWaitIdle` | ask the twin of the GPU that ran the work; `*WaitIdle` covers both |
| Addresses | `vkGetBufferDeviceAddress*`, `vkGetDeviceMemoryOpaqueCaptureAddress` | the shared address from the paired allocator |
| Teardown | `vkDestroyDevice` | stop routing, `link::shutdownLinkStack` (link drained, link destroyed, KeepAlive last; nothing freed that a hung GPU may still use), destroy twins, then call down |

The hard part is the same as the DXVK fork's step F: data that GPU1 writes in
frame N and GPU0 reads in frame N+1 (temporal AA history, readbacks, GPU
particles). The layer tracks which resources each frame writes, then copies
them over the link or renders them on both GPUs. It must solve this with less
information than the fork has: no D3D resource flags, only Vulkan usage bits
and barriers. Expect a per-title list of exceptions [guess].

## Present path

- The game keeps its swapchain on GPU0. Even frames run as recorded.
- For odd frames, the twin command buffers on GPU1 render into twin images of
  the swapchain images (plain images on GPU1). A twin cannot wait on the
  game's acquire semaphore, which belongs to GPU0, so GPU1 starts without it.
- Inside the game's `vkQueuePresentKHR` for an odd frame, the layer does three
  things:
  1. It waits (on the GPU) for the FrameLink landing.
  2. It copies the landed frame into the acquired swapchain image. This
     submit waits on the acquire semaphore and signals the game's
     render-finished semaphore.
  3. It calls down `vkQueuePresentKHR`.
- Inside that call the layer already has the game's external synchronization
  of the present queue, so its extra submit on that queue is legal [guess:
  check against the spec's external-synchronization rules].
- The layer does not need `link::Presenter`, because the game owns
  presentation. It reuses the Presenter's blit-and-format code.
- Measured on GPU0 (docs/present-gpu0.md): the copy-in costs about 0.03 ms per
  1440p blit. A second graphics queue is not fully independent of a busy
  queue 0: landed→blit p95 rose from 3.1 to 5.0 ms with a 6 ms load (10
  samples). Pacing comes from the AFR pacer (the render-core builder's design).

## Risks

1. **Scope.** Handle wrapping plus double recording of the whole API is a
   validation-layer-sized job. The fork needs about 100 mechanical entry
   points [code: `docs/dxvk-afr-plan.md`]; the layer needs several hundred,
   generated. Start only after the fork's AFR passes its broadcast and step F
   gates.
2. **Anti-cheat.** A host-side layer is outside the Windows process, but
   whether a Linux anti-cheat runtime looks at it is unknown (research
   `anticheat-allowed-paths.md`, marked unverified). Rule: never on by
   default, never tested on a protected game.
3. **Other layers.** MangoHud, gamescope WSI and the Steam overlay are
   implicit layers too [disk]. Load order matters for which layer sees the
   twin's calls; the layer should not intercept its own twin traffic.
4. **Capture/replay addresses can fail** (`VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS`).
   Docs/link-paired-alloc.md left "which free brings a device back after a
   failed replay" open. The layer then needs a fallback: refuse AFR for that
   game and pass calls through.
5. **VRAM.** Everything exists twice, so the game sees one card's VRAM.

## Built so far (no GPU used)

Details and test lists are in `layer/README.md`.

- Manifest as above; loads only with `OPEN2GPU_AFR=1`, never with
  `DISABLE_OPEN2GPU_AFR=1`. Proven with the system loader, a fake CPU-only
  driver and a sandbox without GPU device nodes.
- Loader interface version 2, chain advance, per-instance and per-device
  dispatch tables. The layer never creates an instance; its only own device
  is the twin below, and only on the fake driver.
- Off for engine `DXVK` and `vkd3d` (VKD3D-Proton's value, read in its
  source; the [guess] above is settled). Exact, case-sensitive names.
- Hooks, only with `OPEN2GPU_AFR=1` plus the development switch
  `OPEN2GPU_AFR_TEST_HOOKS=1`:
  - twin device plan at `vkCreateDevice` (second GPU of the same model,
    extension list);
  - the twin itself, through the loader's `pfnLayerCreateDevice` and
    `pfnSetDeviceLoaderData` callbacks, destroyed before the game's device.
    Created only when both GPUs report the fake driver's vendor ID (the real
    loader in the sandbox, with the fake driver, proves the callback path);
  - the game sees one GPU of a same-model pair in
    `vkEnumeratePhysicalDevices` and `vkEnumeratePhysicalDeviceGroups(KHR)`;
  - the game's device gets the link's extensions (only names its GPU
    reports; locked to the fake driver like the twin). If the driver refuses
    them, the game's device is created as the game asked and there is no twin;
  - queues;
  - submit routing (frame N belongs to GPU N % 2). With a live twin, timeline
    semaphores, sync_fd semaphores on both GPUs and a spare queue, odd frames'
    submissions run on the twin, and every signal and fence the game sees is
    made on an extra queue of the game's device in app order (strict rule,
    as the D3D12 merged fence); otherwise every submission goes to the game's
    device unchanged. See layer/README.md, "Submit routing";
  - the present path: per swapchain image a stand-in image on GPU1; a GPU1
    frame's present sends it over the link (core/link's FrameLink, one per
    swapchain: copy-out on the twin's queue, pinned host ring, sync_fd
    hand-off, copy-in into the swapchain image on the order queue; recorded
    and submitted on the fake drivers only), one batch on the order queue
    waits for the game's present semaphores and the copy-in, and the present
    goes down on GPU0 only, waiting that batch. The layer adds
    synchronization2 (Vulkan 1.3) and transfer-destination swapchain use
    where allowed, else GPU0-only or off. Swapchain recreation,
    minimising, out-of-date and device-lost results, link failure (GPU0-only)
    and core/link/teardown.h's order are tested. See layer/README.md,
    "Present path";
  - frame owners per frame and the fall back to GPU0 only part way through a
    run (`testFrameOwners`, layer/README.md): after it, every frame runs and
    presents on GPU0 and nothing more is made or submitted on GPU1;
  - swapchain images and which ones the game holds;
  - present as the frame boundary.

  Without the switch the layer is pure pass-through.
- Content slice (test driver only, `OPEN2GPU_AFR_CONTENT=1`): images and
  their memory get twins, and barriers, clears and image copies are recorded
  again on the twin command buffers with translated handles; every other
  command keeps its frame on GPU0. What GPU1 needs for a real game's frame,
  the verdict per app class and the build order: `docs/p5-gpu1-frame-content.md`.
- Not built: a twin on a real GPU (needs GPU1 back and the fork's step F
  gate), handle twins and command recording beyond the content slice, a run
  of the link's copies on real GPUs.
- Differs from the plan above: the batch before the present runs on the
  layer's own order queue, not the game's present queue, so the layer adds no
  submit to a queue the game synchronizes.

## Test plan (all headless; nothing on a screen; after GPU work is allowed again)

1. Pass-through: the layer loads with `VK_ADD_IMPLICIT_LAYER_PATH` +
   `OPEN2GPU_AFR=1` in a headless Vulkan test app and forwards everything
   (done with the fake driver; still to do with the real one).
   Validation layers report clean, and the app's output hash is unchanged.
2. Twin device only: create the GPU1 twin plus FrameLink and KeepAlive,
   route nothing, tear down through `shutdownLinkStack`. Checks the
   `vkSetDeviceLoaderData` path and the shutdown order with a real loader.
3. Broadcast mode: record and run every frame on both GPUs and compare GPU1's
   frame hash with GPU0's every frame, as the fork's correctness gate does.
4. AFR on our own headless test app, then on open-source Vulkan games without
   anti-cheat, in headless gamescope only.

## Failed submits on GPU0 (was an open item; fixed)

A submit on GPU0 that fails in the middle of a routed call used to leave the
plan half made: lanes already submitted stayed, later ones were never made,
the planner did not commit, so the game's signals never came and timeline
values were used twice. Now (`emitPlan` in `layer/src/afr_layer.cpp`):

- **Not out of memory** (in practice `VK_ERROR_DEVICE_LOST`): route state
  "lost" (`routeState` 3). The layer waits for its order queue to go idle,
  the error goes back to the game unchanged, and every later call goes down
  unchanged.
- **Out of memory** (`VK_ERROR_OUT_OF_HOST_MEMORY` or
  `VK_ERROR_OUT_OF_DEVICE_MEMORY`; Vulkan guarantees the failed call changed
  nothing), the device goes GPU0-only and the call is completed:
  - nothing of the plan was submitted yet: the game's batches run unrouted
    on the order queue;
  - a GPU0 frame's game lane went and its relays failed: the layer waits for
    the order queue to go idle (every earlier ticket's work is done), then
    puts the relays (the game's signals and fence) on the game's queue, so
    they come after this call's work and keep app order;
  - a GPU1 frame's twin lane went and its relays failed: the game's batches
    run on the order queue (GPU1's run wrote only the twin's copies); the
    waits the bridges already took are not waited again.
  A second failure there: route state "lost", that error goes back.
- **GPU1 not finishing** after a failed hand-off to GPU0 (the host waits
  for it, 5 s): GPU0-only and the frame runs on GPU0's order queue, instead
  of returning `VK_ERROR_DEVICE_LOST` for a GPU0 that is fine.
- The planner commits after a failure too (a value a lane took is never
  used again; timelines only go up), and teardown waits for the values
  submitted batches signal (`done0Submitted`, `twinSeenSubmitted`), not the
  planner's counters.
- The present path: a gate or ready batch, or the link's copy into GPU0,
  failing with an error that is not out of memory also makes the route
  "lost". If the ready batch fails after the gate took the acquires, the
  layer waits for the order queue and presents without them (no semaphore is
  waited twice).
- core/link FrameLink: `drain()` waits for the copies submitted on each
  device (a source copy counts after its submit, a destination copy after
  its own), so a link whose copy-in failed still drains and is destroyed;
  `failedOnDestination()` tells which device a failed `send()` was on.

Differs from the proposal: "twin lane first" is not possible, a GPU1 frame's
bridges (order queue) must be submitted before the twin's lane that waits
them; tracking what was submitted gives the same result.

Tests (`layer_steps_test`, `testFailedGpu0Submit`): each of the first 12
submits on the game's queue and on the order queue failing once, with
`VK_ERROR_OUT_OF_DEVICE_MEMORY`, `VK_ERROR_OUT_OF_HOST_MEMORY` and
`VK_ERROR_DEVICE_LOST`, the acquire waited by a submit or only by the
present, 8 completion orders (1152 runs): no misuse and no violation in the
fake driver; out of memory: GPU0-only, the game sees no error, every game
signal made once and in order, every present returned, every layer
semaphore destroyed; device lost: route lost, a failed game call gets the
error unchanged. Also the two part-way paths by the driver's log, the gate's
submit losing the device, and GPU1 not finishing after a failed hand-off.

## Not checked

- Whether calling the next `vkCreateDevice` twice works in the real loader
  chain, and how MangoHud and the Steam overlay layers behave with it.
- VKD3D-Proton's engine name.
- External-synchronization rules for an extra submit on the game's queue
  inside `vkQueuePresentKHR` (not needed while the batch runs on the order
  queue; needed again if the copy-in moves to the present queue).
- How many titles need the step F exceptions.

## Sources

- Khronos Vulkan-Loader, `docs/LoaderLayerInterface.md`: manifest format
  (`disable_environment` required for implicit layers), layer dispatch
  initialization (`VkLayerDeviceCreateInfo`, `pfnNextGetInstanceProcAddr`,
  advancing `pLayerInfo`), creating new dispatchable objects
  (`pfnSetDeviceLoaderData`), Linux layer discovery and
  `VK_ADD_IMPLICIT_LAYER_PATH`.
  https://github.com/KhronosGroup/Vulkan-Loader/blob/main/docs/LoaderLayerInterface.md
- Installed implicit layer manifests on this PC: MangoHud, gamescope WSI,
  Mesa device_select, NVIDIA, Steam overlay and fossilize.
- vkroots (header-only layer framework used by gamescope's WSI layer):
  https://github.com/Joshua-Ashton/vkroots (URL from memory, not opened)
- This repo: `docs/dxvk-afr-plan.md` (mirror plan, steps B/F, broadcast gate),
  `docs/present-gpu0.md` (L3c numbers), `docs/link-paired-alloc.md`,
  `core/link/README.md` (external devices, shutdown).
- Team research: `how-to-build.md` (no linked device groups, measured),
  `anticheat-allowed-paths.md` (layers and anti-cheat, unverified parts).
