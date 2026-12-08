# P5: what the layer must do so GPU1 renders the game's real frame

Design note and first slice. Native Vulkan games through the implicit layer
(`docs/p5-vulkan-layer.md`). Nothing here has run on a GPU. The first slice
runs on the test driver only. Tags: **[measured]** = a measurement in this
repo (file named); **[calc]** = arithmetic from measured numbers;
**[guess]** = judgement, no measurement; **[built]** = in the layer and
tested on the test driver.

## 0. Short answer

- Today routing sends odd frames to GPU1, but GPU1 renders nothing. The
  layer runs the twin command buffers without the game's commands, and
  GPU1's frames are empty. The layer must record every command the game
  records again on GPU1. Every object those commands use needs a twin, and
  every byte they read must be present on GPU1.
- Record-time capture is the method: each `vkCmd*` is recorded again on
  the twin command buffer as the game records it, with every handle
  translated. Anything the layer does not understand blocks that command
  buffer, and its frame stays on GPU0. The fallback is per command buffer,
  per device and (not built yet) per title. **[built]** for barriers, clears
  and image copies.
- The cost that decides whether a title works is not the commands. It is
  the data. GPU-written data that a later frame reads must cross the link
  (or be recomputed). CPU-written data must reach GPU1 without copying every
  mapped buffer. The budget is about 38 MB per displayed frame at 165 fps on
  a healthy Gen4 x4 link, and about 11 MB in a Gen2 dip **[calc]**.
- Verdict per app class (section 8):
  - A simple forward renderer that clears each frame: **feasible**.
  - A streaming engine with temporal AA: **per title**. It depends on the
    size of its cross-frame state and its mapped-memory use.
  - Compute-heavy work with persistent GPU state: **per title, mostly
    GPU0-only**.
  - Bindless: **descriptor indexing is feasible; device addresses need
    paired allocations** (equal addresses measured, not built in the layer).
    Descriptor buffers are **GPU0-only**.
  - Ray tracing: **GPU0-only in v1**.
- First slice (section 10): a clear+copy app on the test driver.
  - Every frame shows its own colour, GPU1's frames included.
  - The test driver counts zero handles used on the wrong device.
  - Without the switch, every odd frame is wrong.
  - Three mutations of the layer were caught by the tests.

## 1. Two ways to get the game's work onto GPU1

| | Record-time capture | Submit-time rebuild |
|---|---|---|
| What | the layer's `vkCmd*` hook calls the game's driver, then records the same command on the twin command buffer with twin handles | the layer logs each command (deep copy of its arguments and `pNext` chains) and records the twin command buffer when a submit is routed to GPU1 |
| Arguments | used during the call, as Vulkan allows; no copies | every pointer argument and chain must be copied at record time (arrays, push-constant bytes, `vkCmdUpdateBuffer` data, structs of extensions the layer may not know) |
| CPU cost | every command recorded twice, on the game's own recording threads, for both GPUs' frames | recording on GPU1 only for GPU1's frames, but the log costs memory and copying for every frame |
| Reused command buffers (recorded once, submitted many times) | twin recorded once too | log kept for the command buffer's life |
| Unknown commands and structs | seen at the call; the twin is blocked at once | a struct the layer cannot copy makes the log unusable |
| Handles | translated at record time, so the objects must already have twins | translated at submit, so objects created between record and submit work |

**Choice: record-time capture.** It needs no deep copy of arbitrary
extension structs, which is where a log-based design breaks first. It
handles reused command buffers naturally, and a wrong guess becomes "frame
on GPU0" right at the call. The price is the CPU time of double recording.
The D3D11 tee measured that cost on a small smoke test: about 6 % lower fps
for about 12 calls per frame (broadcast mode, 2 runs each, so about the size of their noise. AFR mode without the frame copy showed no visible cost in the W15 empty-shader runs (DXVK 3.2 base, descriptor heaps on; 1067 and 1302 vs 1088 and 1082 fps); with the link or staging copy the CPU cost is large (371-412 fps). Not measured on a game) **[measured: `docs/dxvk-unmirrored.md` item
10]**. A game recording thousands of commands per frame is not measured.
Step 3 of the build order measures it first.

