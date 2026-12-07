// Open2GPU core/link: present a finished GPU0 image (L3c). SPDX-License-Identifier: MIT
#include "link/present.h"

#include "vk/check.h"
#include "vk/clock.h"
#include "vk/device.h"

#include <algorithm>
#include <stdexcept>

namespace o2g::link {

namespace {

void imgBarrier(const LinkFns& f, VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to,
                VkPipelineStageFlags2 ss, VkAccessFlags2 sa, VkPipelineStageFlags2 ds, VkAccessFlags2 da) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = ss; b.srcAccessMask = sa; b.dstStageMask = ds; b.dstAccessMask = da;
    b.oldLayout = from; b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers = &b;
    f.CmdPipelineBarrier2(cb, &di);
}

std::string fmtName(VkFormat f) {
    switch (f) {
        case VK_FORMAT_B8G8R8A8_UNORM: return "B8G8R8A8_UNORM";
        case VK_FORMAT_B8G8R8A8_SRGB: return "B8G8R8A8_SRGB";
        case VK_FORMAT_R8G8B8A8_UNORM: return "R8G8B8A8_UNORM";
        case VK_FORMAT_R8G8B8A8_SRGB: return "R8G8B8A8_SRGB";
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return "A2B10G10R10_UNORM";
        default: return "format " + std::to_string(int(f));
    }
}

std::string modeName(VkPresentModeKHR m) {
    switch (m) {
        case VK_PRESENT_MODE_IMMEDIATE_KHR: return "IMMEDIATE";
        case VK_PRESENT_MODE_MAILBOX_KHR: return "MAILBOX";
        case VK_PRESENT_MODE_FIFO_KHR: return "FIFO";
        case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "FIFO_RELAXED";
        default: return "mode " + std::to_string(int(m));
    }
}

}  // namespace

Presenter::Presenter(core::Device& gpu0, const PresenterConfig& cfg) : dev_(gpu0), cfg_(cfg) {
    if (!gpu0.extensionEnabled(VK_KHR_SWAPCHAIN_EXTENSION_NAME))
        throw std::runtime_error("Presenter: " + dev_.label() + " was created without VK_KHR_swapchain");
    init(nullptr, VK_NULL_HANDLE);
}

Presenter::Presenter(const ExternalDevice& gpu0, const PresenterConfig& cfg)
    : dev_(gpu0, LinkDevice::Need::Basic), cfg_(cfg) {
    if (!dev_.extensionEnabled(VK_KHR_SWAPCHAIN_EXTENSION_NAME))
        throw std::runtime_error("Presenter: " + dev_.label() + " was created without VK_KHR_swapchain");
    if (!dev_.fn().CmdPipelineBarrier2 || !dev_.fn().QueueSubmit2)
        throw std::runtime_error("Presenter: " + dev_.label() + " needs synchronization2");
    init(gpu0.getInstanceProcAddr, gpu0.getInstanceProcAddr ? gpu0.instance : VK_NULL_HANDLE);
}

