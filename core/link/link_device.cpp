// Open2GPU core/link: LinkDevice (core::Device or an external VkDevice).
// SPDX-License-Identifier: MIT
#include "link/link_device.h"

#include "vk/check.h"
#ifndef O2G_LINK_NO_CORE
#include "vk/device.h"
#endif

#include <algorithm>
#include <cstring>
#include <iterator>
#include <stdexcept>

namespace o2g::link {

std::vector<std::string> requiredDeviceExtensions() {
    return {VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME};
}

std::vector<std::string> optionalDeviceExtensions() {
    // external_semaphore_fd: GPU-side hand-off (SyncMode::SyncFd), Linux only;
    //   without it FrameLink uses SyncMode::CpuWait.
    // calibrated_timestamps (or the EXT form): GPU timestamps in timing().
    return {VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME, VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME};
}

LinkFns LinkFns::load(PFN_vkGetDeviceProcAddr gdpa, VkDevice dev) {
    LinkFns f;
#define O2G_X(name, alt)                                                                          \
    f.name = reinterpret_cast<PFN_vk##name>(gdpa(dev, "vk" #name));                               \
    if (!f.name && alt) f.name = reinterpret_cast<PFN_vk##name>(gdpa(dev, static_cast<const char*>(alt)));
    O2G_LINK_DEVICE_FNS(O2G_X)
#undef O2G_X
    return f;
}

std::vector<std::string> LinkFns::missingCore() const {
    std::vector<std::string> out;
    static const char* ext[] = {"SignalSemaphore", "GetMemoryHostPointerPropertiesEXT", "GetSemaphoreFdKHR", "ImportSemaphoreFdKHR",
                                "GetCalibratedTimestampsKHR"};
#define O2G_X(name, alt)                                                                            \
    if (!name && std::none_of(std::begin(ext), std::end(ext), [](const char* e) { return !strcmp(e, #name); })) \
        out.push_back("vk" #name);
    O2G_LINK_DEVICE_FNS(O2G_X)
#undef O2G_X
    return out;
}

LinkInstanceFns LinkInstanceFns::load(PFN_vkGetInstanceProcAddr gipa, VkInstance instance) {
    LinkInstanceFns f;
    if (!gipa || !instance) {
#ifdef O2G_LINK_NO_CORE
        throw std::runtime_error("LinkDevice: ExternalDevice needs instance and getInstanceProcAddr (built with O2G_LINK_NO_CORE, no loader fallback)");
#else
        f.GetPhysicalDeviceProperties = &vkGetPhysicalDeviceProperties;
        f.GetPhysicalDeviceProperties2 = &vkGetPhysicalDeviceProperties2;
        f.GetPhysicalDeviceMemoryProperties = &vkGetPhysicalDeviceMemoryProperties;
        f.GetPhysicalDeviceMemoryProperties2 = &vkGetPhysicalDeviceMemoryProperties2;
        f.GetPhysicalDeviceQueueFamilyProperties = &vkGetPhysicalDeviceQueueFamilyProperties;
        f.GetPhysicalDeviceExternalSemaphoreProperties = &vkGetPhysicalDeviceExternalSemaphoreProperties;
        f.CreateDevice = &vkCreateDevice;
        f.GetDeviceProcAddr = &vkGetDeviceProcAddr;
        return f;
#endif
    }
#define O2G_I(name) f.name = reinterpret_cast<PFN_vk##name>(gipa(instance, "vk" #name));
    O2G_I(GetPhysicalDeviceProperties)
    O2G_I(GetPhysicalDeviceProperties2)
    O2G_I(GetPhysicalDeviceMemoryProperties)
    O2G_I(GetPhysicalDeviceMemoryProperties2)
    O2G_I(GetPhysicalDeviceQueueFamilyProperties)
    O2G_I(GetPhysicalDeviceExternalSemaphoreProperties)
    O2G_I(CreateDevice)
    O2G_I(GetDeviceProcAddr)
#undef O2G_I
    if (!f.GetPhysicalDeviceProperties2)
        f.GetPhysicalDeviceProperties2 =
            reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(gipa(instance, "vkGetPhysicalDeviceProperties2KHR"));
    if (!f.GetPhysicalDeviceMemoryProperties2)
        f.GetPhysicalDeviceMemoryProperties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties2>(
            gipa(instance, "vkGetPhysicalDeviceMemoryProperties2KHR"));
    if (!f.GetPhysicalDeviceExternalSemaphoreProperties)
        f.GetPhysicalDeviceExternalSemaphoreProperties = reinterpret_cast<PFN_vkGetPhysicalDeviceExternalSemaphoreProperties>(
            gipa(instance, "vkGetPhysicalDeviceExternalSemaphorePropertiesKHR"));
    return f;
}

// ---------------------------------------------------------------- core --
#ifndef O2G_LINK_NO_CORE
LinkDevice::LinkDevice(core::Device& d) : core_(&d), dev_(d.handle()), phys_(d.phys()), label_(d.label()) {
    ifn_ = LinkInstanceFns::load(nullptr, VK_NULL_HANDLE);
    fn_ = LinkFns::load(ifn_.GetDeviceProcAddr, dev_);
    xfer_ = {d.transfer().queue, d.transfer().family};
    gfx_ = {d.graphics().queue, d.graphics().family};
    props_ = d.properties();
    mem_ = d.memoryProperties();
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12};
    vkGetPhysicalDeviceFeatures2(phys_, &f);
    hostQueryReset_ = f12.hostQueryReset;  // core::Device enables it whenever supported
    calibrated_ = d.hasCalibratedClock();
}
#endif

// ------------------------------------------------------------ external --
LinkDevice::LinkDevice(const ExternalDevice& e, Need need)
    : dev_(e.device), phys_(e.physicalDevice), label_(e.label.empty() ? "external device" : e.label) {
    std::vector<std::string> missing;
    if (!e.instance) missing.push_back("VkInstance handle");
    if (!e.physicalDevice) missing.push_back("VkPhysicalDevice handle");
    if (!e.device) missing.push_back("VkDevice handle");
    const bool full = need == Need::FrameLink;
    if (full && (!e.transferQueue || e.transferFamily == ~0u)) missing.push_back("transfer queue + family index");
    if (full && e.graphicsFamily == ~0u) missing.push_back("graphics queue family index");
    if (bool(e.lockTransferQueue) != bool(e.unlockTransferQueue)) missing.push_back("both lockTransferQueue and unlockTransferQueue (or neither)");
    if (!missing.empty()) {
        std::string m;
        for (auto& s : missing) m += (m.empty() ? "" : ", ") + s;
        throw std::runtime_error("LinkDevice(" + label_ + "): missing " + m);
    }

    ifn_ = LinkInstanceFns::load(e.getInstanceProcAddr, e.getInstanceProcAddr ? e.instance : VK_NULL_HANDLE);
    if (e.getDeviceProcAddr) ifn_.GetDeviceProcAddr = e.getDeviceProcAddr;
    if (!ifn_.GetDeviceProcAddr) throw std::runtime_error("LinkDevice(" + label_ + "): no vkGetDeviceProcAddr");
    fn_ = LinkFns::load(ifn_.GetDeviceProcAddr, dev_);
    exts_ = e.enabledExtensions;
    xfer_ = {e.transferQueue, e.transferFamily};
    gfx_ = {e.graphicsQueue, e.graphicsFamily};
    lock_ = e.lockTransferQueue;
    unlock_ = e.unlockTransferQueue;
    setLoaderData_ = e.setLoaderData;
    cap_ = e.vramCapBytes;
    hostQueryReset_ = e.enabledFeatures.hostQueryReset;

    if (full) {
        for (auto& x : requiredDeviceExtensions())
            if (!extensionEnabled(x.c_str())) missing.push_back("extension " + x);
        if (!e.enabledFeatures.timelineSemaphore) missing.push_back("feature timelineSemaphore");
        if (!e.enabledFeatures.synchronization2) missing.push_back("feature synchronization2");
        for (auto& f : fn_.missingCore()) missing.push_back("function " + f);
    } else if (!fn_.QueueSubmit || !fn_.CreateBuffer || !fn_.AllocateMemory) {
        missing.push_back("core Vulkan 1.0 functions (wrong vkGetDeviceProcAddr?)");
    }
    if (extensionEnabled(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME) && !fn_.GetMemoryHostPointerPropertiesEXT)
        missing.push_back("function vkGetMemoryHostPointerPropertiesEXT");
    if (extensionEnabled(VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME) && !(fn_.GetSemaphoreFdKHR && fn_.ImportSemaphoreFdKHR))
        missing.push_back("functions vkGetSemaphoreFdKHR/vkImportSemaphoreFdKHR");
    if (!missing.empty()) {
        std::string m;
        for (auto& s : missing) m += (m.empty() ? "" : ", ") + s;
        throw std::runtime_error("LinkDevice(" + label_ + "): the device was created without: " + m +
                                 " (see core/link/README.md, requirements for external devices)");
    }

    ifn_.GetPhysicalDeviceProperties(phys_, &props_);
    ifn_.GetPhysicalDeviceMemoryProperties(phys_, &mem_);
    // Only the KHR/EXT calibrated-timestamps function counts if its extension was enabled.
    const bool calExt = extensionEnabled(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) ||
                        extensionEnabled(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
    if (!calExt) fn_.GetCalibratedTimestampsKHR = nullptr;
#ifdef _WIN32
    // The host clock here is CLOCK_MONOTONIC; Windows has no such domain. GPU durations still work.
    fn_.GetCalibratedTimestampsKHR = nullptr;
#endif
    if (fn_.GetCalibratedTimestampsKHR) {
        try {
            calibrate();
            calibrated_ = true;
        } catch (const std::exception&) {
            calibrated_ = false;
        }
    }
}

bool LinkDevice::extensionEnabled(const char* name) const {
#ifndef O2G_LINK_NO_CORE
    if (core_) return core_->extensionEnabled(name);
#endif
    return std::find(exts_.begin(), exts_.end(), name) != exts_.end();
}

VkResult LinkDevice::submitTransfer(const VkSubmitInfo2& si, VkFence fence) {
    if (lock_) lock_();
    VkResult r = fn_.QueueSubmit2(xfer_.queue, 1, &si, fence);
    if (unlock_) unlock_();
    return r;
}

VkDeviceMemory LinkDevice::allocate(const VkMemoryRequirements& req, VkMemoryPropertyFlags required,
                                    VkMemoryPropertyFlags avoid, const void* allocNext) {
#ifndef O2G_LINK_NO_CORE
    if (core_) return core_->allocate(req, required, avoid, allocNext);
#endif
    uint32_t type = ~0u;
    for (uint32_t i = 0; i < mem_.memoryTypeCount && type == ~0u; ++i) {
        const auto fl = mem_.memoryTypes[i].propertyFlags;
        if ((req.memoryTypeBits & (1u << i)) && (fl & required) == required && !(fl & avoid)) type = i;
    }
    if (type == ~0u) throw std::runtime_error(label_ + ": no matching memory type");
    const bool local = mem_.memoryHeaps[mem_.memoryTypes[type].heapIndex].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
    std::lock_guard<std::mutex> lk(memMu_);
    if (local && localBytes_ + req.size > cap_)
        throw std::runtime_error(label_ + ": link VRAM cap reached (" + std::to_string(localBytes_ >> 20) + " MiB used + " +
                                 std::to_string(req.size >> 20) + " MiB > cap " + std::to_string(cap_ >> 20) + " MiB)");
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, allocNext, req.size, type};
    VkDeviceMemory m = VK_NULL_HANDLE;
    O2G_CHECK(fn_.AllocateMemory(dev_, &ai, nullptr, &m));
    if (local) {
        local_[m] = req.size;
        localBytes_ += req.size;
    }
    return m;
}

void LinkDevice::free(VkDeviceMemory mem) {
    if (!mem) return;
#ifndef O2G_LINK_NO_CORE
    if (core_) return core_->free(mem);
#endif
    {
        std::lock_guard<std::mutex> lk(memMu_);
        auto it = local_.find(mem);
        if (it != local_.end()) {
            localBytes_ -= it->second;
            local_.erase(it);
        }
    }
    fn_.FreeMemory(dev_, mem, nullptr);
}

uint64_t LinkDevice::deviceLocalAllocated() const {
#ifndef O2G_LINK_NO_CORE
    if (core_) return core_->deviceLocalAllocated();
#endif
    std::lock_guard<std::mutex> lk(memMu_);
    return localBytes_;
}

void LinkDevice::calibrate() {
    VkCalibratedTimestampInfoKHR info[2]{};
    info[0].sType = info[1].sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR;
    info[0].timeDomain = VK_TIME_DOMAIN_DEVICE_KHR;
    info[1].timeDomain = VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR;
    uint64_t best = ~0ull;
    for (int i = 0; i < 5; ++i) {
        uint64_t ts[2]{}, dev = 0;
        O2G_CHECK(fn_.GetCalibratedTimestampsKHR(dev_, 2, info, ts, &dev));
        if (dev < best) {
            best = dev;
            calTicks_ = ts[0];
            calMonoNs_ = int64_t(ts[1]);
        }
    }
}

int64_t LinkDevice::ticksToMonotonicNs(uint64_t ticks) const {
#ifndef O2G_LINK_NO_CORE
    if (core_) return core_->ticksToMonotonicNs(ticks);
#endif
    return calMonoNs_ + int64_t(double(int64_t(ticks - calTicks_)) * double(props_.limits.timestampPeriod));
}

}  // namespace o2g::link
