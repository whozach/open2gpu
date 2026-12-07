// Open2GPU core/link tests: plain Vulkan helpers (no core::Device), shared by
// external_test.cpp and present_test.cpp. SPDX-License-Identifier: MIT
#pragma once

#include "link/frame_link.h"
#include "link/link_device.h"
#include "vk/check.h"
#include "vk/clock.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace o2gt {
using namespace o2g;

using KV = std::map<std::string, std::string>;
inline std::string get(const KV& kv, const std::string& k, const std::string& d) {
    auto it = kv.find(k);
    return it == kv.end() ? d : it->second;
}
inline double num(const KV& kv, const std::string& k, double d) {
    auto it = kv.find(k);
    return it == kv.end() ? d : atof(it->second.c_str());
}

inline std::string jsonStr(const std::string& s) {
    std::string o = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') o += '\\';
        if (c == '\n') { o += "\\n"; continue; }
        o += c;
    }
    return o + "\"";
}

struct St {
    int n = 0;
    double p50 = NAN, p95 = NAN, max = NAN;
};
inline St st(std::vector<double> v) {
    St s;
    s.n = int(v.size());
    if (v.empty()) return s;
    std::sort(v.begin(), v.end());
    auto pct = [&](double p) { return v[std::min(v.size() - 1, size_t(p * (v.size() - 1) + 0.5))]; };
    s.p50 = pct(0.5); s.p95 = pct(0.95); s.max = v.back();
    return s;
}
inline std::string sj(const St& s) {
    char b[160];
    snprintf(b, sizeof b, "{\"n\": %d, \"p50\": %.3f, \"p95\": %.3f, \"max\": %.3f}", s.n, s.p50, s.p95, s.max);
    return b;
}

inline uint32_t hashU(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16;
    return x;
}
inline uint16_t half8(uint32_t v) {
    if (!v) return 0;
    int e = 31 - __builtin_clz(v);
    return uint16_t(((e + 15) << 10) | ((v << (10 - e)) & 0x3ff));
}
inline uint64_t checkFrame(const void* p, uint32_t w, uint32_t h, bool fp16, uint32_t frame) {
    uint64_t bad = 0;
    auto* p32 = static_cast<const uint32_t*>(p);
    auto* p16 = static_cast<const uint16_t*>(p);
    for (uint64_t i = 0, n = uint64_t(w) * h; i < n; i++) {
        uint32_t hv = hashU(uint32_t(i % w) + uint32_t(i / w) * w + frame * 0x9E3779B9U);
        bool ok = !fp16 ? p32[i] == hv
                        : (p16[4 * i] == half8(hv & 255) && p16[4 * i + 1] == half8((hv >> 8) & 255) &&
                           p16[4 * i + 2] == half8((hv >> 16) & 255) && p16[4 * i + 3] == half8(hv >> 24));
        bad += !ok;
    }
    return bad;
}

// ------------------------------------------------ plain Vulkan, no core --
struct RawInstance {
    VkInstance inst = VK_NULL_HANDLE;
    struct Gpu {
        VkPhysicalDevice phys;
        std::string pci;
        std::string name;
    };
    std::vector<Gpu> gpus;  // real GPUs sorted by PCI address (gpu0 = lowest)
    explicit RawInstance(const std::vector<const char*>& instanceExts = {}) {
        VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "o2g-ext-test", 1, "none", 1, VK_API_VERSION_1_3};
        VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &ai};
        ci.enabledExtensionCount = uint32_t(instanceExts.size());
        ci.ppEnabledExtensionNames = instanceExts.data();
        O2G_CHECK(vkCreateInstance(&ci, nullptr, &inst));
        uint32_t n = 0;
        vkEnumeratePhysicalDevices(inst, &n, nullptr);
        std::vector<VkPhysicalDevice> pds(n);
        vkEnumeratePhysicalDevices(inst, &n, pds.data());
        for (auto pd : pds) {
            VkPhysicalDevicePCIBusInfoPropertiesEXT pci{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PCI_BUS_INFO_PROPERTIES_EXT};
            VkPhysicalDeviceProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &pci};
            uint32_t ne = 0;
            vkEnumerateDeviceExtensionProperties(pd, nullptr, &ne, nullptr);
            std::vector<VkExtensionProperties> ex(ne);
            vkEnumerateDeviceExtensionProperties(pd, nullptr, &ne, ex.data());
            bool hasPci = std::any_of(ex.begin(), ex.end(), [](auto& e) { return !strcmp(e.extensionName, VK_EXT_PCI_BUS_INFO_EXTENSION_NAME); });
            if (!hasPci) continue;
            vkGetPhysicalDeviceProperties2(pd, &p);
            if (p.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) continue;
            char b[32];
            snprintf(b, sizeof b, "%04x:%02x:%02x.%x", pci.pciDomain, pci.pciBus, pci.pciDevice, pci.pciFunction);
            gpus.push_back({pd, b, p.properties.deviceName});
        }
        std::sort(gpus.begin(), gpus.end(), [](auto& a, auto& b) { return a.pci < b.pci; });
        if (gpus.size() < 2) throw std::runtime_error("need two GPUs");
    }
    ~RawInstance() { vkDestroyInstance(inst, nullptr); }
};

