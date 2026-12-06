// Open2GPU core/link: PCIe link keep-alive. SPDX-License-Identifier: MIT
#include "link/keep_alive.h"

#include "vk/check.h"

#include <chrono>
#include <stdexcept>
#include <vector>

namespace o2g::link {

namespace {
constexpr VkDeviceSize kBytes = 64 << 10;  // 64 KiB host -> VRAM copy (a few us)

uint32_t memType(VkPhysicalDevice phys, uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid) {
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(phys, &mp);
    for (int pass = 0; pass < 2; ++pass)
        for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
            auto f = mp.memoryTypes[i].propertyFlags;
            if ((bits & (1u << i)) && (f & want) == want && (pass == 1 || !(f & avoid))) return i;
        }
    throw std::runtime_error("KeepAlive: no suitable memory type");
}
}  // namespace

KeepAlive::KeepAlive(core::Device& dev, const KeepAliveConfig& cfg) : dev_(dev), cfg_(cfg) {
    if (cfg_.periodUs < 100) cfg_.periodUs = 100;
    try {
        if (cfg_.where == KeepAliveConfig::Where::SharedGraphicsQueue) {
            if (!cfg_.graphicsQueueLock) throw std::invalid_argument("KeepAlive: SharedGraphicsQueue needs graphicsQueueLock");
            vkdev_ = dev_.handle();
            queue_ = dev_.graphics().queue;
            family_ = dev_.graphics().family;
        } else {
            uint32_t n = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(dev_.phys(), &n, nullptr);
            std::vector<VkQueueFamilyProperties> fp(n);
            vkGetPhysicalDeviceQueueFamilyProperties(dev_.phys(), &n, fp.data());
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
            O2G_CHECK(vkCreateDevice(dev_.phys(), &ci, nullptr, &vkdev_));
            ownDevice_ = true;
            vkGetDeviceQueue(vkdev_, family_, 0, &queue_);
        }

        // 64 KiB host-visible source -> 64 KiB device-local destination
        auto makeBuf = [&](VkBufferUsageFlags usage, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid,
                           VkBuffer& b, VkDeviceMemory& m) {
            VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, kBytes, usage, VK_SHARING_MODE_EXCLUSIVE};
            O2G_CHECK(vkCreateBuffer(vkdev_, &bci, nullptr, &b));
            VkMemoryRequirements req;
            vkGetBufferMemoryRequirements(vkdev_, b, &req);
            if (ownDevice_) {
                VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size,
                                        memType(dev_.phys(), req.memoryTypeBits, want, avoid)};
                O2G_CHECK(vkAllocateMemory(vkdev_, &ai, nullptr, &m));
            } else {
                m = dev_.allocate(req, want, avoid);
            }
            O2G_CHECK(vkBindBufferMemory(vkdev_, b, m, 0));
        };
        makeBuf(VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                srcBuf_, srcMem_);
        makeBuf(VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0, dstBuf_, dstMem_);

        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, family_};
        O2G_CHECK(vkCreateCommandPool(vkdev_, &pci, nullptr, &pool_));
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool_,
                                       VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        O2G_CHECK(vkAllocateCommandBuffers(vkdev_, &ai, &cb_));
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};  // re-submitted once done
        O2G_CHECK(vkBeginCommandBuffer(cb_, &bi));
        VkBufferCopy c{0, 0, kBytes};
        vkCmdCopyBuffer(cb_, srcBuf_, dstBuf_, 1, &c);
        O2G_CHECK(vkEndCommandBuffer(cb_));
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, VK_FENCE_CREATE_SIGNALED_BIT};
        O2G_CHECK(vkCreateFence(vkdev_, &fci, nullptr, &fence_));
    } catch (...) {
        release();
        throw;
    }
    thread_ = std::thread([this] { loop(); });
}

KeepAlive::~KeepAlive() { release(); }

void KeepAlive::loop() {
    auto next = std::chrono::steady_clock::now();
    const auto period = std::chrono::microseconds(cfg_.periodUs);
    while (!stop_.load()) {
        // skip this tick if the previous copy has not finished (busy GPU needs no keep-alive)
        if (vkGetFenceStatus(vkdev_, fence_) == VK_SUCCESS) {
            vkResetFences(vkdev_, 1, &fence_);
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cb_};
            VkResult r;
            if (cfg_.where == KeepAliveConfig::Where::SharedGraphicsQueue) {
                std::lock_guard<std::mutex> lk(*cfg_.graphicsQueueLock);
                r = vkQueueSubmit(queue_, 1, &si, fence_);
            } else {
                r = vkQueueSubmit(queue_, 1, &si, fence_);
            }
            if (r != VK_SUCCESS) return;  // device lost etc.: just stop; submits() stops growing
            count_++;
        }
        next += period;
        std::this_thread::sleep_until(next);  // plain sleep, < 1% CPU
    }
}

void KeepAlive::release() {
    if (thread_.joinable()) {
        stop_ = true;
        thread_.join();
    }
    if (!vkdev_) return;
    if (fence_) vkWaitForFences(vkdev_, 1, &fence_, VK_TRUE, 2'000'000'000ull);
    if (fence_) vkDestroyFence(vkdev_, fence_, nullptr);
    if (pool_) vkDestroyCommandPool(vkdev_, pool_, nullptr);
    for (VkBuffer b : {srcBuf_, dstBuf_})
        if (b) vkDestroyBuffer(vkdev_, b, nullptr);
    for (VkDeviceMemory m : {srcMem_, dstMem_})
        if (m) {
            if (ownDevice_) vkFreeMemory(vkdev_, m, nullptr);
            else dev_.free(m);
        }
    if (ownDevice_) vkDestroyDevice(vkdev_, nullptr);
    fence_ = VK_NULL_HANDLE; pool_ = VK_NULL_HANDLE; cb_ = VK_NULL_HANDLE;
    srcBuf_ = dstBuf_ = VK_NULL_HANDLE; srcMem_ = dstMem_ = VK_NULL_HANDLE;
    vkdev_ = VK_NULL_HANDLE;
}

std::string KeepAlive::describe() const {
    std::string w = cfg_.where == KeepAliveConfig::Where::SharedGraphicsQueue ? "shared graphics queue"
                                                                               : "own device, family " + std::to_string(family_);
    return dev_.label() + ": 64 KiB copy every " + std::to_string(cfg_.periodUs) + " us on " + w;
}

}  // namespace o2g::link