void Presenter::init(PFN_vkGetInstanceProcAddr gipa, VkInstance instance) {
    if (!cfg_.surface) throw std::invalid_argument("Presenter: no surface");
    if (!cfg_.queue || cfg_.family == ~0u) throw std::invalid_argument("Presenter: no present queue/family");
    if (bool(cfg_.lockQueue) != bool(cfg_.unlockQueue)) throw std::invalid_argument("Presenter: lockQueue without unlockQueue");
    if (gipa && instance) {
#define O2G_I(name) f_.name = reinterpret_cast<PFN_vk##name>(gipa(instance, "vk" #name));
        O2G_I(GetPhysicalDeviceSurfaceSupportKHR)
        O2G_I(GetPhysicalDeviceSurfaceCapabilitiesKHR)
        O2G_I(GetPhysicalDeviceSurfaceFormatsKHR)
        O2G_I(GetPhysicalDeviceSurfacePresentModesKHR)
#undef O2G_I
    } else {
        f_.GetPhysicalDeviceSurfaceSupportKHR = &vkGetPhysicalDeviceSurfaceSupportKHR;
        f_.GetPhysicalDeviceSurfaceCapabilitiesKHR = &vkGetPhysicalDeviceSurfaceCapabilitiesKHR;
        f_.GetPhysicalDeviceSurfaceFormatsKHR = &vkGetPhysicalDeviceSurfaceFormatsKHR;
        f_.GetPhysicalDeviceSurfacePresentModesKHR = &vkGetPhysicalDeviceSurfacePresentModesKHR;
    }
    auto gdpa = dev_.gdpa();
    VkDevice d = dev_.handle();
#define O2G_D(name) f_.name = reinterpret_cast<PFN_vk##name>(gdpa(d, "vk" #name));
    O2G_D(CreateSwapchainKHR)
    O2G_D(DestroySwapchainKHR)
    O2G_D(GetSwapchainImagesKHR)
    O2G_D(AcquireNextImageKHR)
    O2G_D(QueuePresentKHR)
    O2G_D(CmdBlitImage)
    O2G_D(CmdResetQueryPool)
    O2G_D(MapMemory)
    O2G_D(UnmapMemory)
#undef O2G_D
    if (!f_.GetPhysicalDeviceSurfaceSupportKHR || !f_.CreateSwapchainKHR || !f_.QueuePresentKHR || !f_.CmdBlitImage)
        throw std::runtime_error("Presenter: surface/swapchain functions missing (VK_KHR_surface on the instance, VK_KHR_swapchain on the device?)");

    VkBool32 ok = VK_FALSE;
    O2G_CHECK(f_.GetPhysicalDeviceSurfaceSupportKHR(dev_.phys(), cfg_.family, cfg_.surface, &ok));
    if (!ok)
        throw std::runtime_error("Presenter: queue family " + std::to_string(cfg_.family) + " of " + dev_.label() +
                                 " cannot present to this surface");
    try {
        const LinkFns& fn = dev_.fn();
        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                                    VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, cfg_.family};
        O2G_CHECK(fn.CreateCommandPool(d, &pci, nullptr, &pool_));
        createSwapchain();
        frames_.resize(2);
        for (auto& fr : frames_) {
            VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool_,
                                           VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
            O2G_CHECK(fn.AllocateCommandBuffers(d, &ai, &fr.cb));
            VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            O2G_CHECK(fn.CreateSemaphore(d, &sci, nullptr, &fr.acquired));
            VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, VK_FENCE_CREATE_SIGNALED_BIT};
            O2G_CHECK(fn.CreateFence(d, &fci, nullptr, &fr.done));
        }
        if (cfg_.timestamps && !dev_.hasCalibratedClock()) cfg_.timestamps = false;
        if (cfg_.timestamps) {
            VkQueryPoolCreateInfo qci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0, VK_QUERY_TYPE_TIMESTAMP,
                                      uint32_t(2 * frames_.size())};
            O2G_CHECK(fn.CreateQueryPool(d, &qci, nullptr, &qp_));
        }
    } catch (...) {
        destroyAll();  // nothing submitted yet
        down_ = true;
        throw;
    }
}

