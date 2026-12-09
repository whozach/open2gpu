// Open2GPU core/link: the view of one GPU that the link code works on.
// SPDX-License-Identifier: MIT
//
// FrameLink and KeepAlive do not own devices. They run on a LinkDevice, which
// is either
//   * a core::Device (tests, tools): LinkDevice(core::Device&), or
//   * a VkDevice someone else created, e.g. by DXVK: LinkDevice(ExternalDevice).
// All Vulkan calls go through function pointers loaded with the caller's
// vkGetDeviceProcAddr, so the link works with any loader setup.
//
// What an external device must have enabled at creation: see
// core/link/README.md ("Requirements for external devices") and
// requiredDeviceExtensions(). Anything missing throws std::runtime_error from
// the LinkDevice constructor, listing everything that is missing.
#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace o2g::core {
class Device;
}

namespace o2g::link {

// Device extensions both devices need (FrameLink). KeepAlive needs none.
std::vector<std::string> requiredDeviceExtensions();
// Optional: external_semaphore_fd (GPU-side hand-off, else CPU-wait) and
// calibrated_timestamps (GPU timestamps in FrameLink::timing()).
std::vector<std::string> optionalDeviceExtensions();

// Device-level functions used by the link (X-macro: name, fallback name).
#define O2G_LINK_DEVICE_FNS(X)                                          \
    X(DeviceWaitIdle, nullptr)                                          \
    X(DestroyDevice, nullptr)                                           \
    X(GetDeviceQueue, nullptr)                                          \
    X(QueueSubmit, nullptr)                                             \
    X(QueueSubmit2, "vkQueueSubmit2KHR")                                \
    X(QueueWaitIdle, nullptr)                                           \
    X(CreateCommandPool, nullptr)                                       \
    X(DestroyCommandPool, nullptr)                                      \
    X(AllocateCommandBuffers, nullptr)                                  \
    X(FreeCommandBuffers, nullptr)                                      \
    X(ResetCommandBuffer, nullptr)                                      \
    X(BeginCommandBuffer, nullptr)                                      \
    X(EndCommandBuffer, nullptr)                                        \
    X(CreateSemaphore, nullptr)                                         \
    X(DestroySemaphore, nullptr)                                        \
    X(WaitSemaphores, "vkWaitSemaphoresKHR")                            \
    X(GetSemaphoreCounterValue, "vkGetSemaphoreCounterValueKHR")        \
    X(CreateFence, nullptr)                                             \
    X(DestroyFence, nullptr)                                            \
    X(GetFenceStatus, nullptr)                                          \
    X(ResetFences, nullptr)                                             \
    X(WaitForFences, nullptr)                                           \
    X(CreateQueryPool, nullptr)                                         \
    X(DestroyQueryPool, nullptr)                                        \
    X(ResetQueryPool, "vkResetQueryPoolEXT")                            \
    X(GetQueryPoolResults, nullptr)                                     \
    X(CreateBuffer, nullptr)                                            \
    X(DestroyBuffer, nullptr)                                           \
    X(GetBufferMemoryRequirements, nullptr)                             \
    X(BindBufferMemory, nullptr)                                        \
    X(CreateImage, nullptr)                                             \
    X(DestroyImage, nullptr)                                            \
    X(GetImageMemoryRequirements, nullptr)                              \
    X(BindImageMemory, nullptr)                                         \
    X(CreateImageView, nullptr)                                         \
    X(DestroyImageView, nullptr)                                        \
    X(AllocateMemory, nullptr)                                          \
    X(FreeMemory, nullptr)                                              \
    X(CmdWriteTimestamp, nullptr)                                       \
    X(CmdPipelineBarrier2, "vkCmdPipelineBarrier2KHR")                  \
    X(CmdCopyImageToBuffer, nullptr)                                    \
    X(CmdCopyBufferToImage, nullptr)                                    \
    X(CmdCopyBuffer, nullptr)                                           \
    /* optional: only the host-relay sync mode needs it (checked there) */ \
    X(SignalSemaphore, "vkSignalSemaphoreKHR")                          \
    /* extension functions (null when the extension is not enabled) */  \
    X(GetMemoryHostPointerPropertiesEXT, nullptr)                       \
    X(GetSemaphoreFdKHR, nullptr)                                       \
    X(ImportSemaphoreFdKHR, nullptr)                                    \
    X(GetCalibratedTimestampsKHR, "vkGetCalibratedTimestampsEXT")

// windows.h maps CreateSemaphore to CreateSemaphoreA/W; keep our member name.
#pragma push_macro("CreateSemaphore")
#undef CreateSemaphore
struct LinkFns {
#define O2G_X(name, alt) PFN_vk##name name = nullptr;
    O2G_LINK_DEVICE_FNS(O2G_X)
#undef O2G_X
    // Loads every pointer (core name, then the KHR/EXT name). Missing ones stay null.
    static LinkFns load(PFN_vkGetDeviceProcAddr gdpa, VkDevice dev);
    // Names of the core (non-extension) functions that are null.
    std::vector<std::string> missingCore() const;
};
#pragma pop_macro("CreateSemaphore")

// Physical-device / instance-level functions.
struct LinkInstanceFns {
    PFN_vkGetPhysicalDeviceProperties GetPhysicalDeviceProperties = nullptr;
    PFN_vkGetPhysicalDeviceProperties2 GetPhysicalDeviceProperties2 = nullptr;
    PFN_vkGetPhysicalDeviceMemoryProperties GetPhysicalDeviceMemoryProperties = nullptr;
    PFN_vkGetPhysicalDeviceMemoryProperties2 GetPhysicalDeviceMemoryProperties2 = nullptr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties GetPhysicalDeviceQueueFamilyProperties = nullptr;
    PFN_vkGetPhysicalDeviceExternalSemaphoreProperties GetPhysicalDeviceExternalSemaphoreProperties = nullptr;
    PFN_vkCreateDevice CreateDevice = nullptr;
    PFN_vkGetDeviceProcAddr GetDeviceProcAddr = nullptr;
    // gipa == nullptr or instance == VK_NULL_HANDLE: this library's own loader.
    static LinkInstanceFns load(PFN_vkGetInstanceProcAddr gipa, VkInstance instance);
};

// A device created outside core (e.g. by DXVK). Nothing here is owned: the
// caller keeps the VkDevice alive until every FrameLink/KeepAlive on it is gone.
struct ExternalDevice {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    // Loader entry points. nullptr = this library's libvulkan.
    PFN_vkGetInstanceProcAddr getInstanceProcAddr = nullptr;
    PFN_vkGetDeviceProcAddr getDeviceProcAddr = nullptr;  // nullptr = from getInstanceProcAddr

