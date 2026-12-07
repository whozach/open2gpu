// Open2GPU core: one VkDevice per physical GPU. SPDX-License-Identifier: MIT
#include "vk/device.h"

#include "vk/check.h"
#include "vk/clock.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace o2g::core {

namespace {

std::vector<std::string> deviceExtensions(VkPhysicalDevice pd) {
    uint32_t n = 0;
    vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, nullptr);
    std::vector<VkExtensionProperties> exts(n);
    vkEnumerateDeviceExtensionProperties(pd, nullptr, &n, exts.data());
    std::vector<std::string> out;
    out.reserve(n);
    for (const auto& e : exts) out.emplace_back(e.extensionName);
    return out;
}

bool contains(const std::vector<std::string>& v, const std::string& s) {
    return std::find(v.begin(), v.end(), s) != v.end();
}

std::string mib(uint64_t bytes) { return std::to_string(bytes >> 20) + " MiB"; }

}  // namespace

Device::Device(const Instance& inst, const GpuInfo& gpu, const Options& opts)
    : gpu_(gpu), opts_(opts) {
    (void)inst;
    vkGetPhysicalDeviceProperties(gpu.phys, &props_);
    vkGetPhysicalDeviceMemoryProperties(gpu.phys, &mem_);

    // ---- extensions
    const auto available = deviceExtensions(gpu.phys);
    for (const auto& e : opts.requiredExtensions) {
        if (!contains(available, e))
            throw std::runtime_error(gpu.pci.str() + ": required extension " + e + " missing");
        enabledExts_.push_back(e);
    }
    std::vector<std::string> optional = opts.optionalExtensions;
    optional.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
    optional.push_back(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
    for (const auto& e : optional)
        if (contains(available, e) && !contains(enabledExts_, e)) enabledExts_.push_back(e);
    // Older drivers only have the EXT form of calibrated timestamps.
    if (!contains(enabledExts_, VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME) &&
        contains(available, VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME))
        enabledExts_.push_back(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);

    std::vector<const char*> extPtrs;
    for (const auto& e : enabledExts_) extPtrs.push_back(e.c_str());

    // ---- features (Vulkan 1.3 core: dynamic rendering, sync2, timelines)
    VkPhysicalDeviceVulkan13Features have13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features have12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    have12.pNext = &have13;
    VkPhysicalDeviceFeatures2 have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    have.pNext = &have12;
    vkGetPhysicalDeviceFeatures2(gpu.phys, &have);
    if (!have13.dynamicRendering || !have13.synchronization2 || !have12.timelineSemaphore)
        throw std::runtime_error(gpu.pci.str() +
                                 ": needs dynamicRendering, synchronization2, timelineSemaphore");
    const bool wantBda = opts.bufferDeviceAddress || opts.bufferDeviceAddressCaptureReplay;
    if (wantBda && !have12.bufferDeviceAddress)
        throw std::runtime_error(gpu.pci.str() + ": bufferDeviceAddress not supported");
    if (opts.bufferDeviceAddressCaptureReplay && !have12.bufferDeviceAddressCaptureReplay)
        throw std::runtime_error(gpu.pci.str() + ": bufferDeviceAddressCaptureReplay not supported");

    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    f13.dynamicRendering = VK_TRUE;
    f13.synchronization2 = VK_TRUE;
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    f12.pNext = &f13;
    f12.timelineSemaphore = VK_TRUE;
    f12.hostQueryReset = have12.hostQueryReset;
    f12.bufferDeviceAddress = wantBda ? VK_TRUE : VK_FALSE;
    f12.bufferDeviceAddressCaptureReplay = opts.bufferDeviceAddressCaptureReplay ? VK_TRUE : VK_FALSE;
    VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    f.pNext = &f12;

    // ---- queues
    uint32_t nf = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu.phys, &nf, nullptr);
    std::vector<VkQueueFamilyProperties> fams(nf);
    vkGetPhysicalDeviceQueueFamilyProperties(gpu.phys, &nf, fams.data());
    for (uint32_t i = 0; i < nf && gfx_.family == ~0u; ++i)
        if (fams[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) gfx_.family = i;
    if (gfx_.family == ~0u) throw std::runtime_error(gpu.pci.str() + ": no graphics queue");
    gfxTimestampBits_ = fams[gfx_.family].timestampValidBits;
    if (opts.transferQueue) {
        for (uint32_t i = 0; i < nf && xfer_.family == ~0u; ++i) {
            const auto fl = fams[i].queueFlags;
            if ((fl & VK_QUEUE_TRANSFER_BIT) && !(fl & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)))
                xfer_.family = i;
        }
    }

    const float prio = 1.0f;
    std::vector<VkDeviceQueueCreateInfo> qci;
    for (uint32_t fam : {gfx_.family, xfer_.family}) {
        if (fam == ~0u) continue;
        VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        q.queueFamilyIndex = fam;
        q.queueCount = 1;
        q.pQueuePriorities = &prio;
        qci.push_back(q);
    }

    VkDeviceCreateInfo ci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    ci.pNext = &f;
    ci.queueCreateInfoCount = uint32_t(qci.size());
    ci.pQueueCreateInfos = qci.data();
    ci.enabledExtensionCount = uint32_t(extPtrs.size());
    ci.ppEnabledExtensionNames = extPtrs.data();
    O2G_CHECK(vkCreateDevice(gpu.phys, &ci, nullptr, &dev_));

    createQueue(gfx_);
    if (xfer_.family != ~0u) createQueue(xfer_);

    // ---- clock calibration
    if (extensionEnabled(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME))
        getCalibrated_ = reinterpret_cast<PFN_vkGetCalibratedTimestampsKHR>(
            vkGetDeviceProcAddr(dev_, "vkGetCalibratedTimestampsKHR"));
    else if (extensionEnabled(VK_EXT_CALIBRATED_TIMESTAMPS_EXTENSION_NAME))
        getCalibrated_ = reinterpret_cast<PFN_vkGetCalibratedTimestampsKHR>(
            vkGetDeviceProcAddr(dev_, "vkGetCalibratedTimestampsEXT"));
    if (getCalibrated_) {
        try {
            calibrateClock();
        } catch (const VulkanError&) {
            getCalibrated_ = nullptr;  // no DEVICE + host clock pair on this driver
        }
    }
}

