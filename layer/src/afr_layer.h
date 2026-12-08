// Open2GPU implicit Vulkan layer (P5): what the library exports besides the
// loader entry point. SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include <stdint.h>
#ifndef __cplusplus
#include <stdbool.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Read-only counters, for tests and diagnostics. Exported as
// "o2gAfrLayerCounters"; look it up with dlsym on the loaded library.
typedef struct O2gAfrLayerCounters {
    uint64_t instancesCreated;  // vkCreateInstance calls that succeeded below the layer
    uint64_t activeInstances;   // live instances the layer is active on
    uint64_t devicesCreated;    // vkCreateDevice calls that succeeded below the layer
    uint64_t activeDevices;     // live devices the layer is active on
    uint64_t presents;          // vkQueuePresentKHR calls that went through the layer's hook
    uint64_t liveInstances;     // instances the layer still tracks
    uint64_t liveDevices;       // devices the layer still tracks
    char lastTeardown[192];     // the steps of the last device teardown with routing, in order
} O2gAfrLayerCounters;

typedef void (*PFN_o2gAfrLayerCounters)(O2gAfrLayerCounters* out);

// What the layer recorded for one device. Exported as "o2gAfrLayerDeviceInfo";
// returns 0, or -1 for a device the layer does not know.
typedef struct O2gAfrDeviceInfo {
    uint32_t active;                // hooks installed on this device
    uint32_t gate;                  // o2g::layer::Gate of its instance (0 = on)
    uint32_t twinPlanned;           // a second GPU of the same model with every needed extension
    uint32_t twinCreated;           // the layer created its device on the second GPU
    uint32_t twinQueueReady;        // the twin's queue has its dispatch pointer (loader data callback)
    uint32_t twinLive;              // the twin device still exists
    uint32_t physicalDeviceCount;   // GPUs the instance lists
    uint32_t gameGpuIndex;          // the game's GPU in that list (UINT32_MAX = unknown)
    uint32_t twinGpuIndex;          // the twin's GPU in that list (UINT32_MAX = none)
    uint32_t twinRequestedExtensions;
    uint32_t twinMissingExtensions;
    uint32_t gameExtensionsAdded;   // link extensions the layer added to the game's device
    uint32_t queuesSeen;            // distinct queues from vkGetDeviceQueue / vkGetDeviceQueue2
    uint64_t frame;                 // presents seen = index of the current frame
    uint64_t submits;               // vkQueueSubmit / vkQueueSubmit2(KHR) calls
    uint64_t submitBatches;
    uint64_t submitsWouldGpu0;      // AFR rule: frame N on GPU N % 2
    uint64_t submitsWouldGpu1;
    uint64_t submitsForwarded;      // calls sent down to the game's device (all of them)
    uint64_t swapchainsLive;
    uint64_t swapchainImages;       // images of live swapchains
    uint64_t acquires;
    uint64_t presentedImages;
    uint64_t swapchainAnomalies;    // odd acquire/present sequences (counted, never changed)
    uint32_t routeState;            // 0 off (pass-through), 1 on (frames split), 2 GPU0 only (twin failed), 3 lost (GPU0 failed)
    uint32_t routeReserved;
    uint64_t routedGpu0;            // game submit calls planned for GPU0 (strict path)
    uint64_t routedGpu1;            // game submit calls sent to the twin
    uint64_t bridges;               // GPU1 batches that wait a game semaphore through the order queue
    uint64_t handoffs;              // sync_fd hand-offs between the GPUs
    uint64_t acquireWaitsMoved;     // acquire semaphores waited on GPU0 instead of GPU1
    uint64_t twinCmdBuffers;        // live twin command buffers
    uint64_t fallbacks;             // GPU1 frames' submits kept on GPU0 (a command buffer without a twin)
    uint64_t otherQueueSubmits;     // submits on queues that are not routed (passed through)
    uint64_t crossings;             // GPU1 frames' images sent to GPU0 over the link before their present
    uint64_t crossSkipped;          // GPU1 frames presented without crossing (see routeNote)
    uint64_t twinImages;            // live images on GPU1 that stand for swapchain images
    uint64_t linkHostBytes;         // pinned host memory of the live links (core/link FrameLink, one per swapchain)
    uint64_t linkCopies;            // copy-outs on GPU1 / copy-ins on GPU0 the links recorded
    uint64_t linkReuses;            // swapchains recreated with the same size and format that kept their link
    char routeNote[128];
    char twinNote[256];
} O2gAfrDeviceInfo;

typedef int (*PFN_o2gAfrLayerDeviceInfo)(void* device, O2gAfrDeviceInfo* out);

// How one device's route state (routeState above) changed over the run.
// Exported as "o2gAfrLayerRouteHistory"; returns 0, or -1 for a device the
// layer does not know. The history starts when vkCreateDevice returns
// (`initial`: 1 when routing was set up, 0 when it stayed off); min and max
// cover `initial` and every later state; `changes` counts every change after
// the start, the first 16 are in `first` with the frame they happened in
// (presents seen before the change). A separate struct, so O2gAfrDeviceInfo
// keeps its layout.
typedef struct O2gAfrRouteChange {
    uint64_t frame;
    uint32_t from;
    uint32_t to;
} O2gAfrRouteChange;