The layer sees every `vkCmd*` because its `vkGetDeviceProcAddr` returns a
wrapper for each one: the 311 commands of the Vulkan headers it is built
with, from a list generated at build time. A command name the headers do
not know (a newer driver's) stops the content path for the device: every
twin command buffer is blocked, and all frames stay on GPU0 **[built]**.

## 2. Objects GPU1 needs (mirroring)

Classes as in `docs/d3d12-phase-p4.md` section 5 (P4-F):
- *immutable*: created twice.
- *mirror-writes*: CPU writes repeated on the twin.
- *upload-once*: contents set once, on both GPUs.
- *recompute*: each GPU writes its own copy every frame.
- *copy-across*: GPU-written, read by the next frame, so it crosses the link.
- *present-copy*: the final image.
- *per-gpu*: each GPU keeps its own.
- *gpu0-only*: AFR off for the title.

| Vulkan object | Class | What the twin does | Status |
|---|---|---|---|
| `VkImage` (not swapchain) | recompute / copy-across / upload-once by use | created from the same create info, bound to the twin memory at the same offset after checking the twin's requirements | **[built]** for plain images (no `pNext`, no sparse/alias/protected flags) |
| swapchain images | present-copy | a twin stand-in image per swapchain image; GPU1's frame is copied to GPU0 through the frame link | **[built]** (present path) |
| `VkDeviceMemory`, device-local | immutable | twin allocation of the same size, memory type mapped (section 4) | **[built]** |
| `VkDeviceMemory`, host-visible | mirror-writes | see section 6: the same host pages in both devices, or CPU writes repeated | not built (no twin: images in it keep the frame on GPU0) |
| `VkBuffer`, buffer views | like images | twin buffer, same offset; device addresses need paired allocations (section 6) | not built |
| image views, samplers, YCbCr conversions | immutable | created on the twin with translated handles | not built |
| shader modules, pipeline layouts, descriptor set layouts, pipelines, pipeline caches | immutable | created twice. Pipeline compiles double; a pipeline cache and graphics pipeline libraries (and shader objects) work the same way on the twin | not built |
| render passes, framebuffers (or dynamic rendering) | immutable | created twice; dynamic rendering translates the image views at record time | not built |
| descriptor pools and sets | mirror-writes | every `vkUpdateDescriptorSets` / `vkCopyDescriptorSets` repeated with twin handles; update templates parsed with the template's entries | not built |
| descriptor buffers (`VK_EXT_descriptor_buffer`) | gpu0-only | the descriptors are driver-specific bytes the app copies into mapped memory at offsets the layer never sees | gpu0-only |
| query pools | per-gpu | results come from the GPU that ran the query; timestamps of two GPUs are on two clocks | not built |
| fences, semaphores, events | per-gpu | routing gives each a twin and signals the game's after the twin's work | fences/semaphores **[built]** (routing); events not built |
| acceleration structures, shader binding tables | gpu0-only in v1 | section 8 | gpu0-only |
| sparse resources, aliased memory kept across frames, external memory and semaphores (other processes, video, interop) | gpu0-only | cannot be mirrored from API calls | gpu0-only |

One gpu0-only object turns AFR off for the whole title, because GPU1's
frames would need it too. This follows the P4-F rule.

## 3. Handle translation

- Each object class has a table from the game's handle to the twin's. The
  first slice keeps images, memory and swapchain stand-ins
  (`layer/src/twin_content.h`, `ContentBook`). A translation that fails
  says why: no twin, not bound, memory without a twin, or mapped memory.
  The command that needed it blocks its twin command buffer **[built]**.
- Non-dispatchable handles are opaque 64-bit values. They cannot carry the
  twin, so a lookup is needed per handle per command. Today it runs under
  the device lock, once per command. A real implementation keeps the
  tables read-mostly (objects are created before use and destroyed after
  their last use) and keeps per-command-buffer state without the device
  lock, so recording threads do not serialise.
- Queue family indices in barriers are translated too. The twin's families
  may be numbered differently. Today a barrier with a family transfer
  blocks.
- Destruction: the twin is destroyed when the game destroys its object.
  Vulkan requires the game to wait for the object's last use first. Routing
  signals the game's fence or semaphore only after the twin's work. So the
  game's wait also covers GPU1, but only for frames that went through
  routing. A tested case for each object type is still to do.
- Wrong translation is the dangerous bug: GPU1 would use GPU0's handle.
  The test driver now checks every command's objects against the device
  that owns them and counts misuse (`o2gFakeIcdMisuse`). The first slice's
  tests require a count of zero.

## 4. Memory types

`twinMemoryType()` maps the game's memory type to a twin type with the same
property flags on a heap with the same flags. It prefers the same index
**[built, unit-tested]**. Two cards of the same model with the same driver
list the same types, so the index matches. For a mixed pair, a type with no
match means no twin: the frame stays on GPU0.

VRAM does not add up. GPU1 holds a copy of everything the game's frames
use, the same as SLI did. The P4-F example frame needs 3.86 GiB extra on
GPU1, mostly static assets **[calc in `docs/d3d12-phase-p4.md`, example
data]**.

## 5. Synchronisation

- **Semaphores and fences**: built by the routing. A submit routed to
  GPU1 waits for the game's waits through twin semaphores and the link's
  hand-off. It signals the game's semaphores and fence after GPU1's work.
  A frame whose twin command buffer is blocked is submitted to GPU0
  unchanged (the routing's fallback) **[built]**.
- **Barriers**: replayed with translated images and buffers. They block on
  a buffer or image without a twin, on a `pNext` chain, and on a
  queue-family ownership transfer **[built]**. Supporting transfers needs
  both halves (release and acquire) on GPU1 in the same frame, which holds
  if every queue's work for a frame goes to the same GPU.
- **Per-frame routing** (one queue) **[built, section 11]**: every submit of
  a frame runs on the frame's GPU, chosen at its first submit. When a later
  submit of a GPU1 frame cannot run on GPU1, the whole frame moves to GPU0:
  GPU0 first runs the frame's earlier GPU1-only command buffers again
  ("catch-up"), then the rest. Catch-up needs those command buffers
  unchanged since their submit; if one was recorded again in between, the
  frame is split, counted, and its present is not crossed. A frame chosen
  for GPU0 keeps all its submits on GPU0.
- **Async compute and several queues**: the same rule across queues (the
  frame's GPU for all of its submits on all queues). Only the routed queue
  is handled; other queues run on GPU0. Not built.
- **Events** (`vkCmdSetEvent`/`vkCmdWaitEvents`, host `vkSetEvent`): per
  GPU. Host-side sets go to both. Not built.
- **Cross-frame data**: a GPU1 frame that reads what GPU0 wrote in the
  previous frame. Section 7.

## 6. Data that changes every frame

| Kind | Where the bytes are | What GPU1 needs | Plan |
|---|---|---|---|
| push constants, `vkCmdUpdateBuffer`, `vkCmdPushDescriptorSet` | inline in the command | nothing extra (replayed with the command) | replay; push descriptors translate their handles |
| staging uploads (host-visible, not device-local memory, then a copy command) | system RAM | the same bytes | **[built on the test driver, section 13]** import the game's host-visible memory into **both** devices. The layer allocates the pages itself and imports them into the game's device and the twin (`docs/link-paired-alloc.md` section 2, `PairedHostHeap`: one mmap in both GPUs, 0 bad words of 786,436 **[measured]**). The copy then reads the same bytes on either GPU, and no CPU write needs repeating. GPU1 reads them over its x4 link (host→GPU1 bandwidth **not measured**) |
| persistently mapped device-local + host-visible memory (resizable BAR rings for constants) | GPU0's VRAM | a copy in GPU1's VRAM | the CPU writes GPU0's VRAM directly, and coherent memory gives no flush ranges. Options: (a) hide device-local + host-visible types, so the game uses host memory (shared as above, at some GPU0 cost); (b) track written pages (write protection or a shadow compare) and copy the ranges. An unranged copy is ruinous: a 4 MB ring mapped 200 times a frame is 800 MB per frame, 132 GB/s at 165 fps **[calc; failure mode in `docs/dxvk-unmirrored.md` item 3]**. Decide after measuring a real game's use (build order step 7) |
| descriptor writes, including update-after-bind | CPU calls | the twin set updated with twin handles | repeat each update call on the twin set at the time of the call. Update-after-bind is then covered: the update is a CPU call before the submit, and the layer sees it |
| buffer device addresses stored in memory (bindless, GPU-driven) | buffers written by CPU or GPU | the **same address** on GPU1 | paired allocations: the game's allocation gets `DEVICE_ADDRESS_CAPTURE_REPLAY` and the twin replays its opaque address. 48/48 buffer addresses were equal on both GPUs, both directions **[measured: `docs/link-paired-alloc.md` section 1]**. Rules from there: never a capture/replay allocation on one GPU only; a failed replay makes **every** later allocation on that device fail until freed; a game (or capture tool) that uses capture/replay itself conflicts. Not built in the layer |
| one-off uploads and level loads after the first frame | a submit routed to one GPU | the same contents on both | *upload-once* **[built for images, section 11]**: every submit runs on both GPUs until the first present (warm-up). After it, a submit runs on both when it writes an image whose contents live across frames ("kept": read in a frame before that frame wrote it), and, in a GPU1 frame, when it writes an image not yet seen to be per-frame. Buffers in device memory follow the same rule **[built, section 13]**. A submit GPU1 cannot record (for example one with a read-back into host memory) runs on GPU0 only; GPU1's copy of what it writes is then out of date, and a later submit that reads it stays on GPU0 |

## 7. Bytes that must cross PCIe per frame

Link (per direction, GPU1's Gen4 x4):
- GPU1 copy-out: 7.15 GB/s peak, 6.2-6.4 GB/s sustained.
- Gen2 dip: 1.82 GB/s (14.75 MB in 8.1 ms).
- **[measured: `docs/P0-RESULTS.md`]**

Budget per displayed frame (sustained rate):
- 105 MB at 60 fps, 52 MB at 120 fps, 38 MB at 165 fps.
- In a Gen2 dip: 30 / 15 / 11 MB.
- **[calc]**

Sizes at 2560x1440 **[calc]**:

| What crosses | Size | When | Rate at 165 fps (82.5 GPU1 frames/s) |
|---|---|---|---|
| GPU1's final frame to GPU0 (present-copy), RGBA8 | 14.75 MB | every GPU1 frame | 1.22 GB/s out of GPU1 |
| same, RGBA16F | 29.5 MB | every GPU1 frame | 2.43 GB/s |
| one RGBA16F TAA history (copy-across) | 29.5 MB | every frame, each direction | 2.4 GB/s per direction: fits Gen4, not a Gen2 dip |
| four-target G-buffer kept across frames | 59 MB | every frame | above the 38 MB budget alone |
| G-buffer + depth + HDR colour + one history | about 133 MB | every frame | 3.5 times the budget |
| CPU-written data (constants, rings, UI) | 0.1 to tens of MB **[guess]** | every frame | no link copy if host memory is shared (section 6). GPU1 still reads it over its link (unmeasured direction) |
| streamed textures and meshes | bursts | on demand | every streamed byte must also reach GPU1: the weak x4 side carries it |
| static assets | GBs | once at load | upload-once: load time doubles on the x4 side |

What each frame crosses is found at run time, as the DXVK fork's step F
does for D3D11 (`docs/dxvk-unmirrored.md`, "Step F"):
- writes: attachments, storage images and buffers bound at draws and
  dispatches, copy destinations, clears;
- reads: bound sampled images and buffers;
- a full clear or discard drops the dependency.

In Vulkan the layer sees bound descriptor sets, not what the shader reads.
With bindless arrays everything is always bound, so detection by binding
says "all of it" and gives no answer. Such titles need a per-title list.
This matches prior art: NVIDIA SLI copied every render target it could not
prove discardable and relied on per-game profiles. The Microsoft
linked-GPU sample copies inter-frame dependencies explicitly. AMD's GDC
2017 advice is "use AFR, avoid frame dependencies" (sources below).

## 8. Feasibility per app class

| App class | Verdict | Why | GPU0-only fallback |
|---|---|---|---|
| Simple forward renderer: clears its targets each frame, assets uploaded at load, per-frame constants through staging or push constants, no history | **Feasible** | needs the object mirroring of section 2 and shared host memory for uploads. Link cost is the present-copy only (1.22 GB/s at 165 fps) **[calc]** | per command buffer while a command or struct is not handled |
| Engine with streaming and TAA: texture/mesh streaming, resizable BAR constant rings, one or two history buffers, often async compute | **Per title** | one FP16 history fits Gen4 (2.4 GB/s per direction), not a Gen2 dip. Streaming doubles on the x4 side. BAR rings need option (a) or (b) of section 6. Several queues need per-frame routing (section 5). Expect a "works / does not work" list | per title, from detection: cross-frame bytes over budget means GPU0 only |
| Ray tracing | **GPU0-only in v1** | acceleration structures are opaque and built from device addresses. Instance buffers and shader binding tables hold device addresses and shader group handles written by the CPU. Equal addresses are measured possible with paired allocations, but equal shader group handles on two devices are not verified (capture/replay of shader group handles exists in the API). Refits from the previous frame's structure cannot be copied to the other device | per title (any acceleration structure: off) |
| Compute-heavy with persistent GPU state: GPU-driven culling, particles, simulation | **Per title, mostly GPU0-only** | state the GPU keeps across frames is copy-across every frame, or its compute runs on both GPUs (no gain for that part). Indirect arguments rebuilt each frame from mirrored inputs are fine | per title by size of cross-frame state |
| Bindless: descriptor indexing, buffer device address, descriptor buffers | **Indexing feasible; addresses need paired allocations; descriptor buffers GPU0-only** | indexing with update-after-bind is mirror-writes. Addresses: paired allocations (measured equal, not built; device-breaking failure mode). Descriptor buffers: opaque bytes copied by the CPU | descriptor buffers or the game's own capture/replay use: off |

Honest summary: the layer can make GPU1 render real frames for simple and
well-behaved titles. For modern engines the limits are data size, mapped
memory and cross-frame state, not command replay. Many titles will end up
on the GPU0-only list. Every working multi-GPU system so far either copied
cross-frame state at a cost, or ran a game written to avoid it.

## 9. Build order (each step tested on the test driver first)

1. **[built]** Images and device-local memory get twins. Barriers, clears
   and image copies are replayed. Every other command blocks its twin; an
   unknown command stops the content path. The test driver gained
   per-device ownership checks, image copies and a log of presented
   colours (first slice, section 10).
2. **[built, section 13]** Buffers, buffer copies, `vkCmdUpdateBuffer`,
   `vkCmdFillBuffer`. Host memory shared by both devices for host-visible
   allocations. Warm-up: every submit runs on both GPUs until the first
   present. Test: a staged texture upload shows on GPU1's frames.
3. Per-command-buffer state and translation without the device lock.
   Measure the double-recording cost (commands per second, with and
   without the switch).
4. Views, samplers, render passes and framebuffers, dynamic rendering,
   shader modules, layouts, pipelines, descriptor sets and their updates,
   push constants, draws and dispatches. The test driver's execution model
   grows: a draw fills its attachments with a hash of its pipeline,
   descriptors and push constants, so a wrong translation shows in the
   presented colour.
5. Cross-frame detection for Vulkan (step F): log GPU1 reads of resources
   last written on GPU0, bytes per frame, and a per-title verdict.
   Copy-across of small resources through the link. **[part built,
   section 11]**: which GPU holds an image's current contents, per image,
   for the commands the layer records (out-of-date reads stay on GPU0,
   counted); no copy-across yet.
6. Real GPUs. Only after the go for the real twin and the hardware owner's
   OK, behind the guard and the GPU slot. A small real Vulkan app: GPU1's
   real frames and the double-recording cost. **Host→GPU1 bandwidth (the
   unmeasured direction)** is measured with a copy-in test on GPU1 before
   any of this is trusted. **[tool built, not run]**: `linktest copyin` and
   its guarded `tools/linktest/run-copyin.sh` (section 12).
7. Resizable BAR and coherent mapped writes: choose hiding the type or
   page tracking after a real game's use is measured.
8. Several queues (per-frame routing for one queue is built, section 11),
   secondary command buffers, events, queries per GPU.

Next by this order: step 3 (per-command-buffer state, translation without
the device lock, and the double-recording cost).

Not planned for v1: ray tracing, descriptor buffers, sparse resources,
external memory and interop, video.

## 10. First slice (built)

Switch: `OPEN2GPU_AFR_CONTENT=1`. It is on only with routing on and both
GPUs on the test driver; it is never used for a real GPU. When it is off,
the dump's `content.note` says why: no switch, routing off, real GPU, or a
needed command missing below the layer. Off by default.

**What it does** (`layer/src/afr_layer.cpp`, `layer/src/twin_content.h`):
- `vkCreateImage` of a plain image creates a twin. `vkAllocateMemory` of a
  type that is not host-visible (no `pNext`) allocates a twin in the mapped
  type.
  `vkBindImageMemory` binds the twin at the same offset after checking the
  twin's requirements. `vkMapMemory` marks the memory, and its images stay
  on GPU0.
- `vkCmdPipelineBarrier`, `vkCmdPipelineBarrier2`, `vkCmdClearColorImage`
  and `vkCmdCopyImage` are recorded again on the twin command buffer with
  translated images. Swapchain images become their stand-ins.
- Every other `vkCmd*` (generated list, 311 commands) blocks the twin. A
  `vkBeginCommandBuffer` starts it clean again.
- Dump (`o2gAfrLayerContentInfo`, JSON `layer.device.content`):
  - `enabled`;
  - `cmdsReplayed`, and `cmdsBlocked` (twin command buffers blocked);
  - images and memory mirrored or not, and the live twins;
  - the note with the first blocking command.

**What the tests show** (probe on the system loader with the test driver
and the layer, `tools/layerprobe/layer_probe_test.cpp`; 22 frames, odd
frames on GPU1):

| Case | Result |
|---|---|
| `--content --scene=copy` (clear an offscreen image, copy it to the swapchain image) | all 22 presented colours are their frame's colour; misuse 0; 11 crossings, 0 fallbacks; 132 commands replayed (6 per frame); 11 twins blocked (the even frames' read-back, which runs on GPU0 anyway); 3 images and 3 allocations mirrored, the 3 host-visible read-back allocations not |
| the same without `--content` | the 11 odd frames show the wrong colour, the 11 even ones the right one: the check sees empty GPU1 frames |
| `--content` (clear straight into the swapchain image) | all 22 right; 66 replayed |
| `--content --scene=copy --check-all` (every frame read back) | the read-back blocks every twin: 0 crossings, 11 fallbacks, all 22 frames checked and right |
| an unknown command looked up (`--lookup=vkCmdO2gTestFutureCommand`, a test-driver command no header knows) | note `stopped: ...`, every twin blocked, all frames on GPU0 and right |
| `--content --no-timeline` | off: `off: routing is off`, nothing mirrored |

Mutations, each made in a copy of the source and the tests run:
- translation returning the game's handle: 3 checks fail (misuse > 0,
  wrong colours);
- the generic wrapper not blocking: 6 checks fail (the read-back case
  reads a GPU0 buffer in a GPU1 frame; pixel check fails);
- the clear not replayed: 2 checks fail (odd frames wrong).

Unit tests (`layer/tests/layer_logic_test.cpp`): the memory type mapping
(same index, reordered types, heap flags, extra flags, broken counts) and
every "why no twin" reason. Also the dump's `content` section: keys, a note
with quotes and newline, a note without a terminator, and no section
without a device.

**Limits of the slice** (all keep the frame on GPU0, or are open):
- ~~A submit routed to GPU0 does not run on GPU1~~: built in section 11
  (warm-up and kept-image broadcast).
- A read-back in a GPU1 frame keeps it on GPU0. Real games read back
  (occlusion, auto exposure on the CPU, screenshots), so this can cost many
  GPU1 frames. Read-backs stay on GPU0 by design (GPU0 has every frame's
  contents).
- Every command takes the device lock and a device lookup (cost not
  measured).
- ~~Split frames across GPUs are not prevented~~: built in section 11
  (per-frame routing with catch-up).
- The mapped mark is never cleared.
- Twin destruction relies on the game's wait covering GPU1 (section 3).

## 11. Second slice: per-frame routing and contents across frames (built)

Same switch (`OPEN2GPU_AFR_CONTENT=1`, test driver only). Code:
`layer/src/frame_track.h` (the rules, no Vulkan), `layer/src/submit_plan.h`
(`planBoth`: one submit on both GPUs), `layer/src/afr_layer.cpp`.

**Contents per image.** While recording, the layer notes what each command
buffer does to each image, in order: discard (a barrier from
`VK_IMAGE_LAYOUT_UNDEFINED`), full write (a clear of every level and
layer), partial write (a copy destination, a partial clear), read (a copy
source). A command whose writes it cannot see (every command not recorded
on GPU1) marks the command buffer "unknown writes". At each submit it knows
per image whether GPU0's and GPU1's copies are current:
- a submit that would read an image whose GPU1 copy is out of date cannot
  run on GPU1;
- a submit runs on both GPUs during warm-up (before the first present),
  when it writes a kept image, and, in a GPU1 frame, when it writes an image
  not yet seen to be per-frame (so GPU0, the fallback, never misses it);
- a submit with unknown writes that runs on one GPU only makes every
  image's copy on the other GPU out of date;
- at each present the layer learns: an image whose first use in the frame
  was a read or a partial write is kept; one whose first use was a discard
  or a full write is per-frame.

**Running on both GPUs** (`planBoth`): the game's batches run on GPU0 with
all their waits; the twins run on GPU1 after GPU0's part, through the
link's hand-off; the game's semaphores and fence are signalled after both.

**Per frame**: section 5. Read-backs (copies into host-visible memory) stay
on GPU0.

Dump: `o2gAfrLayerFrameInfo`, JSON `layer.device.frames`: `framesGpu1`,
`framesMoved`, `framesSplit`, `submitsHeld`, `cmdBuffersCaughtUp`,
`broadcasts`, `warmupBroadcasts`, `staleGpu1`, `staleGpu0`,
`imagesTracked`, `imagesKept`.

**What the tests show** (the probe on the test driver, 22 frames, odd
frames on GPU1 by the alternate-frame rule; every case: all 22 presented
colours right, misuse 0):

| Case | Result |
|---|---|
| `--scene=upload` (an asset image cleared in a submit of its own at frames 0, 6, 12, 18, all GPU0 frames; every frame copies it into the swapchain image) | 11 crossings, 0 fallbacks; 4 broadcasts (1 warm-up, then the 3 later updates, as the asset is kept); 1 image kept |
| `--scene=upload --upload-every=5` (updates at 0, 5, 10, 15, 20: two of them in GPU1 frames) | 11 crossings; 5 broadcasts |
| `--scene=staged` (the update is a copy from a host buffer, which GPU1 does not record) | 0 crossings, 11 fallbacks, 11 out-of-date reads on GPU1 (`staleGpu1`), 0 broadcasts: every GPU1 frame stays on GPU0 |
| `--scene=split` (each frame in two submits: clear, then copy) | 11 crossings; all 22 submits of the 11 GPU1 frames on GPU1; 2 broadcasts (warm-up, and the first GPU1 write of a new image); 0 moved, 0 split |
| `--scene=split --check-all` (every frame's second submit reads back) | 0 crossings; 11 frames moved to GPU0, 10 command buffers caught up (frame 1's first half had run on both); 0 split; 22 frames checked and right |
| `--scene=copy` (section 10) | as before; 1 broadcast (frame 1, a new image) |

Unit tests: `layer/tests/layer_logic_test.cpp` (contents, learning, the
choice per submit: every combination of frame GPU, twins, staleness,
both-wish and catch-up) and `layer/tests/submit_plan_test.cpp` (the
both-GPU plan's shape; 40 random-schedule seeds with 30 % of submits on both
and 40 % frames moving, against a model of the queue's semaphores and
fence).

Mutations, each made in a copy of the source and the tests run:

| Mutation | Fails |
|---|---|
| never run on both GPUs | 10 probe checks (copy, split, split read-back, upload, upload every 5) |
| no out-of-date check | 2 probe checks (staged) |
| per-submit routing instead of per-frame | 6 probe checks (split, split read-back) |
| no catch-up when a frame moves | 3 probe checks (split read-back) |
| unknown writes ignored | 2 unit checks |
| GPU1's part not waiting for GPU0's | 42 plan checks |
| no learning of kept images | 7 probe checks (upload, upload every 5) and 3 unit checks |

Not covered on the test driver: a frame that must move but cannot catch up
(split) and a held submit (unit tests only); an out-of-date read on GPU0
(needs copy-across, step 5).

## 12. Host→GPU1 copy-in tool (built, not run)

`linktest copyin` (`tools/linktest/src/copyin.h`, `copyin.cpp`) measures
the direction the P0 matrix did not: host memory into GPU1's own memory.
One host region, imported into GPU1 (`VK_EXT_external_memory_host`), holds
the upload slots; each copy is one `vkCmdCopyBuffer` into a device-local
buffer the host cannot map, on GPU1's copy-engine queue (or its graphics
queue), with up to 3 copies in flight. Every Nth copy writes a byte pattern
first and is copied back and checked. GPU timestamps time the copy alone;
the wall time and submit-to-fence times are kept too. With
`--per-copy-link`, GPU1's link generation is read from the port above it
(sysfs, never across the link) at each submit and when each copy is seen
done. No NVML call. Several sizes in one run (`--sizes=`), each for
`--seconds`, 20 s in all at most.

Output: `copyin.json` (format `o2g-copyin`, version 1, direction
`host_to_gpu1`, the safety decision, per size: copies, checks, GPU time
p50/p95/max, GB/s) and `copyin.csv` (one row per copy: `rep`,
`size_bytes`, `copy_ms`, `cpu_ms`, `gen_at_submit`, `gen_after_copy`,
`checked`, `bad_bytes`).

Run only through `tools/linktest/run-copyin.sh`: it refuses while
`GPU_STOP` exists or without `IDLE_PAIR_READY`, runs the guard before and
after, gives linktest the stop file (linktest refuses before opening
Vulkan, and ends the copies if it appears), removes the layer's variables,
and sends one TERM at its timeout, never a KILL.

Tests (no GPU): `tools/linktest/copyin_test.cpp` on the test driver
(141 checks: copies through GPU1's device memory come back intact, all
submits on the second device, none on the first; every object freed; a
driver that corrupts copies fails the check; stop; pacing; timestamps;
link reads per copy; the two files), `tools/linktest/run_copyin_test.sh`
(84 checks with stand-ins for linktest and the guard), and
`copyin_analysis_check.sh` (an analysis tool reads the test's simulated
output: refused as simulated, and with its simulated switch 120 rows, 3
sizes and the link generations read). Mutations: 12 in the copy and its
writers, 7 in the run script, each caught.

## 13. Third slice: buffers and shared host memory (built)

Same switch (`OPEN2GPU_AFR_CONTENT=1`, test driver only). Code:
`layer/src/twin_content.h` (buffers in the book, shareable memory types,
page sizes, write ranges, buffer keys), `layer/src/afr_layer.cpp`; the
pages come from `core/platform/host_memory.h` (as the link's paired host
heap).

**Shared host memory.** At `vkCreateDevice` the layer reads both GPUs'
host import alignment (`minImportedHostPointerAlignment`, at least a page;
no sharing when it is above the platform's block alignment).
Sharing is on when both devices have `VK_EXT_external_memory_host` (the
link adds it) and `vkGetMemoryHostPointerPropertiesEXT`; the note says
`host memory shared` or `not shared`. Then a `vkAllocateMemory` of a type
that is host-visible, host-coherent, not device-local and not protected,
with nothing chained, becomes:
- pages of the allocation's size rounded up to the alignment, allocated by
  the layer (`allocHostMemory`: anonymous, zero-filled, touched);
- the game's allocation: those pages imported into the game's device in
  the type the game asked for;
- the twin: the same pages imported into the twin, in the matching type.

Both imports are checked against the pages' allowed types first. When any
step fails, nothing is left and the game's allocation is made as asked (no
twin). `vkMapMemory` goes to the driver as before; shared memory is not
marked as mapped, because a CPU write reaches both GPUs. `vkFreeMemory`
frees the twin, then the game's allocation, then the pages; pages the game
did not free are unmapped after its device is destroyed. Non-coherent and
device-local host-visible types (resizable BAR) are not shared: step 7.

**Buffers.** `vkCreateBuffer` with sharing on chains
`VkExternalMemoryBufferCreateInfo` (host allocation) to the game's buffer
unless the game chained one, because a buffer bound to imported memory
must name the handle type at creation (VUID-vkBindBufferMemory-memory-
02985). A plain buffer (no flags, nothing chained by the game) gets a twin
with the same create info. `vkBindBufferMemory` binds the twin at the same
offset after checking the twin's requirements. `vkDestroyBuffer` destroys
the twin. A buffer in device memory has its contents followed per GPU, the
same as images (section 11), under its own key (`bufferKey`: bit 63
flipped, so a buffer's key never equals an image handle). A buffer in
shared memory is not followed: both GPUs see the same bytes.

**Recorded again on the twin**, with translated handles:
`vkCmdCopyBuffer`, `vkCmdCopyBufferToImage`, `vkCmdCopyImageToBuffer`,
`vkCmdUpdateBuffer` (its bytes are inline), `vkCmdFillBuffer`, and buffer
barriers in `vkCmdPipelineBarrier` and `vkCmdPipelineBarrier2`. A GPU
write into shared host memory (a copy into a host buffer, or an update or
fill of one) blocks the twin: read-backs stay on GPU0 by design. What a
write does to a buffer: all of it (offset 0, size `VK_WHOLE_SIZE` or at
least the buffer's size) or part. A partial write first in a frame makes
the buffer "kept" (the layer does not add up ranges).

**Test driver.** It gained `vkCmdUpdateBuffer` and `vkCmdFillBuffer` (they
write bytes at submit), maps imported host memory to its pages, and counts
as misuse a bind of another device's object or memory, and a bind of
imported host memory under a buffer created without the host-allocation
handle type (or under any image).

**What the tests show** (the probe on the test driver, 22 frames, odd
frames on GPU1; every case: all 22 presented colours right, misuse 0):

| Case | Result |
|---|---|
| `--scene=staged` (the CPU writes the colour into a host buffer, a copy takes it into the asset; step 2's test) | 11 crossings, 0 fallbacks, 0 out-of-date reads; 4 broadcasts (1 warm-up); 6 shared allocations (3 staging, 3 read-back), 6 buffer twins, no buffer followed per GPU. Before this slice: 0 crossings, 11 fallbacks |
| `--scene=buffer` (each update fills device-local buffer A, or writes its first 64 KiB with `vkCmdUpdateBuffer` and fills the rest, copies A into B; every frame copies B into its image) | 11 crossings, 0 fallbacks; 4 broadcasts (1 warm-up); 2 buffers followed, both kept (A conservatively: its update starts with a partial write) |
| `--scene=buffer --upload-every=5` (two updates in GPU1 frames) | 11 crossings; 5 broadcasts |
| `--scene=buffer-readback` (each update also copies B into a host buffer: a read-back) | the read-back blocks the update's twin: it runs on GPU0 only, GPU1's B is out of date, 0 crossings, 11 fallbacks, 11 out-of-date reads on GPU1 |
| `--scene=copy` (section 10) | as before; the read-back buffers' memory is now shared (3), and their copy blocks the twin with `vkCmdCopyImageToBuffer: a write into host memory (a read-back) stays on GPU0` |

Unit tests (`layer/tests/layer_logic_test.cpp`): shareable types (device-
local, resizable BAR, non-coherent, protected, past the count), page sizes
(rounding, bad alignment, overflow), write ranges, buffer keys, every "why no twin"
reason for buffers, shared and followed buffers, and a buffer and an image
with the same handle value followed apart in the tracker.

Mutations, each made in a copy of the source and the layer tests run (an
unchanged copy first: it passes):

| Mutation | Fails |
|---|---|
| a buffer's translation returns the game's handle | unit tests, probe |
| the twin does not import the host pages | probe |
| game buffers lack the host-allocation handle type | probe |
| a buffer copy into host memory is replayed on GPU1 | probe |
| buffer uses not noted | probe |
| `vkCmdUpdateBuffer` not recorded on the twin | probe |
| `vkCmdFillBuffer` not recorded on the twin | probe |
| `vkCmdCopyBuffer` not recorded on the twin | probe |
| `vkCmdCopyBufferToImage` not recorded on the twin | probe |
| twin buffers never bound | probe |
| every buffer write counted as whole | probe |
| device-local types shared too | unit tests |

**Limits** (all keep the frame on GPU0, or are open before a real GPU):
- An image the game binds to host-visible memory that the layer shared is
  not valid on a real driver (the image does not name the handle type);
  the test driver counts it as misuse. Before step 6: give such images
  (linear tiling) the handle type, or stop sharing an allocation once an
  image is bound to it.
- Adding the handle type to every buffer may change its memory types on a
  real driver, or be unsupported for some usages
  (`vkGetPhysicalDeviceExternalBufferProperties` is not asked). Not checked.
- `vkBindBufferMemory2`, `vkBindImageMemory2`, the `copy_commands2`
  commands (`vkCmdCopyBuffer2` and the rest) and buffer device addresses
  are not mirrored: their twins stay unbound, or the command blocks the
  twin, and the frame stays on GPU0.
- Each shared allocation is rounded up to the import alignment and pinned
  in both devices; many small host allocations cost a page each.
- Buffer barriers are recorded, but the test driver does not run barriers,
  so a wrong buffer barrier on the twin is not seen by these tests.

## Not checked

- Host→GPU1 bandwidth (downstream on the x4 link): not measured. It sets
  the budget for shared host memory and uploads. The tool is built and
  tested on the test driver only (section 12); it has not run on a GPU.
- The CPU cost of double recording on a real game.
- Equal shader group handles on two devices (ray tracing).
- Any of this on a real GPU.

## Sources

- `docs/P0-RESULTS.md` (link rates, Gen2 dip), `docs/link-paired-alloc.md`
  (equal device addresses, host memory in both GPUs),
  `docs/d3d12-phase-p4.md` section 5 (classes, example frame),
  `docs/dxvk-unmirrored.md` (ring copy failure mode, step F, CPU cost of
  double calls), `docs/p5-vulkan-layer.md` (routing, present path).
- NVIDIA, "SLI best practices: avoiding inter-frame dependencies":
  https://docs.nvidia.com/gameworks/content/technologies/desktop/sli_avoiding_dependencies.htm
- Microsoft, D3D12 linked GPU sample:
  https://learn.microsoft.com/en-us/samples/microsoft/directx-graphics-samples/d3d12-linked-gpu-sample-win32
- AMD, GDC 2017 "Explicit DirectX 12 Multi-GPU Rendering":
  https://gpuopen.com/download/GDC2017-Explicit-DirectX-12-Multi-GPU-Rendering.pdf
- NVIDIA developer forum on RTX 50 peer-to-peer (not supported):
  https://forums.developer.nvidia.com/t/p2p-issue-using-two-rtx-5090-gpus/326776
- No open-source layer that replays one device's commands on a second
  device was found (two searches; absence is not proof).
