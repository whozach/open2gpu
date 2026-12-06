// Open2GPU afrtest: synthetic GPU-bound scene, rendered offscreen on one
// device. SPDX-License-Identifier: MIT
#pragma once

#include "vk/device.h"
#include "vk/resources.h"

#include <cstdint>
#include <mutex>
#include <vector>

namespace afrtest {

class SyntheticScene {
public:
    struct Config {
        uint32_t width = 2560, height = 1440;
        uint32_t inflight = 2;   // frames queued on this GPU at once (ring of targets)
    };

    struct Result {
        uint64_t frame = 0;
        uint64_t tsBegin = 0, tsEnd = 0;  // GPU timestamp ticks
    };

    SyntheticScene(o2g::core::Device& dev, const Config& cfg);
    ~SyntheticScene();
    SyntheticScene(const SyntheticScene&) = delete;
    SyntheticScene& operator=(const SyntheticScene&) = delete;

    // Records and submits 'frame' into the next slot of the ring (slots are
    // used in turn). The caller keeps at most inflight() frames in use on this
    // GPU and only reuses a slot once nothing reads its image any more.
    // When done, the target is in TRANSFER_SRC_OPTIMAL and timeline() >= frame+1.
    void submit(uint64_t frame, uint32_t steps);
    // Blocks until 'frame' is done (throws after timeoutNs).
    Result wait(uint64_t frame, uint64_t timeoutNs = 5'000'000'000ull);

    VkImage image(uint64_t frame) const;  // target 'frame' was rendered into
    VkSemaphore timeline() const { return timeline_; }
    uint32_t inflight() const { return cfg_.inflight; }
    uint64_t vramBytes() const;

private:
    struct Slot {
        o2g::core::Image target;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        uint64_t frame = ~0ull;
    };
    const Slot& slotOf(uint64_t frame) const;
    uint64_t submitted_ = 0;  // frames submitted on this GPU (slot = submitted_ % inflight)
    // submit() may run on another thread than wait()/image(): guards Slot::frame.
    mutable std::mutex slotMu_;

    o2g::core::Device& dev_;
    Config cfg_;
    std::vector<Slot> slots_;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipe_ = VK_NULL_HANDLE;
    VkQueryPool queries_ = VK_NULL_HANDLE;
    VkSemaphore timeline_ = VK_NULL_HANDLE;  // value f+1 = frame f done
};

}  // namespace afrtest
