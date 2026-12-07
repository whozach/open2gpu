// Open2GPU core/link: PCIe link keep-alive. SPDX-License-Identifier: MIT
#include "link/keep_alive.h"

#include "vk/check.h"

#include <chrono>
#include <stdexcept>
#include <vector>

namespace o2g::link {

namespace {
constexpr VkDeviceSize kBytes = 64 << 10;  // 64 KiB host -> VRAM copy (a few us)

uint32_t memType(const VkPhysicalDeviceMemoryProperties& mp, uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid) {
    for (int pass = 0; pass < 2; ++pass)
        for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
            auto f = mp.memoryTypes[i].propertyFlags;
            if ((bits & (1u << i)) && (f & want) == want && (pass == 1 || !(f & avoid))) return i;
        }
    throw std::runtime_error("KeepAlive: no suitable memory type");
}
}  // namespace

#ifndef O2G_LINK_NO_CORE
KeepAlive::KeepAlive(core::Device& dev, const KeepAliveConfig& cfg) : dev_(dev), cfg_(cfg) { init(); }
#endif

KeepAlive::KeepAlive(const ExternalDevice& dev, const KeepAliveConfig& cfg)
    : dev_(dev, LinkDevice::Need::Basic), cfg_(cfg) {
    init();
}

void KeepAlive::init() {
    if (cfg_.periodUs < 100) cfg_.periodUs = 100;
    try {
        if (cfg_.where == KeepAliveConfig::Where::SharedGraphicsQueue) {
            if (!cfg_.graphicsQueueLock) throw std::invalid_argument("KeepAlive: SharedGraphicsQueue needs graphicsQueueLock");
            if (!dev_.graphics().queue) throw std::invalid_argument("KeepAlive: SharedGraphicsQueue needs the graphics queue");
            vkdev_ = dev_.handle();
            kf_ = dev_.fn();
            queue_ = dev_.graphics().queue;
            family_ = dev_.graphics().family;
        } else {
            uint32_t n = 0;
            dev_.ifn().GetPhysicalDeviceQueueFamilyProperties(dev_.phys(), &n, nullptr);
            std::vector<VkQueueFamilyProperties> fp(n);
            dev_.ifn().GetPhysicalDeviceQueueFamilyProperties(dev_.phys(), &n, fp.data());
            for (uint32_t i = 0; i < n && family_ == ~0u; ++i)
                if (cfg_.ownCompute && (fp[i].queueFlags & VK_QUEUE_COMPUTE_BIT) && !(fp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT))
                    family_ = i;
            for (uint32_t i = 0; i < n && family_ == ~0u; ++i)
                if (fp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) family_ = i;
            float prio = 0.0f;
            VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family_, 1, &prio};
            VkDeviceCreateInfo ci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
            ci.queueCreateInfoCount = 1;
            ci.pQueueCreateInfos = &q;
            O2G_CHECK(dev_.ifn().CreateDevice(dev_.phys(), &ci, nullptr, &vkdev_));
            ownDevice_ = true;
            kf_ = LinkFns::load(dev_.gdpa(), vkdev_);
            kf_.GetDeviceQueue(vkdev_, family_, 0, &queue_);
        }

        // 64 KiB host-visible source -> 64 KiB device-local destination
        auto makeBuf = [&](VkBufferUsageFlags usage, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid,
                           VkBuffer& b, VkDeviceMemory& m) {
            VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, kBytes, usage, VK_SHARING_MODE_EXCLUSIVE};
            O2G_CHECK(kf_.CreateBuffer(vkdev_, &bci, nullptr, &b));
            VkMemoryRequirements req;
            kf_.GetBufferMemoryRequirements(vkdev_, b, &req);
            if (ownDevice_) {
                VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size,
                                        memType(dev_.memoryProperties(), req.memoryTypeBits, want, avoid)};
                O2G_CHECK(kf_.AllocateMemory(vkdev_, &ai, nullptr, &m));
            } else {
                m = dev_.allocate(req, want, avoid);
            }
            O2G_CHECK(kf_.BindBufferMemory(vkdev_, b, m, 0));
        };
        makeBuf(VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                srcBuf_, srcMem_);
        makeBuf(VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, dstBuf_, dstMem_);

        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, family_};
        O2G_CHECK(kf_.CreateCommandPool(vkdev_, &pci, nullptr, &pool_));
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool_,
                                       VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        O2G_CHECK(kf_.AllocateCommandBuffers(vkdev_, &ai, &cb_));
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};  // re-submitted once done
        O2G_CHECK(kf_.BeginCommandBuffer(cb_, &bi));
        VkBufferCopy c{0, 0, kBytes};
        kf_.CmdCopyBuffer(cb_, srcBuf_, dstBuf_, 1, &c);
        O2G_CHECK(kf_.EndCommandBuffer(cb_));
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, VK_FENCE_CREATE_SIGNALED_BIT};
        O2G_CHECK(kf_.CreateFence(vkdev_, &fci, nullptr, &fence_));
    } catch (...) {
        shutdown();
        throw;
    }
    thread_ = std::thread([this] { loop(); });
}