typedef struct O2gAfrRouteHistory {
    uint32_t initial;
    uint32_t min;
    uint32_t max;
    uint32_t current;
    uint64_t changes;
    uint32_t kept;  // entries in `first`
    uint32_t reserved;
    O2gAfrRouteChange first[16];
} O2gAfrRouteHistory;

typedef int (*PFN_o2gAfrLayerRouteHistory)(void* device, O2gAfrRouteHistory* out);

// The content slice for one device (OPEN2GPU_AFR_CONTENT=1, test driver
// only; docs/p5-gpu1-frame-content.md): whether it is on, the commands
// recorded again on the twin, the commands that kept a twin command buffer
// (and so its frame) off GPU1, and the twin images and memory. Exported as
// "o2gAfrLayerContentInfo"; returns 0, or -1 for a device the layer does not
// know.
typedef struct O2gAfrContentInfo {
    uint32_t enabled;
    uint32_t reserved;
    uint64_t cmdsReplayed;       // commands recorded again on a twin command buffer
    uint64_t cmdsBlocked;        // commands that blocked a twin command buffer
    uint64_t imagesMirrored;     // game images that got a twin (since vkCreateDevice)
    uint64_t imagesNotMirrored;  // game images that did not
    uint64_t memoryMirrored;     // game allocations that got a twin
    uint64_t memoryNotMirrored;
    uint64_t liveTwinImages;     // twin images and allocations that exist now
    uint64_t liveTwinMemory;
    char note[160];              // why it is off; or "on: ..." and the first command that blocked a twin
    uint64_t buffersMirrored;    // game buffers that got a twin (build-order step 2)
    uint64_t buffersNotMirrored;
    uint64_t memoryShared;       // game allocations in host pages shared by both devices (of them, also in liveTwinMemory)
    uint64_t liveTwinBuffers;
} O2gAfrContentInfo;

typedef int (*PFN_o2gAfrLayerContentInfo)(void* device, O2gAfrContentInfo* out);

// Per-frame routing and contents across frames for one device
// (src/frame_track.h; docs/p5-gpu1-frame-content.md sections 5 and 6).
// Exported as "o2gAfrLayerFrameInfo"; returns 0, or -1 for a device the layer
// does not know. The broadcast and stale counts need the content switch.
typedef struct O2gAfrFrameInfo {
    uint64_t framesGpu1;          // frames whose first submit went to GPU1
    uint64_t framesMoved;         // GPU1 frames moved to GPU0 by a later submit (their command buffers caught up)
    uint64_t framesSplit;         // GPU1 frames that had to move but could not catch up (split across the GPUs)
    uint64_t submitsHeld;         // submits GPU1 could run, kept on GPU0 because their frame is GPU0's
    uint64_t cmdBuffersCaughtUp;  // game command buffers run on GPU0 after their frame moved
    uint64_t broadcasts;          // submits run on both GPUs
    uint64_t warmupBroadcasts;    // of them, before the first present
    uint64_t staleGpu1;           // submits kept off GPU1: they read an image whose GPU1 copy is out of date
    uint64_t staleGpu0;           // submits that read on GPU0 an image only GPU1 had (no copy-across yet)
    uint64_t imagesTracked;       // twin images the layer follows
    uint64_t imagesKept;          // of them, seen holding contents across frames
    uint64_t buffersTracked;      // twin buffers in device memory the layer follows
    uint64_t buffersKept;         // of them, seen holding contents across frames
} O2gAfrFrameInfo;

typedef int (*PFN_o2gAfrLayerFrameInfo)(void* device, O2gAfrFrameInfo* out);

// What the layer recorded for one instance: the GPU list below the layer and
// what the game sees. Exported as "o2gAfrLayerInstanceInfo"; returns 0, or -1
// for an instance the layer does not know.
typedef struct O2gAfrInstanceInfo {
    uint32_t gate;              // o2g::layer::Gate (0 = on)
    uint32_t enumerateCalls;    // vkEnumeratePhysicalDevices calls through the layer's hook
    uint32_t groupCalls;        // vkEnumeratePhysicalDeviceGroups(KHR) calls through the hook
    uint32_t gpusBelow;         // GPUs the layer below lists (last call)
    uint32_t gpusShown;         // GPUs the game sees (last call)
    uint32_t groupsBelow;       // device groups below (last call)
    uint32_t groupsShown;       // device groups the game sees (last call)
} O2gAfrInstanceInfo;

typedef int (*PFN_o2gAfrLayerInstanceInfo)(void* instance, O2gAfrInstanceInfo* out);

// Everything above as one JSON object (format in src/json_dump.h), for
// analysis tools. Exported as "o2gAfrLayerDumpJson". instance and device may
// be null (their sections are then null, as for one the layer does not know).
// Works like snprintf: writes at most size-1 bytes and a NUL (when size > 0)
// and returns the full length without the NUL, so a caller can ask with
// size 0 first. Read-only; safe to call from any thread. The device section
// also holds the route history (O2gAfrRouteHistory).
typedef size_t (*PFN_o2gAfrLayerDumpJson)(void* instance, void* device, char* buf, size_t size);

#ifdef __cplusplus
}
#endif
