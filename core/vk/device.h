// Open2GPU core: one VkDevice per physical GPU. SPDX-License-Identifier: MIT
#pragma once

#include "vk/instance.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace o2g::core {

struct Queue {
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t family = ~0u;
    VkCommandPool pool = VK_NULL_HANDLE;  // RESET_COMMAND_BUFFER, one per queue
    bool valid() const { return queue != VK_NULL_HANDLE; }
};

class Device {
public:
    struct Options {
        // Also create a queue on a dedicated copy-engine family (no graphics,
        // no compute) when the GPU has one. Falls back to the graphics queue.
        bool transferQueue = true;
        // Hard cap on device-local memory this Device may allocate. Keeps
        // tests well inside what is free next to other apps' VRAM use.
        uint64_t vramCapBytes = 1024ull << 20;
        // Keep at least this much of the heap budget free for others.
        uint64_t vramReserveBytes = 256ull << 20;
        // Extra device extensions. Required ones throw if missing.
        std::vector<std::string> requiredExtensions;
        std::vector<std::string> optionalExtensions;
        bool bufferDeviceAddress = false;
        // Same device address for mirrored buffers on two GPUs (core/link
        // paired chunks). Implies bufferDeviceAddress.
        bool bufferDeviceAddressCaptureReplay = false;
    };

    Device(const Instance& inst, const GpuInfo& gpu, const Options& opts);
    ~Device();
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;

    VkDevice handle() const { return dev_; }
    VkPhysicalDevice phys() const { return gpu_.phys; }
    const GpuInfo& gpu() const { return gpu_; }
    std::string label() const;  // "gpu1 (0000:07:00.0, NVIDIA ...)"

    Queue& graphics() { return gfx_; }
    // Dedicated copy queue, or the graphics queue if there is none.
    Queue& transfer() { return xfer_.valid() ? xfer_ : gfx_; }
    bool hasDedicatedTransfer() const { return xfer_.valid(); }

    bool extensionEnabled(const char* name) const;
    const VkPhysicalDeviceProperties& properties() const { return props_; }
    const VkPhysicalDeviceMemoryProperties& memoryProperties() const { return mem_; }

    // ~0u if no type matches. All 'required' bits set, all 'avoid' bits clear.
    uint32_t findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags required,
                            VkMemoryPropertyFlags avoid = 0) const;

    // Allocates with VRAM accounting: device-local allocations that would pass
    // the cap or the heap budget throw a std::runtime_error with a clear
    // message instead of failing deep in the driver.
    VkDeviceMemory allocate(const VkMemoryRequirements& req, VkMemoryPropertyFlags required,
                            VkMemoryPropertyFlags avoid = 0, const void* allocNext = nullptr);
    void free(VkDeviceMemory mem);
    uint64_t deviceLocalAllocated() const { return localBytes_; }

    // Device-local heap budget and usage of this process (VK_EXT_memory_budget;
    // zeros if not available).
    void deviceLocalBudget(uint64_t& budget, uint64_t& usage) const;

    // ---- GPU timestamps -> CLOCK_MONOTONIC
    double timestampPeriodNs() const { return props_.limits.timestampPeriod; }
    uint32_t timestampValidBits() const { return gfxTimestampBits_; }
    bool hasCalibratedClock() const { return getCalibrated_ != nullptr; }
    // Takes a fresh (GPU ticks, CLOCK_MONOTONIC) pair. Cheap; call now and then.
    void calibrateClock();
    // Converts GPU timestamp ticks to monotonicNs() (needs a calibration).
    int64_t ticksToMonotonicNs(uint64_t ticks) const;

private:
    const GpuInfo& gpu_;
    Options opts_;
    VkDevice dev_ = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties props_{};
    VkPhysicalDeviceMemoryProperties mem_{};
    std::vector<std::string> enabledExts_;
    Queue gfx_, xfer_;
    uint32_t gfxTimestampBits_ = 0;

    std::mutex memMutex_;
    std::unordered_map<VkDeviceMemory, std::pair<uint64_t, bool>> allocs_;  // size, local
    uint64_t localBytes_ = 0;

    PFN_vkGetCalibratedTimestampsKHR getCalibrated_ = nullptr;
    uint64_t calTicks_ = 0;
    int64_t calMonoNs_ = 0;

    void createQueue(Queue& q);
};

}  // namespace o2g::core