struct RawDevice {
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    std::string pci, label;
    VkDevice dev = VK_NULL_HANDLE;
    uint32_t gfxFam = ~0u, xferFam = ~0u;
    VkQueue gfx = VK_NULL_HANDLE, xfer = VK_NULL_HANDLE, gfx2 = VK_NULL_HANDLE;  // gfx2: graphics family queue 1
    VkCommandPool gfxPool = VK_NULL_HANDLE;
    std::vector<std::string> exts;
    bool timeline = true, sync2 = true, hqr = true;
    VkPhysicalDeviceMemoryProperties mp{};
    std::mutex xferMu;  // shared with the link when --queue-lock=1

    struct Opt {
        bool linkExts = true, timeline = true, sync2 = true, transferQueue = true, semFd = true;
        std::vector<std::string> extraExts{};  // e.g. VK_KHR_swapchain
        bool bda = false;                      // bufferDeviceAddress + CaptureReplay (paired chunks)
        uint32_t gfxQueues = 1;                // 2 = render queue 0 + present queue 1
    };
    RawDevice(const RawInstance::Gpu& g, const std::string& lbl, const Opt& o) : phys(g.phys), pci(g.pci), label(lbl) {
        vkGetPhysicalDeviceMemoryProperties(phys, &mp);
        uint32_t nf = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(phys, &nf, nullptr);
        std::vector<VkQueueFamilyProperties> fp(nf);
        vkGetPhysicalDeviceQueueFamilyProperties(phys, &nf, fp.data());
        for (uint32_t i = 0; i < nf && gfxFam == ~0u; i++)
            if (fp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) gfxFam = i;
        for (uint32_t i = 0; i < nf && o.transferQueue && xferFam == ~0u; i++)
            if ((fp[i].queueFlags & VK_QUEUE_TRANSFER_BIT) && !(fp[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)))
                xferFam = i;
        if (o.linkExts) exts = link::requiredDeviceExtensions();
        if (o.semFd) exts.push_back(VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME);
        for (auto& e : o.extraExts) exts.push_back(e);
        exts.push_back(VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME);
        std::vector<const char*> ep;
        for (auto& e : exts) ep.push_back(e.c_str());
        timeline = o.timeline;
        sync2 = o.sync2;
        VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        f13.synchronization2 = sync2;
        VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
        f12.timelineSemaphore = timeline;
        f12.hostQueryReset = hqr;
        f12.bufferDeviceAddress = o.bda;
        f12.bufferDeviceAddressCaptureReplay = o.bda;
        VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12};
        const float prio[2] = {1.0f, 1.0f};
        const uint32_t ngfx = std::min(o.gfxQueues, fp[gfxFam].queueCount);
        VkDeviceQueueCreateInfo q[2] = {{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, gfxFam, ngfx, prio},
                                        {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, xferFam, 1, prio}};
        VkDeviceCreateInfo ci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f};
        ci.queueCreateInfoCount = xferFam == ~0u ? 1 : 2;
        ci.pQueueCreateInfos = q;
        ci.enabledExtensionCount = uint32_t(ep.size());
        ci.ppEnabledExtensionNames = ep.data();
        O2G_CHECK(vkCreateDevice(phys, &ci, nullptr, &dev));
        vkGetDeviceQueue(dev, gfxFam, 0, &gfx);
        if (ngfx > 1) vkGetDeviceQueue(dev, gfxFam, 1, &gfx2);
        if (xferFam != ~0u) vkGetDeviceQueue(dev, xferFam, 0, &xfer);
        VkCommandPoolCreateInfo pci2{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                                     VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, gfxFam};
        O2G_CHECK(vkCreateCommandPool(dev, &pci2, nullptr, &gfxPool));
    }
    ~RawDevice() {
        vkDeviceWaitIdle(dev);
        vkDestroyCommandPool(dev, gfxPool, nullptr);
        vkDestroyDevice(dev, nullptr);
    }
    link::ExternalDevice ext(VkInstance inst, bool queueLock) {
        link::ExternalDevice e;
        e.instance = inst;
        e.physicalDevice = phys;
        e.device = dev;
        e.getInstanceProcAddr = vkGetInstanceProcAddr;
        e.getDeviceProcAddr = vkGetDeviceProcAddr;
        e.transferQueue = xfer;
        e.transferFamily = xferFam;
        e.graphicsQueue = gfx;
        e.graphicsFamily = gfxFam;
        if (queueLock) {
            e.lockTransferQueue = [this] { xferMu.lock(); };
            e.unlockTransferQueue = [this] { xferMu.unlock(); };
        }
        e.enabledExtensions = exts;
        e.enabledFeatures.timelineSemaphore = timeline;
        e.enabledFeatures.synchronization2 = sync2;
        e.enabledFeatures.hostQueryReset = hqr;
        e.vramCapBytes = 512ull << 20;
        e.label = label;
        return e;
    }
    uint32_t memType(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid) const {
        for (uint32_t i = 0; i < mp.memoryTypeCount; i++)
            if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want && !(mp.memoryTypes[i].propertyFlags & avoid))
                return i;
        throw std::runtime_error("no memory type");
    }
};