    // Queue the link records its copies on. Best: a queue of a transfer-only
    // family (copy engine). The link submits to it from its own thread.
    VkQueue transferQueue = VK_NULL_HANDLE;
    uint32_t transferFamily = ~0u;
    // Graphics queue family (images shared with it are made CONCURRENT;
    // KeepAlive SharedGraphicsQueue submits here).
    VkQueue graphicsQueue = VK_NULL_HANDLE;
    uint32_t graphicsFamily = ~0u;
    // If the owner also submits to transferQueue, give the link its lock
    // (Vulkan queues are not thread-safe). Unset = the link has the queue alone.
    std::function<void()> lockTransferQueue, unlockTransferQueue;
    // For a Vulkan layer: the loader's vkSetDeviceLoaderData. Called on each
    // command buffer the link allocates (they are made below the layer, so
    // no loader trampoline sets their dispatch pointer). Unset = not needed.
    std::function<VkResult(VkDevice, void*)> setLoaderData;

    // What was enabled in VkDeviceCreateInfo (the link cannot query this).
    std::vector<std::string> enabledExtensions;
    struct Features {
        bool timelineSemaphore = false;  // required
        bool synchronization2 = false;   // required
        bool hostQueryReset = false;     // optional: GPU timestamps
    } enabledFeatures;