KeepAlive::~KeepAlive() { shutdown(); }

void KeepAlive::loop() {
    auto next = std::chrono::steady_clock::now();
    const auto period = std::chrono::microseconds(cfg_.periodUs);
    while (!stop_.load()) {
        // skip this tick if the previous copy has not finished (busy GPU needs no keep-alive)
        if (kf_.GetFenceStatus(vkdev_, fence_) == VK_SUCCESS) {
            kf_.ResetFences(vkdev_, 1, &fence_);
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cb_};
            VkResult r;
            if (cfg_.where == KeepAliveConfig::Where::SharedGraphicsQueue) {
                std::lock_guard<std::mutex> lk(*cfg_.graphicsQueueLock);
                r = kf_.QueueSubmit(queue_, 1, &si, fence_);
            } else {
                r = kf_.QueueSubmit(queue_, 1, &si, fence_);
            }
            if (r != VK_SUCCESS) return;  // device lost etc.: just stop; submits() stops growing
            count_++;
        }
        next += period;
        std::this_thread::sleep_until(next);  // plain sleep, < 1% CPU
    }
}

TeardownReport KeepAlive::shutdown(uint64_t timeoutNs) {
    if (down_) return downReport_;
    down_ = true;
    TeardownReport rep;
    if (thread_.joinable()) {
        stop_ = true;
        thread_.join();
    }
    if (!vkdev_) return downReport_ = rep;
    if (fence_) {
        const VkResult r = kf_.WaitForFences(vkdev_, 1, &fence_, VK_TRUE, timeoutNs);
        if (r != VK_SUCCESS) {
            rep.drained = rep.released = false;
            rep.detail = std::string("KeepAlive: last copy ") + (r == VK_ERROR_DEVICE_LOST ? "lost with the device" : "not finished in time") +
                         "; abandoned on purpose (not destroyed): fence, command pool, 2 x 64 KiB buffers" +
                         (ownDevice_ ? ", its own VkDevice" : "");
            fence_ = VK_NULL_HANDLE; pool_ = VK_NULL_HANDLE; cb_ = VK_NULL_HANDLE;
            srcBuf_ = dstBuf_ = VK_NULL_HANDLE; srcMem_ = dstMem_ = VK_NULL_HANDLE;
            vkdev_ = VK_NULL_HANDLE;
            return downReport_ = rep;
        }
    }
    if (fence_) kf_.DestroyFence(vkdev_, fence_, nullptr);
    if (pool_) kf_.DestroyCommandPool(vkdev_, pool_, nullptr);
    for (VkBuffer b : {srcBuf_, dstBuf_})
        if (b) kf_.DestroyBuffer(vkdev_, b, nullptr);
    for (VkDeviceMemory m : {srcMem_, dstMem_})
        if (m) {
            if (ownDevice_) kf_.FreeMemory(vkdev_, m, nullptr);
            else dev_.free(m);
        }
    if (ownDevice_) kf_.DestroyDevice(vkdev_, nullptr);
    fence_ = VK_NULL_HANDLE; pool_ = VK_NULL_HANDLE; cb_ = VK_NULL_HANDLE;
    srcBuf_ = dstBuf_ = VK_NULL_HANDLE; srcMem_ = dstMem_ = VK_NULL_HANDLE;
    vkdev_ = VK_NULL_HANDLE;
    return downReport_ = rep;
}

std::string KeepAlive::describe() const {
    std::string w = cfg_.where == KeepAliveConfig::Where::SharedGraphicsQueue ? "shared graphics queue"
                                                                               : "own device, family " + std::to_string(family_);
    return dev_.label() + ": 64 KiB copy every " + std::to_string(cfg_.periodUs) + " us on " + w;
}

}  // namespace o2g::link