void Presenter::createSwapchain() {
    const LinkFns& fn = dev_.fn();
    VkDevice d = dev_.handle();
    VkSurfaceCapabilitiesKHR caps;
    O2G_CHECK(f_.GetPhysicalDeviceSurfaceCapabilitiesKHR(dev_.phys(), cfg_.surface, &caps));
    uint32_t n = 0;
    f_.GetPhysicalDeviceSurfaceFormatsKHR(dev_.phys(), cfg_.surface, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> fmts(n);
    f_.GetPhysicalDeviceSurfaceFormatsKHR(dev_.phys(), cfg_.surface, &n, fmts.data());
    if (fmts.empty()) throw std::runtime_error("Presenter: surface has no formats");
    format_ = fmts[0].format;
    colorSpace_ = fmts[0].colorSpace;
    for (VkFormat want : {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM}) {
        auto it = std::find_if(fmts.begin(), fmts.end(), [&](auto& x) { return x.format == want; });
        if (it != fmts.end()) {
            format_ = it->format;
            colorSpace_ = it->colorSpace;
            break;
        }
    }
    f_.GetPhysicalDeviceSurfacePresentModesKHR(dev_.phys(), cfg_.surface, &n, nullptr);
    std::vector<VkPresentModeKHR> modes(n);
    f_.GetPhysicalDeviceSurfacePresentModesKHR(dev_.phys(), cfg_.surface, &n, modes.data());
    mode_ = std::find(modes.begin(), modes.end(), cfg_.mode) != modes.end() ? cfg_.mode : VK_PRESENT_MODE_FIFO_KHR;

    if (caps.currentExtent.width != 0xFFFFFFFFu) extent_ = caps.currentExtent;
    else extent_ = cfg_.extent.width ? cfg_.extent : VkExtent2D{2560, 1440};
    extent_.width = std::clamp(extent_.width, caps.minImageExtent.width, std::max(caps.minImageExtent.width, caps.maxImageExtent.width));
    extent_.height = std::clamp(extent_.height, caps.minImageExtent.height, std::max(caps.minImageExtent.height, caps.maxImageExtent.height));
    uint32_t count = std::max(cfg_.images, caps.minImageCount);
    if (caps.maxImageCount) count = std::min(count, caps.maxImageCount);
    VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!(caps.supportedUsageFlags & usage)) throw std::runtime_error("Presenter: swapchain images cannot be TRANSFER_DST");
    canReadback_ = cfg_.allowReadback && (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    if (canReadback_) usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & alpha))
        for (uint32_t b = 1; b <= VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR; b <<= 1)
            if (caps.supportedCompositeAlpha & b) { alpha = VkCompositeAlphaFlagBitsKHR(b); break; }

    VkSwapchainKHR old = swapchain_;
    VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sci.surface = cfg_.surface;
    sci.minImageCount = count;
    sci.imageFormat = format_;
    sci.imageColorSpace = colorSpace_;
    sci.imageExtent = extent_;
    sci.imageArrayLayers = 1;
    sci.imageUsage = usage;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = caps.currentTransform;
    sci.compositeAlpha = alpha;
    sci.presentMode = mode_;
    sci.clipped = VK_TRUE;
    sci.oldSwapchain = old;
    O2G_CHECK(f_.CreateSwapchainKHR(d, &sci, nullptr, &swapchain_));
    if (old) f_.DestroySwapchainKHR(d, old, nullptr);

    f_.GetSwapchainImagesKHR(d, swapchain_, &n, nullptr);
    images_.resize(n);
    f_.GetSwapchainImagesKHR(d, swapchain_, &n, images_.data());
    blitDone_.resize(n);
    for (auto& s : blitDone_) {
        VkSemaphoreCreateInfo ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        O2G_CHECK(fn.CreateSemaphore(d, &ci, nullptr, &s));
    }
    if (canReadback_) {
        const VkDeviceSize bytes = VkDeviceSize(extent_.width) * extent_.height * 4;
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                               VK_SHARING_MODE_EXCLUSIVE};
        O2G_CHECK(fn.CreateBuffer(d, &bci, nullptr, &rbBuf_));
        VkMemoryRequirements req;
        fn.GetBufferMemoryRequirements(d, rbBuf_, &req);
        rbMem_ = dev_.allocate(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                               VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        O2G_CHECK(fn.BindBufferMemory(d, rbBuf_, rbMem_, 0));
        O2G_CHECK(f_.MapMemory(d, rbMem_, 0, VK_WHOLE_SIZE, 0, &rbMap_));
    }
}

void Presenter::destroySwapchainParts() {
    const LinkFns& fn = dev_.fn();
    VkDevice d = dev_.handle();
    for (auto s : blitDone_) if (s) fn.DestroySemaphore(d, s, nullptr);
    blitDone_.clear();
    images_.clear();
    if (rbMap_) f_.UnmapMemory(d, rbMem_);
    if (rbBuf_) fn.DestroyBuffer(d, rbBuf_, nullptr);
    if (rbMem_) dev_.free(rbMem_);
    rbMap_ = nullptr;
    rbBuf_ = VK_NULL_HANDLE;
    rbMem_ = VK_NULL_HANDLE;
}

Presenter::~Presenter() { shutdown(); }