    // Cap on device-local memory the link itself allocates on this device
    // (link images, KeepAlive buffers). The host ring is not device-local.
    uint64_t vramCapBytes = 256ull << 20;
    std::string label;  // for messages, e.g. "gpu1"
};

struct LinkQueue {
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t family = ~0u;
};

class LinkDevice {
public:
#ifndef O2G_LINK_NO_CORE
    explicit LinkDevice(core::Device& d);
#endif
    // Throws std::runtime_error listing every missing extension / feature /
    // function / handle.
    // FrameLink: everything in the README list. Basic: only the handles and
    // core functions (KeepAlive on its own device).
    enum class Need { FrameLink, Basic };
    explicit LinkDevice(const ExternalDevice& e, Need need = Need::FrameLink);
    LinkDevice(const LinkDevice&) = delete;
    LinkDevice& operator=(const LinkDevice&) = delete;

    VkDevice handle() const { return dev_; }
    VkPhysicalDevice phys() const { return phys_; }
    const std::string& label() const { return label_; }
    const LinkFns& fn() const { return fn_; }
    const LinkInstanceFns& ifn() const { return ifn_; }
    PFN_vkGetDeviceProcAddr gdpa() const { return ifn_.GetDeviceProcAddr; }
    bool external() const { return core_ == nullptr; }
    core::Device* coreDevice() const { return core_; }

    const LinkQueue& transfer() const { return xfer_; }
    const LinkQueue& graphics() const { return gfx_; }
    // Submit to transfer() under the owner's lock (if one was given).
    VkResult submitTransfer(const VkSubmitInfo2& si, VkFence fence = VK_NULL_HANDLE);
    // A command buffer the link allocated: its loader dispatch pointer set
    // (ExternalDevice::setLoaderData), if one was given.
    VkResult prepareCommandBuffer(VkCommandBuffer cb) const {
        return setLoaderData_ ? setLoaderData_(dev_, cb) : VK_SUCCESS;
    }

    bool extensionEnabled(const char* name) const;
    bool hostQueryResetEnabled() const { return hostQueryReset_; }
    const VkPhysicalDeviceProperties& properties() const { return props_; }
    const VkPhysicalDeviceMemoryProperties& memoryProperties() const { return mem_; }

    // Memory the link allocates. core::Device: its accounting and cap.
    // External: own count of device-local bytes against vramCapBytes.
    VkDeviceMemory allocate(const VkMemoryRequirements& req, VkMemoryPropertyFlags required,
                            VkMemoryPropertyFlags avoid = 0, const void* allocNext = nullptr);
    void free(VkDeviceMemory mem);
    uint64_t deviceLocalAllocated() const;

    bool hasCalibratedClock() const { return calibrated_; }
    int64_t ticksToMonotonicNs(uint64_t ticks) const;

private:
    core::Device* core_ = nullptr;
    VkDevice dev_ = VK_NULL_HANDLE;
    VkPhysicalDevice phys_ = VK_NULL_HANDLE;
    std::string label_;
    LinkFns fn_;
    LinkInstanceFns ifn_;
    LinkQueue xfer_, gfx_;
    std::function<void()> lock_, unlock_;
    std::function<VkResult(VkDevice, void*)> setLoaderData_;
    std::vector<std::string> exts_;
    bool hostQueryReset_ = false;
    VkPhysicalDeviceProperties props_{};
    VkPhysicalDeviceMemoryProperties mem_{};
    uint64_t cap_ = 0;
    mutable std::mutex memMu_;
    std::unordered_map<VkDeviceMemory, uint64_t> local_;  // external: device-local allocations
    uint64_t localBytes_ = 0;
    bool calibrated_ = false;
    uint64_t calTicks_ = 0;
    int64_t calMonoNs_ = 0;

    void calibrate();
};

}  // namespace o2g::link