struct HostBuf {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    void* map = nullptr;
};
inline HostBuf makeReadback(RawDevice& d, VkDeviceSize bytes) {
    HostBuf h;
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE};
    O2G_CHECK(vkCreateBuffer(d.dev, &bci, nullptr, &h.buf));
    VkMemoryRequirements r;
    vkGetBufferMemoryRequirements(d.dev, h.buf, &r);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, r.size,
                            d.memType(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                                      VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    O2G_CHECK(vkAllocateMemory(d.dev, &ai, nullptr, &h.mem));
    O2G_CHECK(vkBindBufferMemory(d.dev, h.buf, h.mem, 0));
    O2G_CHECK(vkMapMemory(d.dev, h.mem, 0, VK_WHOLE_SIZE, 0, &h.map));
    return h;
}
inline void freeBuf(RawDevice& d, HostBuf& h) {
    if (h.buf) vkDestroyBuffer(d.dev, h.buf, nullptr);
    if (h.mem) vkFreeMemory(d.dev, h.mem, nullptr);
    h = {};
}

inline VkCommandBuffer allocCb(RawDevice& d) {
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, d.gfxPool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer cb;
    O2G_CHECK(vkAllocateCommandBuffers(d.dev, &ai, &cb));
    return cb;
}

inline VkSemaphore timelineSem(RawDevice& d) {
    VkSemaphoreTypeCreateInfo t{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr, VK_SEMAPHORE_TYPE_TIMELINE, 0};
    VkSemaphoreCreateInfo ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &t};
    VkSemaphore s;
    O2G_CHECK(vkCreateSemaphore(d.dev, &ci, nullptr, &s));
    return s;
}