void Presenter::waitIdle() {
    for (auto& fr : frames_) {
        if (fr.done) dev_.fn().WaitForFences(dev_.handle(), 1, &fr.done, VK_TRUE, 5'000'000'000ull);
        collect(fr);
    }
}

TeardownReport Presenter::shutdown(uint64_t timeoutNs) {
    if (down_) return downReport_;
    down_ = true;
    TeardownReport rep;
    for (auto& fr : frames_) {
        if (!fr.done) continue;
        const VkResult r = dev_.fn().WaitForFences(dev_.handle(), 1, &fr.done, VK_TRUE, timeoutNs);
        if (r != VK_SUCCESS) {
            rep.drained = rep.released = false;
            rep.detail = std::string("Presenter: a frame ") + (r == VK_ERROR_DEVICE_LOST ? "was lost with the device" : "did not finish in time") +
                         "; abandoned on purpose (not destroyed): swapchain, semaphores, fences, command pool";
            frames_.clear();
            blitDone_.clear();
            images_.clear();
            rbMap_ = nullptr;
            rbBuf_ = VK_NULL_HANDLE;
            rbMem_ = VK_NULL_HANDLE;
            swapchain_ = VK_NULL_HANDLE;
            qp_ = VK_NULL_HANDLE;
            pool_ = VK_NULL_HANDLE;
            return downReport_ = rep;
        }
        collect(fr);
    }
    destroyAll();
    return downReport_ = rep;
}

void Presenter::destroyAll() {
    const LinkFns& fn = dev_.fn();
    VkDevice d = dev_.handle();
    // Presents still queued hold the per-image semaphores; the queue must be idle
    // (only reached when all of our frames finished, so this returns quickly).
    if (cfg_.lockQueue) cfg_.lockQueue();
    if (cfg_.queue && dev_.fn().QueueWaitIdle) dev_.fn().QueueWaitIdle(cfg_.queue);
    if (cfg_.unlockQueue) cfg_.unlockQueue();
    for (auto& fr : frames_) {
        if (fr.acquired) fn.DestroySemaphore(d, fr.acquired, nullptr);
        if (fr.done) fn.DestroyFence(d, fr.done, nullptr);
    }
    frames_.clear();
    destroySwapchainParts();
    if (swapchain_) f_.DestroySwapchainKHR(d, swapchain_, nullptr);
    swapchain_ = VK_NULL_HANDLE;
    if (qp_) fn.DestroyQueryPool(d, qp_, nullptr);
    if (pool_) fn.DestroyCommandPool(d, pool_, nullptr);
    qp_ = VK_NULL_HANDLE;
    pool_ = VK_NULL_HANDLE;
}

void Presenter::collect(Frame& fr) {
    if (!fr.id || !qp_) {
        fr.id = 0;
        return;
    }
    const uint32_t slot = uint32_t(&fr - frames_.data());
    uint64_t ts[2] = {};
    if (dev_.fn().GetQueryPoolResults(dev_.handle(), qp_, 2 * slot, 2, sizeof ts, ts, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
        history_.push_back({fr.id, {dev_.ticksToMonotonicNs(ts[0]), dev_.ticksToMonotonicNs(ts[1])}});
        if (history_.size() > 2 * images_.size() + 4) history_.erase(history_.begin());
    }
    fr.id = 0;
}

bool Presenter::blitTiming(uint64_t id, BlitTiming& t) {
    for (auto& fr : frames_)
        if (fr.id == id && dev_.fn().GetFenceStatus(dev_.handle(), fr.done) == VK_SUCCESS) collect(fr);
    for (auto& h : history_)
        if (h.first == id) {
            t = h.second;
            return true;
        }
    return false;
}

PresentInfo Presenter::present(VkImage src, VkImageLayout srcLayout, VkExtent2D srcExtent, VkSemaphore wait,
                               uint64_t waitValue, VkSemaphore srcFree, uint64_t srcFreeValue, bool readback) {
    const LinkFns& fn = dev_.fn();
    VkDevice d = dev_.handle();
    PresentInfo info;
    info.id = nextId_++;
    if (readback && !canReadback_) throw std::runtime_error("Presenter: readback needs allowReadback and a TRANSFER_SRC swapchain");

    Frame& fr = frames_[frameIndex_];
    frameIndex_ = (frameIndex_ + 1) % frames_.size();
    if (fn.WaitForFences(d, 1, &fr.done, VK_TRUE, 5'000'000'000ull) != VK_SUCCESS)
        throw std::runtime_error("Presenter: previous frame not done after 5 s");
    collect(fr);

    uint32_t idx = 0;
    for (int attempt = 0;; ++attempt) {
        if (needRecreate_) {
            waitIdle();
            if (cfg_.lockQueue) cfg_.lockQueue();
            fn.QueueWaitIdle(cfg_.queue);
            if (cfg_.unlockQueue) cfg_.unlockQueue();
            destroySwapchainParts();
            createSwapchain();
            needRecreate_ = false;
            info.recreated = true;
            recreations_++;
        }
        const int64_t t0 = core::monotonicNs();
        VkResult r = f_.AcquireNextImageKHR(d, swapchain_, 5'000'000'000ull, fr.acquired, VK_NULL_HANDLE, &idx);
        info.cpuAcquireNs = core::monotonicNs() - t0;
        if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) {
            if (r == VK_SUBOPTIMAL_KHR) needRecreate_ = true;  // use this image, recreate next time
            break;
        }
        if (r == VK_ERROR_OUT_OF_DATE_KHR && attempt == 0) {
            needRecreate_ = true;
            continue;
        }
        O2G_CHECK(r);
        throw std::runtime_error("Presenter: vkAcquireNextImageKHR returned " + std::to_string(int(r)));
    }
    info.image = idx;
    fr.id = info.id;
    const uint32_t slot = uint32_t(&fr - frames_.data());

    VkCommandBuffer cb = fr.cb;
    O2G_CHECK(fn.ResetCommandBuffer(cb, 0));
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    O2G_CHECK(fn.BeginCommandBuffer(cb, &bi));
    if (qp_) {
        f_.CmdResetQueryPool(cb, qp_, 2 * slot, 2);
        fn.CmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp_, 2 * slot);
    }
    VkImage dst = images_[idx];
    const VkPipelineStageFlags2 X = VK_PIPELINE_STAGE_2_BLIT_BIT;
    if (srcLayout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
        imgBarrier(fn, cb, src, srcLayout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                   VK_ACCESS_2_MEMORY_WRITE_BIT, X, VK_ACCESS_2_TRANSFER_READ_BIT);
    else
        imgBarrier(fn, cb, src, srcLayout, srcLayout, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_WRITE_BIT, X,
                   VK_ACCESS_2_TRANSFER_READ_BIT);
    // src stage = the acquire semaphore's wait stage, so the transition happens after acquire
    imgBarrier(fn, cb, dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, X, 0, X,
               VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkImageBlit blit{};
    blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.srcOffsets[1] = {int32_t(srcExtent.width), int32_t(srcExtent.height), 1};
    blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    blit.dstOffsets[1] = {int32_t(extent_.width), int32_t(extent_.height), 1};
    const bool same = srcExtent.width == extent_.width && srcExtent.height == extent_.height;
    f_.CmdBlitImage(cb, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit,
                    same ? VK_FILTER_NEAREST : cfg_.filter);
    if (srcLayout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
        imgBarrier(fn, cb, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, srcLayout, X, 0, VK_PIPELINE_STAGE_2_NONE, 0);
    if (readback) {
        imgBarrier(fn, cb, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, X,
                   VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
        VkBufferImageCopy c{};
        c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        c.imageExtent = {extent_.width, extent_.height, 1};
        fn.CmdCopyImageToBuffer(cb, dst, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rbBuf_, 1, &c);
        VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, nullptr, VK_PIPELINE_STAGE_2_COPY_BIT,
                            VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT};
        VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        di.memoryBarrierCount = 1;
        di.pMemoryBarriers = &mb;
        fn.CmdPipelineBarrier2(cb, &di);
        imgBarrier(fn, cb, dst, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                   VK_PIPELINE_STAGE_2_COPY_BIT, 0, VK_PIPELINE_STAGE_2_NONE, 0);
    } else {
        imgBarrier(fn, cb, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, X,
                   VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_NONE, 0);
    }
    if (qp_) fn.CmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp_, 2 * slot + 1);
    O2G_CHECK(fn.EndCommandBuffer(cb));

    VkSemaphoreSubmitInfo waits[2] = {
        {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, fr.acquired, 0, X, 0},
        {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, wait, waitValue, X, 0}};
    VkSemaphoreSubmitInfo sigs[2] = {
        {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, blitDone_[idx], 0, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0},
        {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, srcFree, srcFreeValue, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0}};
    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, cb, 0};
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.waitSemaphoreInfoCount = wait ? 2 : 1;
    si.pWaitSemaphoreInfos = waits;
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbi;
    si.signalSemaphoreInfoCount = srcFree ? 2 : 1;
    si.pSignalSemaphoreInfos = sigs;
    O2G_CHECK(fn.ResetFences(d, 1, &fr.done));

    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &blitDone_[idx];
    pi.swapchainCount = 1;
    pi.pSwapchains = &swapchain_;
    pi.pImageIndices = &idx;
    if (cfg_.lockQueue) cfg_.lockQueue();
    VkResult sr = fn.QueueSubmit2(cfg_.queue, 1, &si, fr.done);
    VkResult pr = VK_SUCCESS;
    const int64_t t1 = core::monotonicNs();
    if (sr == VK_SUCCESS) pr = f_.QueuePresentKHR(cfg_.queue, &pi);
    info.cpuPresentNs = core::monotonicNs() - t1;
    if (cfg_.unlockQueue) cfg_.unlockQueue();
    O2G_CHECK(sr);
    info.result = pr;
    if (pr == VK_SUBOPTIMAL_KHR || pr == VK_ERROR_OUT_OF_DATE_KHR) needRecreate_ = true;
    else O2G_CHECK(pr);
    if (readback && fn.WaitForFences(d, 1, &fr.done, VK_TRUE, 5'000'000'000ull) != VK_SUCCESS)
        throw std::runtime_error("Presenter: readback frame not done after 5 s");
    return info;
}

std::string Presenter::describe() const {
    return dev_.label() + " present queue family " + std::to_string(cfg_.family) + ", " + modeName(mode_) + ", " +
           std::to_string(images_.size()) + " x " + std::to_string(extent_.width) + "x" + std::to_string(extent_.height) +
           " " + fmtName(format_) + (qp_ ? ", blit timestamps" : "");
}

}  // namespace o2g::link