Device::~Device() {
    if (!dev_) return;
    vkDeviceWaitIdle(dev_);
    for (Queue* q : {&gfx_, &xfer_})
        if (q->pool) vkDestroyCommandPool(dev_, q->pool, nullptr);
    for (auto& [mem, info] : allocs_) vkFreeMemory(dev_, mem, nullptr);  // leaks from callers
    vkDestroyDevice(dev_, nullptr);
}

void Device::createQueue(Queue& q) {
    vkGetDeviceQueue(dev_, q.family, 0, &q.queue);
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = q.family;
    O2G_CHECK(vkCreateCommandPool(dev_, &pci, nullptr, &q.pool));
}

std::string Device::label() const {
    return "gpu" + std::to_string(gpu_.ordinal) + " (" + gpu_.pci.str() + ", " + gpu_.name + ")";
}

bool Device::extensionEnabled(const char* name) const { return contains(enabledExts_, name); }

uint32_t Device::findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags required,
                                VkMemoryPropertyFlags avoid) const {
    for (uint32_t i = 0; i < mem_.memoryTypeCount; ++i) {
        if (!(typeBits & (1u << i))) continue;
        const auto fl = mem_.memoryTypes[i].propertyFlags;
        if ((fl & required) == required && !(fl & avoid)) return i;
    }
    return ~0u;
}

void Device::deviceLocalBudget(uint64_t& budget, uint64_t& usage) const {
    budget = usage = 0;
    if (!extensionEnabled(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME)) return;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT b{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
    p.pNext = &b;
    vkGetPhysicalDeviceMemoryProperties2(gpu_.phys, &p);
    for (uint32_t h = 0; h < p.memoryProperties.memoryHeapCount; ++h) {
        if (p.memoryProperties.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
            if (b.heapBudget[h] > budget) {
                budget = b.heapBudget[h];
                usage = b.heapUsage[h];
            }
        }
    }
}

VkDeviceMemory Device::allocate(const VkMemoryRequirements& req, VkMemoryPropertyFlags required,
                                VkMemoryPropertyFlags avoid, const void* allocNext) {
    const uint32_t type = findMemoryType(req.memoryTypeBits, required, avoid);
    if (type == ~0u) throw std::runtime_error(label() + ": no matching memory type");
    const uint32_t heap = mem_.memoryTypes[type].heapIndex;
    const bool local = mem_.memoryHeaps[heap].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;

    std::lock_guard<std::mutex> lock(memMutex_);
    if (local) {
        if (localBytes_ + req.size > opts_.vramCapBytes)
            throw std::runtime_error(label() + ": VRAM cap reached (" + mib(localBytes_) + " used + " +
                                     mib(req.size) + " asked > cap " + mib(opts_.vramCapBytes) + ")");
        uint64_t budget = 0, usage = 0;
        deviceLocalBudget(budget, usage);
        if (budget && usage + req.size + opts_.vramReserveBytes > budget)
            throw std::runtime_error(label() + ": not enough free VRAM (budget " + mib(budget) +
                                     ", in use " + mib(usage) + ", asked " + mib(req.size) + ")");
    }
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.pNext = allocNext;
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = type;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    O2G_CHECK(vkAllocateMemory(dev_, &ai, nullptr, &mem));
    allocs_[mem] = {req.size, local};
    if (local) localBytes_ += req.size;
    return mem;
}

void Device::free(VkDeviceMemory mem) {
    if (!mem) return;
    std::lock_guard<std::mutex> lock(memMutex_);
    auto it = allocs_.find(mem);
    if (it != allocs_.end()) {
        if (it->second.second) localBytes_ -= it->second.first;
        allocs_.erase(it);
    }
    vkFreeMemory(dev_, mem, nullptr);
}

void Device::calibrateClock() {
    if (!getCalibrated_) throw std::runtime_error(label() + ": no calibrated timestamps");
    VkCalibratedTimestampInfoKHR info[2]{};
    info[0].sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR;
    info[0].timeDomain = VK_TIME_DOMAIN_DEVICE_KHR;
    info[1].sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR;
    // The host time domain that is monotonicNs()'s clock (platform/clock.h).
#ifdef _WIN32
    info[1].timeDomain = VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR;
#else
    info[1].timeDomain = VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR;
#endif
    // Keep the sample with the smallest reported uncertainty.
    uint64_t bestDev = ~0ull;
    for (int i = 0; i < 5; ++i) {
        uint64_t ts[2]{}, maxDev = 0;
        O2G_CHECK(getCalibrated_(dev_, 2, info, ts, &maxDev));
        if (maxDev < bestDev) {
            bestDev = maxDev;
            calTicks_ = ts[0];
            calMonoNs_ = platform::hostTimestampToNs(ts[1]);
        }
    }
}

int64_t Device::ticksToMonotonicNs(uint64_t ticks) const {
    const int64_t dt = int64_t(ticks - calTicks_);
    return calMonoNs_ + int64_t(double(dt) * double(props_.limits.timestampPeriod));
}

}  // namespace o2g::core
