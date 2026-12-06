// Open2GPU afrtest: synthetic GPU-bound scene, rendered offscreen on one
// device. SPDX-License-Identifier: MIT
#pragma once

#include "vk/device.h"
#include "vk/resources.h"

#include <cstdint>
#include <vector>

namespace afrtest {

class SyntheticScene {
public:
    struct Config {
        uint32_t width = 2560, height = 1440;
        uint32_t inflight = 2;   // frames queued on this GPU at once (ring of targets)
        bool readback = false;   // allocate host buffers so frames can be hashed/dumped
    };

    struct Result {
        uint64_t frame = 0;
        uint64_t tsBegin = 0, tsEnd = 0;  // GPU timestamp ticks
        bool hasPixels = false;
        const uint8_t* pixels = nullptr;  // RGBA8, width*height*4, valid until the slot is reused
    };

    SyntheticScene(o2g::core::Device& dev, const Config& cfg);
    ~SyntheticScene();
    SyntheticScene(const SyntheticScene&) = delete;
    SyntheticScene& operator=(const SyntheticScene&) = delete;

    // Records and submits 'frame'. The slot it uses must be free: call
    // wait() for frame - inflight first (the frame loop does this).
    void submit(uint64_t frame, uint32_t steps, bool copyOut);
    // Blocks until 'frame' is done (throws after timeoutNs).
    Result wait(uint64_t frame, uint64_t timeoutNs = 5'000'000'000ull);

    uint32_t inflight() const { return cfg_.inflight; }
    uint64_t vramBytes() const;

private:
    struct Slot {
        o2g::core::Image target;
        o2g::core::Buffer readback;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        uint64_t frame = ~0ull;
        bool copied = false;
    };

    o2g::core::Device& dev_;
    Config cfg_;
    std::vector<Slot> slots_;
    VkPipelineLayout layout_ = VK_NULL_HANDLE;
    VkPipeline pipe_ = VK_NULL_HANDLE;
    VkQueryPool queries_ = VK_NULL_HANDLE;
    VkSemaphore timeline_ = VK_NULL_HANDLE;  // value f+1 = frame f done
};

}  // namespace afrtest
