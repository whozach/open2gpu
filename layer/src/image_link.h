// Open2GPU layer: how the present path moves a finished image from GPU1 to
// GPU0. SPDX-License-Identifier: MIT
//
// The shape is core/link's FrameLink::send(): the source image on GPU1 is
// ready once a GPU1 timeline reached a value, the destination image on GPU0
// is free once a GPU0 timeline reached a value, and the result is a GPU0
// timeline value at which the image has landed. The present path waits for
// that value before the game's present.
//
// The implementation is an adapter to core/link's FrameLink (afr_layer.cpp,
// FrameLinkAdapter): copy-out on GPU1 into a pinned host ring, sync_fd
// hand-off, copy-in on GPU0. One link per swapchain.
#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>

namespace o2g::layer {

struct LinkTicket {
    VkSemaphore landed = VK_NULL_HANDLE;  // GPU0 timeline
    uint64_t value = 0;                   // landed >= value: the image is in dst
};

class ImageLink {
public:
    virtual ~ImageLink() = default;
    // Queue the move of `src` (GPU1) into `dst` (GPU0). False if it could not
    // be queued; `gpu1Submitted` then says whether GPU1 work was submitted.
    virtual bool send(VkImage src, VkSemaphore srcReady, uint64_t srcValue, VkImage dst, VkSemaphore dstFree,
                      uint64_t dstValue, VkExtent2D extent, VkFormat format, LinkTicket& out,
                      bool& gpu1Submitted) = 0;
    // Wait (own timelines only, with a timeout) until `value` landed; 0 = everything sent so far.
    virtual bool drain(uint64_t value, uint64_t timeoutNs) = 0;
    // Destroy the link's objects. Only after a drain that succeeded; otherwise
    // nothing is destroyed (core/link/teardown.h rule 2). Idempotent.
    virtual void shutdown(bool drained) = 0;
    virtual uint64_t lastSent() const = 0;
    virtual uint64_t hostBytes() const = 0;  // pinned host memory it holds
    // After send() failed: the error, and whether it came from GPU0 (VK_SUCCESS: not a Vulkan error).
    virtual VkResult lastError(bool& onGpu0) const = 0;
};

}  // namespace o2g::layer