inline void submitWait(RawDevice& d, VkCommandBuffer cb, const VkSemaphoreSubmitInfo* wait) {
    VkCommandBufferSubmitInfo ci{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, cb, 0};
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.waitSemaphoreInfoCount = wait ? 1 : 0;
    si.pWaitSemaphoreInfos = wait;
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &ci;
    VkFence f;
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    O2G_CHECK(vkCreateFence(d.dev, &fci, nullptr, &f));
    O2G_CHECK(vkQueueSubmit2(d.gfx, 1, &si, f));
    VkResult r = vkWaitForFences(d.dev, 1, &f, VK_TRUE, 3'000'000'000ull);
    vkDestroyFence(d.dev, f, nullptr);
    if (r != VK_SUCCESS) throw std::runtime_error("GPU wait timeout on " + d.label);
}

inline void sleepUntil(int64_t t) {
    for (;;) {
        int64_t d = t - core::monotonicNs();
        if (d <= 0) return;
        if (d > 300000) std::this_thread::sleep_for(std::chrono::nanoseconds(d - 200000));
        else std::this_thread::yield();
    }
}

// Soft load edges (test-side GPU risk rules): a quiet pause after setup, frame
// rate ramping 10% -> 100% over `ramp` s, `seconds` at full rate (the only
// window that is measured), 100% -> 10% over `ramp` s, a quiet pause before
// teardown. Big allocations and device creation stay outside the ramps.
struct RampSchedule {
    double rate = 82.5, seconds = 12, ramp = 2, quiet = 1;
    int64_t t0 = 0;  // first submit
    static RampSchedule from(const KV& kv, double seconds, double rate) {
        RampSchedule r;
        r.seconds = seconds;
        r.rate = rate;
        r.ramp = std::clamp(num(kv, "ramp-s", 2), 0.0, 5.0);
        r.quiet = std::clamp(num(kv, "quiet-s", 1), 0.0, 10.0);
        return r;
    }
    void quietPause() const { if (quiet > 0) std::this_thread::sleep_for(std::chrono::milliseconds(int64_t(quiet * 1000))); }
    void start() { t0 = core::monotonicNs(); }
    int64_t end() const { return t0 + int64_t((2 * ramp + seconds) * 1e9); }
    double factor(int64_t t) const {
        const double tau = (t - t0) / 1e9;
        if (ramp <= 0) return 1;
        if (tau < ramp) return 0.1 + 0.9 * tau / ramp;
        if (tau < ramp + seconds) return 1;
        return std::max(0.1, 0.1 + 0.9 * (2 * ramp + seconds - tau) / ramp);
    }
    // time of the next submit after one at `prev`
    int64_t next(int64_t prev) const { return rate > 0 ? prev + int64_t(1e9 / (rate * factor(prev))) : prev; }
    // inside the measured full-rate window (skips 0.5 s when there is no ramp)
    bool timed(int64_t t) const {
        const double from = ramp > 0 ? ramp : 0.5;
        return t >= t0 + int64_t(from * 1e9) && t < t0 + int64_t((ramp + seconds) * 1e9);
    }
    std::string json() const {
        char b[160];
        snprintf(b, sizeof b, "{\"ramp_s\": %.1f, \"quiet_s\": %.1f, \"measured_s\": %.1f}", ramp, quiet, seconds);
        return b;
    }
};

// "teardown" JSON object of a link::ShutdownReport
inline std::string teardownJson(const link::ShutdownReport& r) {
    std::string steps;
    for (auto& s : r.steps) steps += (steps.empty() ? "" : " > ") + s;
    return std::string("{\"clean\": ") + (r.clean ? "true" : "false") + ", \"order\": " + jsonStr(steps) +
           ", \"detail\": " + jsonStr(r.detail) + "}";
}

struct StreamSummary {
    bool pass = false;
    uint64_t frames = 0, verified = 0, badFrames = 0, slow = 0, lowGen = 0;
};
}  // namespace o2gt

// external_test.cpp: the stream test on devices made by the caller (stream-ext,
// soak-ext). Prints one JSON object to stdout.
int streamOn(o2gt::RawInstance& ri, o2gt::RawDevice& g0, o2gt::RawDevice& g1, const o2gt::KV& kv,
             o2gt::StreamSummary* out = nullptr);
