# layer/: implicit Vulkan layer for native Vulkan games (P5)

The layer described in `docs/p5-vulkan-layer.md`, on its way to the AFR path.
Without the test switch it changes nothing a game can see: every call reaches
the driver with the same arguments and the driver's result comes back
unchanged. With the test switch on it records what the AFR path will need
(queues, which GPU each submission would run on, swapchain images), shows the
game one GPU of a same-model pair, and on the fake driver only adds the link's
extensions to the game's device and creates the twin device on the second
GPU. Nothing has run on a real GPU yet.

## For layer users

**What it does.** Open2GPU's layer is meant to let a native Vulkan game use
two graphics cards of the same model: every other frame is drawn on the
second card and copied to the first, which shows it. Today that runs only on
a fake test driver; on a real PC the layer does nothing a game can notice
(see "Not done yet").

**Off by default.** Installing the manifest does not turn it on. The Vulkan
loader loads the layer only into a process that has `OPEN2GPU_AFR=1` in its
environment, and even then the layer passes every call through unchanged
until the development switch below is also set.

**How to turn it on** (for testing; nothing to gain on a real game yet):

1. Make the loader see the manifest ("How to load it" below).
2. Start the game with `OPEN2GPU_AFR=1`, for example in Steam's launch
   options `OPEN2GPU_AFR=1 %command%`.
   Do not use this in a game that has anti-cheat or whose rules forbid third-party
   layers (see the warning in the [README](../README.md#warning)). The Open2GPU app
   never edits Steam launch options.
3. Only for development, on the fake driver: add `OPEN2GPU_AFR_TEST_HOOKS=1`.
   This switch goes away once the layer really splits frames.

**How to turn it off:** leave `OPEN2GPU_AFR` unset, or set
`DISABLE_OPEN2GPU_AFR=1` ("How to turn it off" below lists every way).

**What it never does:**

- It does not patch the game's code or files and does not inject itself: the
  Vulkan loader loads it through the documented layer interface. As a layer it
  does intercept the game's Vulkan calls, and it shows up as a loaded library
  in the game's process; anti-cheat may notice that.
- It does not hide from, get around or interfere with anti-cheat software.
  A game whose anti-cheat does not allow Vulkan layers should be run without
  it (`OPEN2GPU_AFR` unset or `DISABLE_OPEN2GPU_AFR=1`).
- It does not load into games that did not ask for it, and does nothing in
  games running through DXVK or VKD3D-Proton (they split work themselves).
- With the switch off it changes nothing: every call reaches the driver with
  the same arguments and the driver's result comes back unchanged (the tests
  compare the driver's call log byte for byte, on the fake driver; nothing has
  run on a real GPU yet).
- It installs no driver, changes no system setting and needs no root rights.

## How to load it

The layer is implicit: the Vulkan loader finds it through its manifest, and it
then loads only into processes that ask for it.

1. Build it (below). The build writes `<build>/manifest/` with the manifest
   and the library side by side.
2. Make the loader see the manifest, one of:
   - one process only, nothing installed:
     `VK_ADD_IMPLICIT_LAYER_PATH=<build>/manifest`
   - for the user: copy both files to `~/.local/share/vulkan/implicit_layer.d/`
     (the source manifest `VkLayer_open2gpu_afr.json` names the library without
     a path, so then put the library on the library search path instead).
3. Ask for it in the game's environment, for example in Steam's launch options
   `OPEN2GPU_AFR=1 %command%`.
   Do not use this in a game that has anti-cheat or whose rules forbid third-party
   layers (see the warning in the [README](../README.md#warning)). The Open2GPU app
   never edits Steam launch options.
4. Check it loaded: `VK_LOADER_DEBUG=layer` prints
   `Insert instance layer "VK_LAYER_OPEN2GPU_afr"`.

What the layer then does depends on the gate (`src/gate.h`), read once per
`vkCreateInstance`:

| Environment / engine | Loaded | Layer does |
|---|---|---|
| `OPEN2GPU_AFR` unset or not exactly `1` | no | nothing (the manifest keeps it out) |
| `DISABLE_OPEN2GPU_AFR` set (non-empty) | no | nothing, whatever else is set |
| `OPEN2GPU_AFR=1` | yes | pure pass-through |
| `OPEN2GPU_AFR=1`, engine `DXVK` or `vkd3d` | yes | pure pass-through (DXVK / VKD3D-Proton split the work themselves) |
| `OPEN2GPU_AFR=1 OPEN2GPU_AFR_TEST_HOOKS=1`, other engine | yes | hooks (below): records, twin device (fake driver only), one GPU of a same-model pair shown |

`OPEN2GPU_AFR_TEST_HOOKS=1` is a development switch while the AFR path is
built; it goes away when the layer really splits frames. Engine names are
compared exactly: `dxvk`, `DXVK-native`, `vkd3d-proton` and the like count as
ordinary games (`tests/layer_logic_test.cpp` lists the names checked).

## Log lines (`OPEN2GPU_LOG`)

Off by default: with `OPEN2GPU_LOG` unset (or anything but `1` or `2`) the
layer writes nothing, opens no file and adds no hook. With it set, it writes
`O2G:` lines to stderr and, when `OPEN2GPU_LOG_FILE=<path>` is set, also
appends them to that file (opened at a start line, closed after the last end
line). One line each, `key=value` fields separated by spaces; texts from the
game or driver are quoted, with `"` and `\` escaped and other bytes outside
printable ASCII as `\xHH`, cut at 96 bytes (`...`); a value of `none` means
"not given", `na` means "not measured".

| Value | Lines | Changes to pass-through |
|---|---|---|
| `1` | `start`, `device`, `end` | none on the call path; at `vkCreateDevice` the layer reads the GPU list and the chosen GPU's properties once for the device line |
| `2` | the same, plus present timing | on a device without the AFR hooks: one hook on `vkQueuePresentKHR` that notes the CPU time and calls down |

- `O2G: start` (each `vkCreateInstance`, whatever the gate says): `inst`
  (number in this process), `pid`, `commit`, `gate` (the gate's verdict, e.g.
  `"off: no OPEN2GPU_AFR_TEST_HOOKS=1"`), `log`, `log_file`
  (`opened`/`failed`/`unset`), `app`, `app_version`, `engine`,
  `engine_version`, `api` (what the game asked for), `layer_interface`,
  `instance_ext` (extensions the game enabled), `hooks` (`none`, `present`
  or `full`), `result`.
- `O2G: device` (each `vkCreateDevice`): `inst`, `dev`, `result`, `gpu`
  (name), `vendor`, `device`, `type`, `driver`, `gpus` (GPUs the driver
  lists), `index` (the chosen one in that list), `ext_requested`, and what the
  layer changed: `ext_added`, `queues_added`, `features_added` (all 0 when
  the gate is off), `hooks`.
- `O2G: end` (each `vkDestroyInstance`, or `inst=all reason=unload` when the
  library is unloaded with a logged instance still alive): counts for the
  whole process since the layer was loaded (`scope=process`): `devices`,
  `presents` (`na` when no hook saw them), `presents_timed`,
  `present_first_ms` and `present_last_ms` (since the first logged
  `vkCreateInstance`), `gaps`, `gap_median_ms`, `gap_p99_ms`, `gap_max_ms`
  (gaps between presents on the CPU clock; median and p99 are upper bounds
  at 0.1 ms resolution), `swapchains` (`na` without the hooks),
  `layer_objects` and its parts `own_devices`, `own_semaphores`, `own_pools`,
  `own_cmdbufs`, `own_images`, `own_memory`, `own_links` (objects the layer
  created itself), `ext_added`, `queues_added`, `features_added`, `not_ok`
  and `not_ok_first` (results other than `VK_SUCCESS` the layer handed back
  unchanged, and the first three), `not_forwarded` (calls the layer answered
  without calling down: an unknown handle or a broken loader chain).

For a pass-through run (`OPEN2GPU_AFR=1`, no test switch) the end line must
show `layer_objects=0`, `ext_added=0`, `queues_added=0`, `features_added=0`
and `not_forwarded=0`. `not_ok` counts what the driver answered (for example
`VK_SUBOPTIMAL_KHR` from a present), which the layer passes on as it is.
The lines look like this (fake driver, `OPEN2GPU_AFR=1 OPEN2GPU_LOG=2`, a
game that presents 7 frames; pid and commit replaced, the end line cut):

```
O2G: start inst=1 pid=4242 commit=<hash> gate="off: no OPEN2GPU_AFR_TEST_HOOKS=1" log=2 log_file=unset app=none app_version=0.0.0 engine="Game" engine_version=0.0.0 api=1.3.0 layer_interface=2 instance_ext=0 hooks=present result=VK_SUCCESS
O2G: device inst=1 dev=1 result=VK_SUCCESS gpu="fake GPU 0" vendor=0x1ffff device=0x2c05 type=discrete driver=0x0 gpus=2 index=0 ext_requested=1 ext_added=0 queues_added=0 features_added=0 hooks=present
O2G: end inst=1 reason=destroy scope=process hooks=present run_ms=0.025 devices=1 presents=7 presents_timed=7 present_first_ms=0.018 present_last_ms=0.024 gaps=6 gap_median_ms=0.001 ... layer_objects=0 own_devices=0 ... ext_added=0 queues_added=0 features_added=0 not_ok=7 not_ok_first=VK_SUBOPTIMAL_KHR,VK_SUBOPTIMAL_KHR,VK_SUBOPTIMAL_KHR not_forwarded=0
```

The tests (`tests/layer_steps_test.cpp`, `testLogLines`) check: nothing
written and no file created when off (unset, `0`, empty, `yes`, `11`), the
driver's call log then equal to the run without the layer; with `1` and the
gate off, the three lines on stderr and in the file, every pass-through
count 0, the same present and submit pointers as the driver's and only the
three extra driver calls named above; with `2`, the present hook, counts and
gaps, an escaped engine name; with the gate on and routing, the layer's own
objects and changes counted; the end line at unload. The formatting, the
gap quantiles and the result record are in `tests/layer_logic_test.cpp`.

## How to turn it off

Any one of these, from the narrowest to the widest:

- Leave `OPEN2GPU_AFR` unset: the default. The loader does not load the layer.
- `DISABLE_OPEN2GPU_AFR=1`: off even when `OPEN2GPU_AFR=1` is set somewhere
  else (a launcher, a profile). The loader honours it before loading the
  library, and the layer checks it again.
- `VK_LOADER_LAYERS_DISABLE=VK_LAYER_OPEN2GPU_afr`: the loader's own switch
  for one layer by name (loader 1.3.234 or newer).
  `VK_LOADER_LAYERS_DISABLE=~implicit~` turns off every implicit layer.
- Remove the manifest from `implicit_layer.d`: the loader no longer knows the
  layer.

The load test checks the first three (`no_env`, `disabled`, `loader_disable`).

## What is here

- `VkLayer_open2gpu_afr.json`: the manifest (install form). Layer name
  `VK_LAYER_OPEN2GPU_afr`, `enable_environment` `OPEN2GPU_AFR=1`,
  `disable_environment` `DISABLE_OPEN2GPU_AFR=1` (required for implicit layers).
- `src/afr_layer.cpp`: the layer, loader interface version 2.
  - Exports only `vkNegotiateLoaderLayerInterfaceVersion` and seven read-only
    diagnostics, `o2gAfrLayerCounters`, `o2gAfrLayerInstanceInfo`,
    `o2gAfrLayerDeviceInfo`, `o2gAfrLayerRouteHistory`,
    `o2gAfrLayerContentInfo`, `o2gAfrLayerFrameInfo` and `o2gAfrLayerDumpJson`
    (the other six as one JSON object for analysis tools,
    snprintf-style; format in `src/json_dump.h`) (`src/afr_layer.h`);
    `src/exports.map` keeps everything else, C++ template instances included,
    local. No symbol lookup in the game can bind to the layer by name.
  - Route history (`src/route_history.h`): every change of a device's route
    state (off / on / GPU0 only / lost) goes through one function, which
    records it. It starts when `vkCreateDevice` returns (`routeStateInitial`:
    1 when routing was set up, 0 when it stayed off) and keeps `routeStateMin`
    / `routeStateMax` over every state since, the number of changes
    (`routeStateChanges`), and the first 16 changes with the frame each
    happened in (`routeChanges`: presents seen before the change, from, to;
    `routeChangesDropped` counts the rest). So "routing stayed on for the
    whole run" is measured (initial 1, min = max = 1, no changes), not read
    from the final state. The JSON dump's device section ends with these keys;
    a dump without them comes from a layer from before the history.
  - Source commit (`src/source_commit.h`, `cmake/source_commit.cmake`): the
    build writes the commit of the tree it builds (hash of HEAD, `-dirty` when
    tracked files differ, `unknown` without git) at every build. The dump ends
    with `"build":{"commit":...}`, and the library keeps
    `o2g-source-commit=<commit>` as one string, which
    `tools/layerprobe/run-stage.sh` reads from the file.
  - `vkCreateInstance` / `vkCreateDevice`: read the next layer's entry points
    from the loader's chain info, advance the chain, call down once, fill the
    dispatch table (`src/dispatch.h`). The layer never creates an instance or
    a device of its own.
  - `vkDestroyInstance` / `vkDestroyDevice`: drop the layer's state, call down.
  - Every other command: the next layer's pointer, unchanged. A command the
    layer below does not have stays `NULL`, hook or not. The one exception is
    `OPEN2GPU_LOG=2` (above), which times `vkQueuePresentKHR`.
  - Log lines (`src/log_line.h`): the `O2G:` line format, the present-gap
    histogram (fixed buckets, no allocation) and the record of results other
    than `VK_SUCCESS`; pure code, tested without Vulkan.
- Hooks, only with the gate on. Except for the GPU list and a GPU1 frame's
  present (below), each calls down with the same arguments and returns the
  driver's result:

  | Commands | Records |
  |---|---|
  | `vkEnumeratePhysicalDevices`, `vkEnumeratePhysicalDeviceGroups(KHR)` | the GPU list the game sees, see below; counts below and shown in the instance info |
  | `vkCreateDevice` | twin device plan (`src/twin_plan.h`): a second GPU of the same model, the extensions it needs (the game's plus `VK_EXT_external_memory_host`, and `VK_KHR_external_semaphore_fd` when both GPUs have it). Then the link's extensions on the game's device and the twin itself, see below |
  | `vkGetDeviceQueue`, `vkGetDeviceQueue2` | queue handle, family and index |
  | `vkQueueSubmit`, `vkQueueSubmit2`, `vkQueueSubmit2KHR` | AFR routing (`src/routing.h`): frame N belongs to GPU N % 2 when a twin is planned. With submit routing on (below) the routed queue's submissions are split; otherwise every submission goes to the game's own device unchanged |
  | `vkAcquireNextImageKHR`, `vkAcquireNextImage2KHR` (routing on) | the acquire semaphore and its image, so it is never waited on GPU1 and a crossed present can wait it if the game did not |
  | `vkQueueWaitIdle`, `vkDeviceWaitIdle`, command pools and buffers | only while submit routing is on for the device (otherwise the driver's own pointers): the waits also cover the layer's queues, and each command buffer of the routed family has a twin on GPU1 |
  | `vkCreateSwapchainKHR`, `vkGetSwapchainImagesKHR`, `vkAcquireNextImageKHR`, `vkAcquireNextImage2KHR`, `vkDestroySwapchainKHR` | swapchain images and which ones the game holds (`src/swapchain_book.h`); odd sequences are counted, never changed. With routing on, also the swapchain's stand-in images on GPU1 (step 5) |
  | `vkQueuePresentKHR` | end of a frame; images handed back. With routing on, a GPU1 frame's image crosses the link and the present waits the layer's ready semaphore (which waits the game's) instead of the game's semaphores |

### The GPU list the game sees

With the gate on, the layer lists the GPUs below it and shows the game only
the first GPU of each model (same vendor and device ID, `visibleGpus` in
`src/twin_plan.h`): on a PC with two of the same card the game sees one GPU,
and the second one is left for the twin. GPUs of different models are all
shown. Device groups get the same filter (a group left empty is dropped). The
count and `VK_INCOMPLETE` rules are the usual ones, and the caller's `sType`
and `pNext` in group structs are left alone. The layer's own twin plan reads
the full list below it. `o2gAfrLayerInstanceInfo` reports the counts below
and shown and how many calls went through the hooks.

### The link's extensions on the game's device

The game's device and the twin share memory and semaphores, so both need the
link's extensions. With a twin planned and allowed (the same lock as the twin
below), the game's create info goes down as a copy whose extension list is
the game's own names, in its order, plus the link's names it did not enable
(`gameDeviceExtensions` in `src/twin_plan.h`). Only names the game's GPU
reports are added; if one is missing, none is. Nothing else in the create
info changes, and the game's view of the extension list is unchanged. The
twin gets the same list.

If the driver refuses the longer list with `VK_ERROR_EXTENSION_NOT_PRESENT`
although it reported the names, the layer resets the chain and creates the
game's device once more exactly as the game asked, and then creates no twin.
Any other error goes back to the game without a retry. The device info shows
how many names were added and why not.

### The twin device

With the gate on and a twin planned, `vkCreateDevice` creates the layer's own
device on the second GPU, after the game's device:

- through the loader's layer-device callback (`pfnLayerCreateDevice` from the
  instance chain): the loader builds the chain below this layer for it, so
  the twin is a normal loader device the game never sees;
- only if the game's device got the link's extensions (above);
- with the game's queue families, the planned extension list and a copy of
  the game's feature structs (`src/chain_copy.h`; an unknown struct stops it);
- its queue gets its dispatch pointer through the loader's data callback
  (`pfnSetDeviceLoaderData` from the device chain);
- destroyed through `pfnLayerDestroyDevice` before the game's device, after
  submit routing's teardown (below) has waited for its work.

**Locked to the test driver.** The twin is created only when both GPUs report
the fake driver's vendor ID (`kTestDriverVendorID`); on real GPUs it stays
planned. Lifting that takes a build with `O2G_LAYER_ALLOW_REAL_TWIN` **and**,
checked again at every `vkCreateDevice` (`src/real_twin_gate.h`):
`O2G_LAYER_REAL_OK_FILE` naming an existing file by absolute path, no
`GPU_STOP` file, no `GPU1_IN_VM` file (the second GPU handed to a virtual
machine) and no `GPU1_VM_ONLY` file (the second GPU kept for one) in that
file's folder, and, if `O2G_LAYER_STOP_FILE` is set,
no file there. The variables alone never unlock a default build. Such a build
waits for the second GPU to be back and the DXVK fork's step F gate; the
present path stays limited to the test driver even then. Tested on the fake
driver with a test-only build of the layer (`o2g_layer_realtwin_test`, no
manifest, loaded only by `layer_steps_realtwin_test`). Any failure leaves the
game's device as it is, with no twin; the reason is in the device info note.

### Submit routing (step 4)

`src/submit_plan.h` turns one game submit call into submissions on three
lanes; `afr_layer.cpp` makes them.

- **Lanes.** Game: the game's queue on GPU0. Twin: the twin's queue on GPU1.
  Order: one extra queue the layer adds to the game's device, in the routed
  family. Every semaphore signal and fence the game can see is made on the
  order lane, in the order the game submitted.
- **Strict order** (the same rule as the D3D12 path's merged fence in the
  DXVK fork's `docs/d3d12-phase-p4.md`, no looser): a signal the game sees for
  submit t happens only after the work of every earlier submit, on both GPUs.
  A queue runs its batches in order and a signal covers everything before it
  on that queue, so app order comes from the order lane itself; GPU0's own
  work is covered by a layer timeline semaphore (`done0`) that the order lane
  waits for.
- **GPU1 frames** (odd frame numbers): the batch runs the twins of the
  game's command buffers on the twin's queue. A game semaphore it waits for
  is first waited on the order lane, which then hands a one-shot binary
  semaphore to GPU1 (a "bridge"). GPU1's batch hands one back when it is
  done; the order lane waits for it and then makes the game's signals.
  Hand-offs work like core/link's FrameLink: signal on one GPU, export a
  sync_fd after that submit, import it (temporary) on the other GPU, wait it
  once. Acquire semaphores are never waited on GPU1; their wait moves to the
  order lane. Hand-off semaphores are pooled and reused only once the layer's
  counters show their wait ran.
- **Host relay instead** (built with `-DO2G_LAYER_HOST_RELAY=ON`, off by
  default; `src/sem_handoff.h`, `core/link/host_relay.h`): no semaphore
  crosses. A hand-off becomes a value on one of four layer timelines (per GPU
  and direction, valued by the plan's marker numbers): the signalling batch
  signals its GPU's timeline, the layer posts the hand-off to the device's
  relay after that submit, and the waiting batch is submitted at once,
  waiting on its own GPU's timeline, which the relay's worker signals from
  the host once the source value is reached. The present path's link posts to
  the same relay. No extension is needed beyond timeline semaphores; routing
  then also needs `vkSignalSemaphore` on both devices. The JSON dump's
  device `handoff` section counts what the relay did (posted, relayed,
  forced, wake-up to signal in ns). The Windows build keeps the stub
  (routing off) by default until the relay has run on Windows
  (docs/windows-link.md).
- **Routing is on only with** the gate on, a live twin with its queue, the
  game enabling timeline semaphores itself, `VK_KHR_external_semaphore_fd` on
  both GPUs (with the host relay: `vkSignalSemaphore` instead), a spare queue in the routed family (the family of the game's
  first queue) and every command it needs below the layer. Otherwise it stays
  off and the game's submissions reach the driver unchanged; the device
  info's route note says why. The routed queue is the first queue of that
  family the game submits to; other queues pass through (counted).
- **Turning off at run time.** A submit with a struct the plan does not know
  (anything but timeline values; `VkSubmitInfo2` with flags or `pNext`): the
  layer waits for its own queues, then passes that call and every later one
  through. The twin's submit failing: that submit is replayed on the order
  queue (same family) and the device stays GPU0-only. A hand-off to GPU1
  failing: the same. A hand-off back to GPU0 failing: the host waits for
  GPU1's batch once, then the order lane goes on without it. A command
  buffer without a twin: that submit stays on GPU0 (counted as a fallback).
- **Teardown** at `vkDestroyDevice`, before the twin goes: wait (5 s each,
  on the layer's own semaphores) for everything the layer submitted, stop the
  host relay if there is one (values still pending after a failed wait are
  signalled, counted as forced, so no queue keeps waiting on the host), then
  destroy its semaphores and twin pools. If that wait fails nothing the GPUs
  may still use is destroyed (core/link/teardown rule 2).
- **Not yet** (outside the content slice below): the commands recorded into
  a game command buffer are not copied into its twin, so a GPU1 frame runs
  empty command buffers. This is why the twin, and with it routing, is
  locked to the test driver.

### Content slice (`OPEN2GPU_AFR_CONTENT=1`, test driver only)

The first step of `docs/p5-gpu1-frame-content.md`: GPU1's frames carry the
game's real work for the smallest case. On only with routing on and both GPUs
on the test driver; off by default, with the reason in the dump.
- `src/twin_content.h`: the twin's memory type for a game allocation
  (`twinMemoryType`: same flags, same heap flags, same index first) and the
  table of game handles to twin handles (`ContentBook`: images, memory,
  swapchain stand-ins), with the reason a handle has no twin.
- Plain images and memory that is not host-visible get twins when the game
  creates them; `vkBindImageMemory` binds the twin at the same offset after
  checking the twin's requirements; mapped memory is marked and its images
  are not translated.
- `vkCmdPipelineBarrier(2)`, `vkCmdClearColorImage` and `vkCmdCopyImage` are
  recorded again on the twin command buffer with translated images
  (swapchain images become their stand-ins). Every other `vkCmd*` goes
  through a generated wrapper (`src/vk_cmd_list.h`; CMake writes the list of
  every `PFN_vkCmd*` in the Vulkan headers, 311 today) that blocks the twin
  command buffer, so its frame stays on GPU0 (the routing's fallback). A
  `vkCmd*` the headers do not know stops the content path for the device:
  every twin blocked, every frame on GPU0.
- Dump: `o2gAfrLayerContentInfo` / JSON `device.content` (`enabled`,
  `cmdsReplayed`, `cmdsBlocked` = twin command buffers blocked, images and
  memory mirrored or not, live twins, `note`: why it is off, or `on: ...`
  and the first command that blocked a twin).
- Per frame and contents across frames (`src/frame_track.h`,
  `docs/p5-gpu1-frame-content.md` section 11): every submit of a frame runs
  on the frame's GPU (a GPU1 frame that GPU1 cannot finish moves to GPU0
  after its earlier command buffers catch up there); the layer notes what
  each command buffer does to each image and, per image, which GPU's copy is
  current; warm-up submits, writes to images that live across frames, and
  unproven writes in GPU1 frames run on both GPUs (`planBoth` in
  `src/submit_plan.h`); a read of an out-of-date GPU1 copy keeps the frame
  on GPU0. Dump: `o2gAfrLayerFrameInfo` / JSON `device.frames`
  (`framesGpu1`, `framesMoved`, `framesSplit`, `submitsHeld`,
  `cmdBuffersCaughtUp`, `broadcasts`, `warmupBroadcasts`, `staleGpu1`,
  `staleGpu0`, `imagesTracked`, `imagesKept`).

### Present path (steps 5 and 6)

`src/image_link.h` is the interface the present path uses to move an image
from GPU1 to GPU0; `afr_layer.cpp` has the present hooks and its
implementation, `FrameLinkAdapter`, which drives core/link's `FrameLink`
(built into the layer from source, without linking the Vulkan loader).

- **Stand-in images.** At `vkCreateSwapchainKHR` the layer makes, for each
  swapchain image, an image on GPU1 (same size, format and usage, plus
  transfer source, in device-local memory) and a binary "ready" semaphore on
  GPU0. If one cannot be made, nothing is left behind and the device goes
  GPU0-only (note: "the twin's images for a swapchain could not be made").
- **The swapchain's images take the copy.** The layer adds transfer-
  destination use to the game's swapchain when the surface allows it
  (`vkGetPhysicalDeviceSurfaceCapabilitiesKHR`); otherwise the device goes
  GPU0-only (note: "the swapchain's images cannot take the link's copy").
- **One link per swapchain** (`FrameLinkAdapter`): a FrameLink from GPU1
  (the twin's queue) to GPU0 (the order queue, so the copy-in runs in the
  order lane and keeps the strict order; it is in the routed family, so no
  queue-family ownership transfer), a pinned host ring of 3 slots of one
  image each (`VK_EXT_external_memory_host`, imported into both devices),
  sync_fd hand-offs between the GPUs. The link's command buffers get their
  dispatch pointers from the loader's `pfnSetDeviceLoaderData`
  (`ExternalDevice::setLoaderData`). If the link cannot be made (a missing
  function, a failed import, no sync_fd), nothing of it is left and the
  device goes GPU0-only (note: "the link for a swapchain could not be made
  (...)").
- **A recreated swapchain keeps its link** when it is made from the old one
  (`oldSwapchain`) with the same size, format, layers, usage and image count:
  the old link drains (5 s), then the new swapchain takes the old one's
  stand-ins and link and gets its own present semaphores; no GPU1 images and
  no pinned host import are made in the middle of a run
  (`docs/link-aer-risks.md` item 7). Presents of the old swapchain's images
  are no longer crossed. A different size makes new stand-ins and a new link.
  Counted in `linkReuses`.
- **Layouts on GPU1.** The stand-ins start in `PRESENT_SRC_KHR` (one barrier
  from `UNDEFINED` when the link is made), the layout a game frame leaves a
  swapchain image in: a game must move the image to `PRESENT_SRC_KHR` before
  it presents, and the content slice replays the game's barriers on the
  stand-in, so a replayed frame ends there too. Per crossing, on the twin's
  queue in order after the frame: a barrier to `TRANSFER_SRC_OPTIMAL`,
  FrameLink's copy-out into the ring, a barrier back. The fake driver checks
  this chain as the commands run (`O2G_FAKE_ICD_EXEC=1`: every barrier's old
  layout, every clear's and copy's layout, and `PRESENT_SRC_KHR` at each
  present; a wrong one counts as misuse), so the probe's content cases
  (misuse 0) cover the stand-ins, the copy-in into the swapchain image and the
  layout it is presented in. Not covered: a game presenting from
  `SHARED_PRESENT_KHR` (shared presentable images). These barrier command buffers are recorded once
  (simultaneous use) and signal the adapter's own timeline, which the
  adapter's drain waits too.
- **A GPU1 frame's present** (routing on and the frame's last batch ran on
  GPU1, presented from a queue of the routed family): for each swapchain in
  the present, the link copies the stand-in into the ring (after the frame,
  `twinDone`) and from the ring into the swapchain image on the order queue
  (after the hand-off and once the image is free, `twinSeen`: the order lane
  passed the frame's relays), leaving it in `PRESENT_SRC_KHR` and signalling
  the link's timeline. An acquire semaphore of those images that no submit
  waited (a game may wait it in its present only) is waited first, by a gate
  batch on the order lane, and the copy-in waits the gate (a copy must not
  write an image the presentation engine still has). Then one batch on the
  order lane waits for the game's other present semaphores and every
  image's copy-in; it signals the image's ready semaphore
  and the layer's present timeline. The present goes down on the game's
  queue and swapchain (GPU0 only) and waits only the ready semaphore. Its
  result comes back unchanged. GPU0 frames, presents from another queue
  family (counted in `crossSkipped`, note says so), and presents while
  routing is off or GPU0-only go down as the game made them.
- **synchronization2.** FrameLink records `vkCmdPipelineBarrier2` and submits
  with `vkQueueSubmit2` on both devices. If the game's device does not enable
  synchronization2, the layer adds `VkPhysicalDeviceSynchronization2Features`
  to the game's device and the twin when the instance (the game's
  `apiVersion`) and both GPUs are Vulkan 1.3 and support it. A game whose own
  `VkPhysicalDeviceVulkan13Features` or synchronization2 struct leaves it off
  gets no routing (its struct is not changed; note says so), and so do GPUs
  without it.
- **Failures.** The link failing in a send (a submit or a hand-off) puts the
  device GPU0-only (note: "the link failed"); that present goes down as the
  game made it. If the barrier after a copy cannot be submitted, that frame
  still crosses and the link takes no more frames. If the gate's submit
  fails, the device goes GPU0-only and the acquires stay the game's present's
  to wait; if the link fails after the gate took them, the present waits the
  ready batch (that image shows what GPU0 left in it). An acquire semaphore the
  game waited on another queue is no longer the layer's to wait. A present
  returning `VK_ERROR_OUT_OF_DATE_KHR`, `VK_SUBOPTIMAL_KHR` or
  `VK_ERROR_DEVICE_LOST` is passed back as is.
- **A submit on GPU0 failing** (routing, gate, ready batch or the link's
  copy-in): out of memory puts the device GPU0-only and the layer completes
  the call (the game sees no error, every signal it expects is made, in
  order); any other error (device lost) makes the route "lost" (state 3):
  the error goes back unchanged and every later call goes down unchanged.
  Details in docs/p5-vulkan-layer.md, "Failed submits on GPU0".
- **`vkDestroySwapchainKHR`**: the layer waits until the link landed this
  swapchain's last image (and its GPU1 barriers ran) and its last ready batch
  ran, the driver destroys the swapchain (retiring its presents), then the
  layer shuts the link (its ring, imports, buffers, pools, semaphores) and
  destroys the stand-in images, their memory and the ready semaphores. If
  the wait fails they are left in place.
- **Swapchain formats.** The link copies the image into a ring slot and
  back tightly packed, so it takes every uncompressed single-plane colour
  format whose texel is 1, 2, 4, 8, 16 or 32 bytes: the 8-bit formats
  (`R8`, `R8G8`, `R8G8B8A8`, `B8G8R8A8`, `A8B8G8R8`), the 10-bit
  `A2R10G10B10` / `A2B10G10R10`, `B10G11R11_UFLOAT`, `E5B9G9R9_UFLOAT`, the
  16-bit packed formats (`R5G6B5`, `B5G6R5`, `R5G5B5A1`, `B5G5R5A1`,
  `A1R5G5B5`, `A1B5G5R5`, `R4G4B4A4`, `B4G4R4A4`, `A4R4G4B4`, `A4B4G4R4`),
  `R4G4`, `A8_UNORM`, and every `R16`, `R16G16`, `R16G16B16A16`, `R32`,
  `R32G32`, `R32G32B32A32`, `R64`, `R64G64`, `R64G64B64A64` format. A ring
  slot is width x height x texel bytes, rounded up to the host import
  alignment. **Still GPU0-only** (checked at `vkCreateSwapchainKHR`, before
  anything is made on GPU1; note: "the link does not copy swapchain format
  N"): block-compressed formats (BC, ETC2/EAC, ASTC, PVRTC), depth/stencil,
  multi-planar and 4:2:2 (YCbCr) formats, the 3, 6, 12 and 24-byte formats
  (`R8G8B8`, `B8G8R8`, `R16G16B16`, `R32G32B32`, `R64G64B64`: a copy's buffer
  offset must be a multiple of the texel size and the slots start at a power
  of two), and any format not in that list (extension formats included).
  Swapchains are in practice `B8G8R8A8` / `R8G8B8A8`, the 10-bit formats or
  `R16G16B16A16_SFLOAT` (HDR).
- **Teardown** at `vkDestroyDevice`, in core/link/teardown.h's order: drain
  the links, the presenter (its last ready batch, then the stand-ins of
  swapchains the game left), the links' objects, (no quiet step, no
  KeepAlive), then routing and the twin. A swapchain the game left keeps its
  ready semaphores: a queued present may still wait them and no wait covers a
  present. A failed drain leaves the links' and the presenter's objects in
  place (rule 2): a link FrameLink abandoned is kept, never destroyed, in a
  process-wide list. The steps taken are in the layer's counters
  (`lastTeardown`); `linkHostBytes` and `linkCopies` count the live rings and
  the copies sent.
- **Not yet:** a run on real GPUs (the copy commands are recorded and
  submitted only on the fake drivers, which run no commands, so no pixels
  have moved); the formats listed above as GPU0-only; the frame is shown as
  soon as its semaphores allow (no pacing).

## Tests (no GPU used)

- `tests/layer_logic_test.cpp`: the pure logic. Gate (env values, 40 engine
  names including look-alikes), routing (loading screens, fence-only submits,
  1000 frames), swapchain book (acquire ahead, double acquire, present of an
  image not held, recreation), twin plan (one GPU, different models, missing
  extensions), the visible GPU list, the game's extension list, the `O2G:`
  line format (escaping, cut, versions), the present-gap quantiles and the
  record of results that were not `VK_SUCCESS`. No Vulkan library at all.
- `tests/layer_unit.cpp`: the test is the loader and the driver. It opens the
  layer with `dlopen`, negotiates, builds the chain info by hand and checks
  exports, chain advance, the gate, pass-through pointers for every hookable
  command when the gate is off, the hooks when it is on (same arguments, the
  driver's results including errors), queue and submit records, the twin plan
  (and that the driver sees exactly the game's `vkCreateDevice` calls),
  swapchain bookkeeping, presents from 4 threads, and that with the gate off
  the layer asks the driver nothing beyond the game's own calls.
- `tests/layer_steps_test.cpp` + `tests/fake_env.h`: a fake loader and a fake
  driver that log every call, and a small game (instance, GPU list, device
  with a feature chain, swapchain, frames). With the gate off (7 ways) the
  driver's call log equals the log of the same game without the layer, byte
  for byte, and no loader callback is used. With it on: the twin device (its
  create info, queue, teardown order, and every way it is not created,
  including a real GPU with the OK-file switch set on the default build), and
  the GPU list the game sees (same model, different models, one GPU, counts,
  `VK_INCOMPLETE`, the caller's `pNext`), and the link's extensions on the
  game's device (checked against the list the fake driver reports; the game
  enabling some itself, a GPU without one, a driver refusing one, the lock).
  The fake chain has a layer below the tested one, so a chain that is not
  advanced or not reset shows up. Submit routing runs on simulated GPUs
  (`tests/gpu_sim.h`: queues in order, binary and timeline semaphores,
  fences, sync_fd export and temporary import, a random completion order):
  a richer game (3 frame slots with 2 command buffers each, acquire and
  render-done semaphores, a timeline across frames, fences, 12 frames;
  `vkQueueSubmit` and `vkQueueSubmit2`, 12 completion orders each) checks
  that odd frames run on the twin's queue, every signal and fence the game
  sees comes in app order after all earlier work on both GPUs, every wait is
  honoured, `vkQueueWaitIdle` covers the layer's queues, the fake driver sees
  no misuse (binary semaphore rules, cross-GPU semaphores, command buffer
  states, imports) and the layer's objects are gone after teardown. Also:
  routing off byte for byte (no timeline semaphores, no spare queue, no
  semaphore fd on GPU1), a submit struct the plan does not know, the twin's
  submit failing, a hand-off failing either way, and no twin command buffers.
  With the gate off the richer game's log is also byte for byte the same.
  The present path (16 completion orders): every GPU1 frame crosses once,
  after its frame and before its present; every present goes to the game's
  queue and swapchain; stand-ins on GPU1 only, in device-local memory, gone
  after teardown; the teardown order. Also: swapchain recreation,
  minimising (acquire out of date), recreation at the same size (the
  stand-ins and the ring are made once), a present returning out of date or
  device lost, the link failing, the acquire waited on another queue, a slow
  presentation engine, the device destroyed with its swapchain still there
  and with GPU1 hung (nothing in use is destroyed), no stand-in images, and
  DXVK and vkd3d staying off. The link (step 6): per crossing the fake driver
  sees the copy-out on the twin's queue after the frame and the copy-in on
  the order queue after the copy-out and before the present, with the image
  layouts it expects (barriers, copy source and destination layouts); one
  host ring imported on each device, freed at teardown; synchronization2
  added to both devices (or the game's own kept, or routing off when the
  game or the GPUs leave it off); transfer-destination use added to the
  swapchain, or GPU0-only when the surface does not allow it; GPU0-only with
  nothing left when the link cannot be made (failed host import on either
  device, no command buffers on GPU1); a FrameLink submit or the barrier
  after the copy failing; a present from another queue family not crossed; a
  game that waits the acquire only in its present (the copy-in still after
  the acquire, no semaphore waited twice), also with the link or the gate's
  submit failing. The fake GPUs track Vulkan's happens-before through
  semaphores (queue order alone orders nothing): a copy into a swapchain
  image not ordered after that image's acquire, or a command pool destroyed
  with a command buffer still pending, is misuse. Formats: 16 formats of
  1 to 32 bytes per texel (8-byte `R16G16B16A16`, `R32G32`, `R64` among
  them) cross with ring slots and copy offsets sized for them; 15 others
  (block-compressed, depth/stencil, multi-planar, 4:2:2, 3/6/12/24-byte,
  undefined, an unknown value) stay GPU0-only with nothing made on GPU1.
- Frame owners (`layer_steps_test`, `testFrameOwners`): per frame, which
  GPU ran each of the rich game's two batches and whether its present
  crossed, from the simulated GPUs' events. Frame N runs on GPU N % 2 (the
  layer's `RoutingTable`) and exactly GPU1's frames cross (6 seeds, both
  submit calls). The link failing at the third GPU1 frame (frame 5): frames
  1 and 3 crossed, frame 5 ran on GPU1 and is shown as GPU0 has it, every
  later frame (odd ones too) runs and presents on GPU0, nothing more is
  submitted to GPU1, the AFR rule's decisions are still counted, the route
  history has one change (frame 5, on to GPU0-only) and every present and
  submit the game makes succeeds. GPU0-only and then a swapchain of a new
  size: no stand-ins, no link, no host import made on GPU1. GPU0-only before
  any GPU1 frame (the twin's first submit failing), no stand-in images, and
  routing off: every frame on GPU0. Counter fix found by these tests: a
  submit whose twin lane never ran (the twin's submit failed, the game's
  batches replayed on the order queue) counted in `routedGpu1`; it now counts
  in `routedGpu0` (a GPU1 frame whose twin lane ran and whose relays then
  failed still counts in `routedGpu1`). `layer_logic_test`
  (`testOwnerRuleMatchesCore`): the layer's frame rule equals the core's
  owners at 1:1 with one warm-up frame (`core/afr/logical_owners.h`), 1000
  frames. Mutation check (not in ctest, about 4 minutes):
  `python3 -I layer/tests/owner_mutants.py`, 12 broken versions of the frame
  rule, the frame boundary, the crossing, the fall back to GPU0 only and the
  counters; 12 of 12 caught (2026-12-08).
- `tests/submit_plan_test.cpp`: the plan alone on the simulated GPUs: a
  random game (1-3 submits per frame, binary chains, a timeline across
  frames, fence-only submits, submits without signals, acquire and present),
  40 seeds plus a 20000-frame run, strict order checked per batch.
- `tests/loader_load_test.cpp` + `tests/fake_icd.cpp`: the system Vulkan
  loader with a fake CPU-only driver (one or two GPUs, a headless surface,
  a 3-image swapchain) and this layer as the only implicit layer. Each case
  runs 4 frames (acquire, submit, present) in a fresh process:

  | Case | Environment / engine | Expected |
  |---|---|---|
  | active | `OPEN2GPU_AFR=1 OPEN2GPU_AFR_TEST_HOOKS=1`, one GPU | hooks on, no twin |
  | active_two_gpus | same, two GPUs | hooks on, the game sees one GPU and one group, twin planned (not created), frames 1 and 3 would go to GPU1 |
  | afr_only | `OPEN2GPU_AFR=1` | loaded, pure pass-through |
  | no_env | (unset) | not loaded |
  | disabled | `OPEN2GPU_AFR=1 DISABLE_OPEN2GPU_AFR=1` | not loaded |
  | dxvk / vkd3d | `OPEN2GPU_AFR=1 OPEN2GPU_AFR_TEST_HOOKS=1`, engine `DXVK` / `vkd3d` | loaded, pure pass-through |
  | loader_disable | `OPEN2GPU_AFR=1`, `VK_LOADER_LAYERS_DISABLE=VK_LAYER_OPEN2GPU_afr` | not loaded |
  | twin_created | `OPEN2GPU_AFR=1 OPEN2GPU_AFR_TEST_HOOKS=1`, two GPUs reporting the test vendor ID | the game's device gets `VK_EXT_external_memory_host` (a name the fake driver reports), twin created through the real loader's callbacks, its queue dispatch set |
  | routed | as twin_created, the fake driver with a second queue, semaphores and `VK_KHR_external_semaphore_fd`; the game enables timeline semaphores and uses a command buffer, a fence and two semaphores | submit routing on through the real loader: the order queue and the twin's command buffers get their dispatch pointers, frames 1 and 3 run on the twin's queue and cross over the FrameLink adapter (3 stand-in images; the fake driver reports Vulkan 1.3 with synchronization2, host-pointer import and surface capabilities; per crossing one copy-out on the twin's queue and one copy-in on the order queue, recorded only; a 3-slot host ring imported on both devices), no wait the fake driver sees is unmet, every object (buffers, memory, query pools too) is gone after teardown |

  Every case also checks that each acquire, submit and present reached the
  driver exactly once, the driver's results came back unchanged, everything
  was destroyed, no other driver or layer library is mapped and no GPU device
  node is open. The loader is pointed at the fake driver and the layer with
  `VK_DRIVER_FILES`, `VK_ADD_IMPLICIT_LAYER_PATH`,
  `VK_LOADER_LAYERS_DISABLE=~implicit~` and
  `VK_LOADER_LAYERS_ALLOW=VK_LAYER_OPEN2GPU_afr`.
- `tests/run_loader_test.sh`: runs the load test in a bubblewrap sandbox: a
  minimal `/dev` without GPU nodes, empty system driver and layer manifest
  folders, private `HOME` and `/tmp` (a build folder under `/tmp` is mounted
  back in, read-only). The test refuses to run (exit 77, skipped) when it can
  see a GPU device node or a system driver manifest.
- `tests/check_deps.sh`: `ldd` of the layer, the fake driver and the test
  programs (the probe's too) shows no Vulkan loader or GPU driver library;
  the layer exports exactly its eight symbols and imports no `vk*` symbol.
- `handoff_test_sync_fd`, `handoff_test_win32`, `handoff_test_host_relay`
  (`tests/handoff_test.cpp`, built with `O2G_LAYER_HANDOFF_FORCE_WIN32` and
  `O2G_LAYER_HOST_RELAY`): the GPU hand-off seam `src/sem_handoff.h` on every
  backend: the extension, the export handle type, the commands each needs on
  a device (`canHandOff`), why a backend cannot hand off (the Windows stub
  always says why), and
  the sync_fd hand-off's calls on stand-in commands (one export, one temporary
  import that owns the fd; a failed import closes the fd once, -1 is never
  closed, a failed export imports nothing).
- `layer_steps_win32_handoff_test` (the same source as the steps test, built
  with `O2G_STEPS_WIN32_HANDOFF` against the test-only
  `o2g_layer_win32_handoff_test` library, the layer with the Windows
  hand-off): the twin is made, routing stays off with the stub's note, and
  the game's submissions reach the fake driver byte for byte as with no layer
  (docs/windows-link.md); the D3D12 fence query runs and finds nothing.
- `layer_steps_host_relay_test` (the same source, built with
  `O2G_STEPS_HOST_RELAY` against the test-only `o2g_layer_host_relay_test`
  library: the layer with the host relay, run in the calling thread through
  `O2G_LAYER_HOST_RELAY_MANUAL` since the fake driver is single-threaded):
  routing and the present path on, strict order and crossings as with
  sync_fd, no semaphore exported or imported, every posted value relayed and
  none forced (`handoff` section of the dump), and the D3D12 fence answer for
  each combination of GPUs that report it.
- `layer_steps_realtwin_test` (the same source, built with
  `O2G_STEPS_REAL_TWIN` against the test-only `o2g_layer_realtwin_test`
  library): on a real-vendor fake GPU every switch of `src/real_twin_gate.h`
  in turn (no, empty, relative or missing OK file, a folder, `GPU_STOP` next
  to it, the stop file, `GPU_STOP` appearing between two devices), the twin
  made once all hold, and the test driver needing none of them.
  `layer_logic_test` checks the rule itself on a made-up file system.
- `../tools/layerprobe/`: the bring-up probe and its tests (`layer_probe_logic`,
  and `layer_probe`, which runs the probe on the system loader with the fake
  driver above and this layer, in the same sandbox); see its README. The fake
  driver's probe switches (`O2G_FAKE_ICD_PCI`, `O2G_FAKE_ICD_EXEC`,
  `O2G_FAKE_ICD_PRESENT_LOG`, `O2G_FAKE_ICD_CORRUPT`,
  `O2G_FAKE_ICD_TIMESTAMPS`, `O2G_FAKE_ICD_LOSE_AT_SUBMIT`) are off in every
  test above. With
  `O2G_FAKE_ICD_EXEC=1` the fake driver checks that every command's objects
  belong to the command buffer's device (misuse is counted and the command
  dropped) and tracks image layouts as the commands run (a barrier from the
  wrong old layout, a clear or copy in the wrong layout, or a present of an
  image not in `PRESENT_SRC_KHR` is misuse too), and
  `O2G_FAKE_ICD_PRESENT_LOG` writes each presented image's colour: the
  probe's content cases use both.

```sh
cmake -S layer -B build/layer -G Ninja
cmake --build build/layer
ctest --test-dir build/layer --output-on-failure   # the load test needs bwrap
```

CI runs the same (`tools/ci/cpu-matrix.sh`, one variant per job): every
variant (gcc, clang, gcc and clang with ASan + UBSan, gcc and clang with
TSan) builds the layer into `build/matrix/<variant>/layer` and runs its
ctest; without bubblewrap the load test reports skipped, and the TSan
variants leave it out (the system loader is not instrumented).
`tools/ci/include-check.sh` covers `layer/src` and `layer/tests` too.

`layer_unit` includes a stress test (two submit threads, a frame loop, queue
lookups and swapchain churn at once). Run it under the sanitizers with a
separate build folder each:

```sh
for san in thread address,undefined; do
  cmake -S layer -B build/layer-$san -G Ninja -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_CXX_FLAGS="-fsanitize=$san -fno-omit-frame-pointer" \
    -DCMAKE_EXE_LINKER_FLAGS=-fsanitize=$san -DCMAKE_SHARED_LINKER_FLAGS=-fsanitize=$san
  cmake --build build/layer-$san && build/layer-$san/layer_unit && build/layer-$san/layer_logic_test
done
```

## Not done yet

- The twin device, and so submit routing and the present path, exist only
  on the fake driver; commands are not copied into the twin command buffers
  beyond the content slice (barriers, clears, image copies);
  the link's copies are recorded and submitted only to the fake drivers (no
  pixels have moved).
- Nothing has run with a real driver or a real game.
