// Open2GPU core: CPU-memcpy frame transport (stand-in / fallback).
// SPDX-License-Identifier: MIT
//
// Source GPU copy engine: image -> host-visible buffer of the source device.
// Worker thread: waits for that, memcpy into a host-visible buffer of the
// destination device, then submits the destination copy engine:
// buffer -> image. No memory is shared between the devices, so it works on
// any driver, but it costs one CPU memcpy per frame (about a CPU core at
// high rates, P0). The real path is core/link's FrameLink.
#pragma once

#include "afr/transport.h"
#include "vk/device.h"
#include "vk/resources.h"

#include "metrics/dist.h"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace o2g::core {

class CpuCopyTransport final : public FrameTransport {
public:
    CpuCopyTransport(Device& src, Device& dst, VkExtent2D extent, uint32_t bytesPerPixel,
                     uint32_t slots = 3);
    ~CpuCopyTransport() override;
    CpuCopyTransport(const CpuCopyTransport&) = delete;
    CpuCopyTransport& operator=(const CpuCopyTransport&) = delete;

    const char* name() const override { return "cpu-memcpy"; }
    Done send(uint64_t frame, VkImage src, VkSemaphore srcReady, uint64_t srcReadyValue,
              VkImage dst, VkImageLayout dstFinalLayout) override;
    Stats stats() const override;  // per-copy time = CPU memcpy + dst submit

private:
    struct Slot {
        Buffer srcBuf, dstBuf;
        VkCommandBuffer srcCmd = VK_NULL_HANDLE, dstCmd = VK_NULL_HANDLE;
    };
    struct Job {
        uint64_t id;
        size_t slot;
        VkImage dst;
        VkImageLayout dstLayout;
    };

    Device& src_;
    Device& dst_;
    VkExtent2D extent_;
    VkDeviceSize bytes_;
    std::vector<Slot> slots_;
    VkSemaphore srcCopied_ = VK_NULL_HANDLE;  // source device, value = id
    VkSemaphore dstDone_ = VK_NULL_HANDLE;    // destination device, value = id
    uint64_t nextId_ = 1;

    std::thread worker_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Job> jobs_;
    bool stop_ = false;
    std::string error_;
    Dist copyMs_;  // fixed size for long runs
    uint64_t slow_ = 0;

    void workerLoop();
    void runJob(const Job& j);
};

}  // namespace o2g::core
