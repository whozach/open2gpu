// Open2GPU layer: which GPU a queue submission would run on. Pure logic, no
// Vulkan. SPDX-License-Identifier: MIT
//
// Alternate-frame rule: frame N runs on GPU N % 2; a present ends a frame.
// Without a twin device every frame stays on GPU0. The table records the
// decision; whether the work really goes to GPU1 is the layer's routing path
// (src/submit_plan.h), which reports where each call went.
#pragma once

#include <cstdint>

namespace o2g::layer {

enum class Gpu : uint8_t { Gpu0 = 0, Gpu1 = 1 };

struct RoutingCounts {
    uint64_t frame = 0;          // presents seen so far = index of the current frame
    uint64_t submits = 0;        // vkQueueSubmit* calls
    uint64_t batches = 0;        // submit infos in them
    uint64_t wouldGpu0 = 0;      // calls the AFR rule sends to GPU0
    uint64_t wouldGpu1 = 0;      // calls the AFR rule sends to GPU1
    uint64_t forwardedGpu0 = 0;  // calls whose work went to the game's device (GPU0)
    uint64_t forwardedGpu1 = 0;  // calls whose work went to the twin (GPU1)
    uint64_t emptySubmits = 0;   // calls with no batch (fence signal only)
};

class RoutingTable {
public:
    explicit RoutingTable(bool twinPlanned = false) : twin_(twinPlanned) {}

    bool twinPlanned() const { return twin_; }

    // The AFR rule for the current frame.
    Gpu target() const { return (twin_ && (c_.frame & 1u)) ? Gpu::Gpu1 : Gpu::Gpu0; }

    // Record one vkQueueSubmit*/2 call with `batchCount` submit infos, and
    // where its work was actually sent (GPU0 unless the layer routed it).
    Gpu recordSubmit(uint32_t batchCount, Gpu sentTo = Gpu::Gpu0) {
        c_.submits++;
        c_.batches += batchCount;
        if (batchCount == 0) c_.emptySubmits++;
        (target() == Gpu::Gpu1 ? c_.wouldGpu1 : c_.wouldGpu0)++;
        (sentTo == Gpu::Gpu1 ? c_.forwardedGpu1 : c_.forwardedGpu0)++;
        return sentTo;
    }

    // One vkQueuePresentKHR call ends the frame, however many swapchains it names.
    void recordPresent() { c_.frame++; }

    const RoutingCounts& counts() const { return c_; }

private:
    bool twin_;
    RoutingCounts c_;
};

}  // namespace o2g::layer
