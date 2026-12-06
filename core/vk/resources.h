// Open2GPU core: small buffer / image / command helpers. SPDX-License-Identifier: MIT
#pragma once

#include "vk/device.h"

#include <vulkan/vulkan.h>

#include <cstddef>
#include <cstdint>
#include <functional>

namespace o2g::core {

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    void* mapped = nullptr;  // set when the memory is HOST_VISIBLE
};

// 'avoid' lets callers say e.g. "host visible but NOT device local".
Buffer createBuffer(Device& d, VkDeviceSize size, VkBufferUsageFlags usage,
                    VkMemoryPropertyFlags required, VkMemoryPropertyFlags avoid = 0);
void destroy(Device& d, Buffer& b);

struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkExtent2D extent{};
    VkFormat format = VK_FORMAT_UNDEFINED;
};

// Device-local, optimal tiling, one mip, one layer. shareWithTransfer: the
// graphics and the copy-engine queue family may both use it without
// ownership transfers (CONCURRENT sharing when the families differ).
Image createImage2D(Device& d, VkExtent2D extent, VkFormat format, VkImageUsageFlags usage,
                    bool shareWithTransfer = false);
void destroy(Device& d, Image& img);

VkShaderModule createShaderModule(Device& d, const uint32_t* code, size_t bytes);

// Synchronization2 image layout transition for a whole color image.
void imageBarrier(VkCommandBuffer cb, VkImage image, VkImageLayout oldLayout,
                  VkImageLayout newLayout, VkPipelineStageFlags2 srcStage,
                  VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage,
                  VkAccessFlags2 dstAccess);

VkCommandBuffer allocateCommandBuffer(Device& d, Queue& q);

// Records with 'record', submits, waits (timeout -> throws). For setup work.
void submitAndWait(Device& d, Queue& q, const std::function<void(VkCommandBuffer)>& record,
                   uint64_t timeoutNs = 5'000'000'000ull);

VkSemaphore createTimelineSemaphore(Device& d, uint64_t initial = 0);
// VK_SUCCESS or VK_TIMEOUT; other errors throw.
VkResult waitTimeline(Device& d, VkSemaphore s, uint64_t value, uint64_t timeoutNs);

}  // namespace o2g::core
