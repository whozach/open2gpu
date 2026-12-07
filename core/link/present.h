// Open2GPU core/link: present a finished GPU0 image (L3c). SPDX-License-Identifier: MIT
//
// Presenter takes an image that is complete on GPU0 (rendered there, or landed
// from GPU1 through FrameLink), blits it into the next swapchain image and
// presents it, all on a present queue of its own (docs/present-gpu0.md:
// graphics family, queue 1, so it never waits behind GPU0's rendering on
// queue 0). The caller owns the surface and the device; the presenter owns the
// swapchain.
//
// Per present():
//   acquire (binary semaphore per frame in flight)
//   -> wait the caller's timeline (frame is ready) + the acquire semaphore
//   -> src -> TRANSFER_SRC, swapchain image -> TRANSFER_DST, vkCmdBlitImage
//      (format conversion RGBA -> BGRA and scaling), src back to its layout
//   -> signal 'srcFree' timeline (src may be overwritten), a per-image
//      "blit done" semaphore and a fence
//   -> vkQueuePresentKHR waiting on the per-image semaphore.
// OUT_OF_DATE / SUBOPTIMAL recreate the swapchain.
//
// Never create a swapchain on GPU1 (docs/present-gpu0.md).
#pragma once

#include "link/link_device.h"
#include "link/teardown.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace o2g::link {

struct PresenterConfig {
    VkSurfaceKHR surface = VK_NULL_HANDLE;  // caller owns; must outlive the Presenter
    VkQueue queue = VK_NULL_HANDLE;         // GPU0 present queue (graphics family, not the render queue)
    uint32_t family = ~0u;
    // If someone else also submits to 'queue' (Vulkan queues are not thread-safe).
    std::function<void()> lockQueue, unlockQueue;
    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR;  // FIFO if the wanted mode is not offered
    uint32_t images = 3;                               // clamped to the surface's limits
    VkExtent2D extent{0, 0};  // used when the surface has no fixed size (headless); 0 = 2560x1440
    VkFilter filter = VK_FILTER_LINEAR;                // when the source size differs
    bool timestamps = true;                            // GPU timestamps around the blit
    bool allowReadback = false;                        // swapchain usage + TRANSFER_SRC (tests)
};

struct PresentInfo {
    VkResult result = VK_SUCCESS;  // of vkQueuePresentKHR (SUBOPTIMAL counts as shown)
    uint64_t id = 0;               // 1, 2, 3, ... in present order
    uint32_t image = 0;            // swapchain image index
    int64_t cpuAcquireNs = 0;      // time spent in vkAcquireNextImageKHR
    int64_t cpuPresentNs = 0;      // time spent in vkQueuePresentKHR
    bool recreated = false;        // the swapchain was recreated before this frame
};

struct BlitTiming {  // CLOCK_MONOTONIC ns (calibrated GPU timestamps)
    int64_t begin = 0, end = 0;
};

class Presenter {
public:
    // GPU0 device needs VK_KHR_swapchain (and the instance VK_KHR_surface + a
    // surface extension). Throws std::runtime_error with a clear message if the
    // queue family cannot present to the surface or a requirement is missing.
    Presenter(core::Device& gpu0, const PresenterConfig& cfg);
    Presenter(const ExternalDevice& gpu0, const PresenterConfig& cfg);
    ~Presenter();
    Presenter(const Presenter&) = delete;
    Presenter& operator=(const Presenter&) = delete;

