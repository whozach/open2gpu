// Open2GPU core: small buffer / image / command helpers. SPDX-License-Identifier: MIT
#include "vk/resources.h"

#include "vk/check.h"

#include <stdexcept>

namespace o2g::core {

Buffer createBuffer(Device& d, VkDeviceSize size, VkBufferUsageFlags usage,
                    VkMemoryPropertyFlags required, VkMemoryPropertyFlags avoid) {
    Buffer b;
    b.size = size;
    VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    ci.size = size;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    O2G_CHECK(vkCreateBuffer(d.handle(), &ci, nullptr, &b.buffer));
    try {
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(d.handle(), b.buffer, &req);
        b.memory = d.allocate(req, required, avoid);
        O2G_CHECK(vkBindBufferMemory(d.handle(), b.buffer, b.memory, 0));
        if (required & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
            O2G_CHECK(vkMapMemory(d.handle(), b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped));
    } catch (...) {
        destroy(d, b);
        throw;
    }
    return b;
}

void destroy(Device& d, Buffer& b) {
    if (b.buffer) vkDestroyBuffer(d.handle(), b.buffer, nullptr);
    if (b.memory) d.free(b.memory);  // unmaps implicitly
    b = Buffer{};
}

Image createImage2D(Device& d, VkExtent2D extent, VkFormat format, VkImageUsageFlags usage,
                    bool shareWithTransfer) {
    Image img;
    img.extent = extent;
    img.format = format;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = format;
    ci.extent = {extent.width, extent.height, 1};
    ci.mipLevels = 1;
    ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    const uint32_t fams[2] = {d.graphics().family, d.transfer().family};
    if (shareWithTransfer && fams[0] != fams[1]) {
        ci.sharingMode = VK_SHARING_MODE_CONCURRENT;
        ci.queueFamilyIndexCount = 2;
        ci.pQueueFamilyIndices = fams;
    }
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    O2G_CHECK(vkCreateImage(d.handle(), &ci, nullptr, &img.image));
    try {
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(d.handle(), img.image, &req);
        img.memory = d.allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        O2G_CHECK(vkBindImageMemory(d.handle(), img.image, img.memory, 0));
        if (!(usage & (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                       VK_IMAGE_USAGE_STORAGE_BIT)))
            return img;  // copy-only image: no view needed
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = img.image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        O2G_CHECK(vkCreateImageView(d.handle(), &vi, nullptr, &img.view));
    } catch (...) {
        destroy(d, img);
        throw;
    }
    return img;
}

void destroy(Device& d, Image& img) {
    if (img.view) vkDestroyImageView(d.handle(), img.view, nullptr);
    if (img.image) vkDestroyImage(d.handle(), img.image, nullptr);
    if (img.memory) d.free(img.memory);
    img = Image{};
}

VkShaderModule createShaderModule(Device& d, const uint32_t* code, size_t bytes) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes;
    ci.pCode = code;
    VkShaderModule m = VK_NULL_HANDLE;
    O2G_CHECK(vkCreateShaderModule(d.handle(), &ci, nullptr, &m));
    return m;
}

void imageBarrier(VkCommandBuffer cb, VkImage image, VkImageLayout oldLayout,
                  VkImageLayout newLayout, VkPipelineStageFlags2 srcStage,
                  VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage,
                  VkAccessFlags2 dstAccess) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = srcStage;
    b.srcAccessMask = srcAccess;
    b.dstStageMask = dstStage;
    b.dstAccessMask = dstAccess;
    b.oldLayout = oldLayout;
    b.newLayout = newLayout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cb, &dep);
}

VkCommandBuffer allocateCommandBuffer(Device& d, Queue& q) {
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = q.pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    O2G_CHECK(vkAllocateCommandBuffers(d.handle(), &ai, &cb));
    return cb;
}

void submitAndWait(Device& d, Queue& q, const std::function<void(VkCommandBuffer)>& record,
                   uint64_t timeoutNs) {
    VkCommandBuffer cb = allocateCommandBuffer(d, q);
    VkFence fence = VK_NULL_HANDLE;
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    O2G_CHECK(vkCreateFence(d.handle(), &fci, nullptr, &fence));
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    O2G_CHECK(vkBeginCommandBuffer(cb, &bi));
    record(cb);
    O2G_CHECK(vkEndCommandBuffer(cb));
    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cbi.commandBuffer = cb;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbi;
    O2G_CHECK(vkQueueSubmit2(q.queue, 1, &si, fence));
    const VkResult r = vkWaitForFences(d.handle(), 1, &fence, VK_TRUE, timeoutNs);
    vkDestroyFence(d.handle(), fence, nullptr);
    vkFreeCommandBuffers(d.handle(), q.pool, 1, &cb);
    if (r == VK_TIMEOUT) throw std::runtime_error(d.label() + ": GPU work timed out");
    O2G_CHECK(r);
}

VkSemaphore createTimelineSemaphore(Device& d, uint64_t initial) {
    VkSemaphoreTypeCreateInfo ti{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    ti.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    ti.initialValue = initial;
    VkSemaphoreCreateInfo ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    ci.pNext = &ti;
    VkSemaphore s = VK_NULL_HANDLE;
    O2G_CHECK(vkCreateSemaphore(d.handle(), &ci, nullptr, &s));
    return s;
}

VkResult waitTimeline(Device& d, VkSemaphore s, uint64_t value, uint64_t timeoutNs) {
    VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
    wi.semaphoreCount = 1;
    wi.pSemaphores = &s;
    wi.pValues = &value;
    const VkResult r = vkWaitSemaphores(d.handle(), &wi, timeoutNs);
    if (r != VK_TIMEOUT) O2G_CHECK(r);
    return r;
}

}  // namespace o2g::core
