// Open2GPU core: moving a finished frame from one GPU to another.
// SPDX-License-Identifier: MIT
//
// The AFR loop only talks to this interface. Implementations:
//   * core/afr/cpu_transport.h  CpuCopyTransport: CPU memcpy stand-in
//   * core/link (FrameLink)     pinned host ring imported into both GPUs,
//                               copy engines, sync_fd hand-off (the real one)
//
// Rules for every implementation:
//   * One thread calls send().
//   * Only the transport submits to the two devices' transfer() queues.
//   * Images are created with CONCURRENT sharing over the device's graphics
//     and transfer families (core::createImage2D(..., shareWithTransfer=true)),
//     have the extent/format given at construction, one mip, one layer.
//   * Devices may need extra extensions (o2g::link::requiredDeviceExtensions()
//     for FrameLink) in core::Device::Options before they are created.
#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>

namespace o2g::core {

class FrameTransport {
public:
    struct Done {
        VkSemaphore sem = VK_NULL_HANDLE;  // timeline on the DESTINATION device
        uint64_t value = 0;                // sem >= value: dst holds the pixels
    };
    struct Stats {
        uint64_t copies = 0;
        double p50Ms = 0.0, p95Ms = 0.0;  // per-copy time as the transport measures it
        uint64_t slowCopies = 0;          // copies over ~6 ms (e.g. GPU1 link at Gen2)
    };

    virtual ~FrameTransport() = default;
    virtual const char* name() const = 0;

    // Copies 'src' (source GPU) into 'dst' (destination GPU) for one frame.
    // Before: src is in TRANSFER_SRC_OPTIMAL and holds the frame once srcReady
    //   (timeline on the source device) reaches srcReadyValue. dst is not in
    //   use; its old content is discarded.
    // After: once Done.sem >= Done.value, dst holds the pixels in
    //   dstFinalLayout and src is no longer read.
    // Returns without waiting for this frame's GPU work; may block only while
    // every slot of its ring is busy.
    virtual Done send(uint64_t frame, VkImage src, VkSemaphore srcReady, uint64_t srcReadyValue,
                      VkImage dst, VkImageLayout dstFinalLayout) = 0;

    virtual Stats stats() const = 0;

    // Copy time of 'frame' (source copy-out start -> destination copy-in end,
    // GPU timestamps), once that frame's copy has landed; 0 = not measured or
    // not known (yet). For the frame logs only: no pacing decision may use it.
    // Never blocks.
    virtual int64_t copyNs(uint64_t /*frame*/) { return 0; }
};

}  // namespace o2g::core
