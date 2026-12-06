// Open2GPU core/link: keep a lightly busy GPU's PCIe link from dropping to a
// lower generation. SPDX-License-Identifier: MIT
//
// Why: GPU1 sits on a chipset Gen4 x4 link. When it is only ~15-25% busy
// (e.g. copy-only, or < ~1.5 ms of rendering per 12 ms frame) the driver's
// power management drops the link to Gen2 for ~200 ms windows and frame
// copies take 8 ms instead of 2 ms. Busier GPU1 (>= ~2 ms render/frame) never
// dips. Measurements: docs/link-gen2-dip.md.
//
// What works: a tiny job on the GRAPHICS or COMPUTE engine every 1-2 ms.
// What does NOT work: the same job on the copy engine (transfer-only queue).
//
// Cost: about +6..13 W on that GPU, a sleeping thread (< 1% CPU).
#pragma once

#include "vk/device.h"

#include <vulkan/vulkan.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>

namespace o2g::link {

struct KeepAliveConfig {
    uint32_t periodUs = 2000;  // 1000-2000 tested; 5000 only halves the dips
    enum class Where {
        // Submit on dev.graphics(). The caller must hold *graphicsQueueLock
        // for its own submits to that queue (Vulkan queues are not thread-safe).
        SharedGraphicsQueue,
        // Own small VkDevice on the same GPU, so no queue sharing at all.
        OwnDevice,
    } where = Where::OwnDevice;
    std::mutex* graphicsQueueLock = nullptr;  // SharedGraphicsQueue only
    bool ownCompute = true;  // OwnDevice: compute-only family if the GPU has one, else graphics
};

class KeepAlive {
public:
    KeepAlive(core::Device& dev, const KeepAliveConfig& cfg);
    ~KeepAlive();
    KeepAlive(const KeepAlive&) = delete;
    KeepAlive& operator=(const KeepAlive&) = delete;

    uint64_t submits() const { return count_.load(); }
    std::string describe() const;

private:
    core::Device& dev_;
    KeepAliveConfig cfg_;
    // the device and queue the job runs on (dev_'s or our own)
    VkDevice vkdev_ = VK_NULL_HANDLE;
    bool ownDevice_ = false;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t family_ = ~0u;
    VkBuffer srcBuf_ = VK_NULL_HANDLE, dstBuf_ = VK_NULL_HANDLE;
    VkDeviceMemory srcMem_ = VK_NULL_HANDLE, dstMem_ = VK_NULL_HANDLE;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkCommandBuffer cb_ = VK_NULL_HANDLE;
    VkFence fence_ = VK_NULL_HANDLE;
    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::atomic<uint64_t> count_{0};

    void loop();
    void release();
};

}  // namespace o2g::link