    // src: a 2D color image on GPU0, usable by 'family' (CONCURRENT or same
    // family; createLinkImage() images are), in srcLayout once wait >= waitValue
    // (timeline on GPU0, null = no wait). It is left in srcLayout.
    // srcFree/srcFreeValue (timeline on GPU0, optional): signaled when the blit
    // has read src. readback: also copy the swapchain image to a host buffer and
    // wait for it (needs allowReadback; see readbackData()).
    PresentInfo present(VkImage src, VkImageLayout srcLayout, VkExtent2D srcExtent, VkSemaphore wait,
                        uint64_t waitValue, VkSemaphore srcFree = VK_NULL_HANDLE, uint64_t srcFreeValue = 0,
                        bool readback = false);
    // GPU time of the blit of present 'id' once its frame finished (last 2*images).
    bool blitTiming(uint64_t id, BlitTiming& t);
    void waitIdle();  // our own submissions only
    // Wait for its own frames (fences, with a timeout), then wait for the
    // present queue and destroy. If a frame does not finish, nothing is
    // destroyed and the queue is not waited on (link/teardown.h, rule 2).
    // Idempotent; the destructor calls it.
    TeardownReport shutdown(uint64_t timeoutNs = 5'000'000'000ull);

    VkFormat format() const { return format_; }
    VkExtent2D extent() const { return extent_; }
    VkPresentModeKHR mode() const { return mode_; }
    uint32_t imageCount() const { return uint32_t(images_.size()); }
    uint32_t recreations() const { return recreations_; }
    // Last readback: extent().width * extent().height texels of format(), tightly packed.
    const void* readbackData() const { return rbMap_; }
    std::string describe() const;

private:
    struct Fns {
        PFN_vkGetPhysicalDeviceSurfaceSupportKHR GetPhysicalDeviceSurfaceSupportKHR = nullptr;
        PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR GetPhysicalDeviceSurfaceCapabilitiesKHR = nullptr;
        PFN_vkGetPhysicalDeviceSurfaceFormatsKHR GetPhysicalDeviceSurfaceFormatsKHR = nullptr;
        PFN_vkGetPhysicalDeviceSurfacePresentModesKHR GetPhysicalDeviceSurfacePresentModesKHR = nullptr;
        PFN_vkCreateSwapchainKHR CreateSwapchainKHR = nullptr;
        PFN_vkDestroySwapchainKHR DestroySwapchainKHR = nullptr;
        PFN_vkGetSwapchainImagesKHR GetSwapchainImagesKHR = nullptr;
        PFN_vkAcquireNextImageKHR AcquireNextImageKHR = nullptr;
        PFN_vkQueuePresentKHR QueuePresentKHR = nullptr;
        PFN_vkCmdBlitImage CmdBlitImage = nullptr;
        PFN_vkCmdResetQueryPool CmdResetQueryPool = nullptr;
        PFN_vkMapMemory MapMemory = nullptr;
        PFN_vkUnmapMemory UnmapMemory = nullptr;
    };
    struct Frame {  // one per frame in flight
        VkCommandBuffer cb = VK_NULL_HANDLE;
        VkSemaphore acquired = VK_NULL_HANDLE;
        VkFence done = VK_NULL_HANDLE;
        uint64_t id = 0;
    };

    LinkDevice dev_;
    PresenterConfig cfg_;
    Fns f_;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat format_ = VK_FORMAT_UNDEFINED;
    VkColorSpaceKHR colorSpace_ = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    VkExtent2D extent_{};
    VkPresentModeKHR mode_ = VK_PRESENT_MODE_FIFO_KHR;
    bool canReadback_ = false;
    std::vector<VkImage> images_;
    std::vector<VkSemaphore> blitDone_;  // per swapchain image
    std::vector<Frame> frames_;
    uint32_t frameIndex_ = 0;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkQueryPool qp_ = VK_NULL_HANDLE;
    std::vector<std::pair<uint64_t, BlitTiming>> history_;
    uint64_t nextId_ = 1;
    bool needRecreate_ = false;
    uint32_t recreations_ = 0;
    VkBuffer rbBuf_ = VK_NULL_HANDLE;
    VkDeviceMemory rbMem_ = VK_NULL_HANDLE;
    void* rbMap_ = nullptr;

    void init(PFN_vkGetInstanceProcAddr gipa, VkInstance instance);
    void createSwapchain();
    void destroySwapchainParts();
    void collect(Frame& fr);
    bool down_ = false;
    TeardownReport downReport_;
    void destroyAll();
};

}  // namespace o2g::link
