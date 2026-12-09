// Open2GPU layer tests: a fake loader and a fake driver that log every API
// call, for tests that compare what reaches the driver with and without the
// layer. No Vulkan loader, no GPU driver. SPDX-License-Identifier: MIT
#pragma once

#include "afr_layer.h"
#include "gpu_sim.h"

#include <vulkan/vk_layer.h>
#include <vulkan/vulkan.h>

#include <dlfcn.h>

#include <cstdarg>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

namespace fake {

// Vendor ID the layer accepts for creating a twin device (afr_layer.cpp).
constexpr uint32_t kTestVendor = 0x1FFFF;
constexpr uint32_t kNvidiaVendor = 0x10de;
void* const kIcdMagic = reinterpret_cast<void*>(uintptr_t(0x01CDC0DE));

// ---- driver state --------------------------------------------------------------
struct Obj {
    void* key = kIcdMagic;  // dispatch pointer slot
    int id = 0;
};
struct Device {
    Obj obj;  // must be first
    int pd = 0;
    bool sync2 = false;  // synchronization2 enabled at creation
    std::vector<std::string> ext;
    Obj queues[2];                                        // index 0 of families 0 and 1
    std::map<std::pair<uint32_t, uint32_t>, std::unique_ptr<Obj>> more;  // other indices
    std::vector<int> simQueues;                           // queues handed out (for vkDeviceWaitIdle)
    uint32_t queueCount[2] = {0, 0};                      // queues created per family
};
// Queue ids: device * 10 + family + 100 * index (index 0 keeps the short ids).
inline int queueId(int device, uint32_t family, uint32_t index) {
    return device * 10 + static_cast<int>(family) + 100 * static_cast<int>(index);
}
constexpr int kPresentQueue = 9999;  // the presentation engine, as a queue of the simulated GPUs

struct Env {
    // configuration
    uint32_t gpus = 2;
    uint32_t vendor = kTestVendor;
    uint32_t deviceID[2] = {0x2c05, 0x2c05};  // the same model twice, as on the target PC
    std::vector<std::string> ext[2] = {
        {"VK_KHR_swapchain", "VK_EXT_external_memory_host", "VK_KHR_external_semaphore_fd", "VK_KHR_timeline_semaphore"},
        {"VK_KHR_swapchain", "VK_EXT_external_memory_host", "VK_KHR_external_semaphore_fd", "VK_KHR_timeline_semaphore"}};
    // logs
    std::vector<std::string> log;        // API calls that reached the driver
    std::vector<std::string> loaderLog;  // loader callbacks the layer used
    // objects
    Obj instance;
    Obj pds[2];
    std::vector<std::unique_ptr<Device>> devices;
    char keys[16] = {};  // dispatch keys handed out by the "loader"
    int nextKey = 1;
    uint64_t nextSwapchain = 0;
    uint32_t nextImage = 0;
    VkResult createDeviceResult = VK_SUCCESS;
    int failCreateOnPd = -1;  // CreateDevice on this GPU fails (configuration: kept by reset())
    std::string refuseExt[2];  // listed, but CreateDevice refuses it (a driver bug; configuration)
    uint32_t familyCount[2] = {2, 1};  // queues per family: 0 graphics+compute+transfer, 1 transfer (configuration)
    // simulated GPUs and the objects on them
    sim::Gpu sim;
    std::mt19937 rng{1};
    struct Sem {
        int device = 0;
        bool timeline = false;
        bool syncFdExport = false;
    };
    std::map<uint64_t, Sem> sems;
    std::map<uint64_t, uint64_t> tempImport;  // semaphore -> imported payload, for its next wait
    std::map<uint64_t, uint64_t> lastImport;  // semaphore -> last imported payload
    std::map<int, uint64_t> fds;              // open sync_fds -> payload
    int nextFd = 1 << 24;  // above any real descriptor: the layer may close() one
    std::map<uint64_t, int> fences, pools;    // handle -> device
    std::map<uint64_t, uint32_t> poolFlags;
    std::vector<std::unique_ptr<Obj>> cmdbufs;
    std::map<int, int> cbState;               // 0 initial, 1 recording, 2 executable, -1 freed
    std::map<int, uint64_t> cbPool;
    uint64_t nextHandle = 0;
    std::vector<std::string> submitLog;       // every batch that reached a queue
    std::vector<std::string> misuse;          // API misuse the fake driver saw
    // failures to inject (per game; reset() clears them)
    int failSubmitOnQueue = -1;   // vkQueueSubmit on this queue id returns DEVICE_LOST
    int failSubmitSkip = 0;       // ... after this many submits on it went through
    int failImportAt = -1;        // the n-th vkImportSemaphoreFdKHR (from 0) fails
    int imports = 0;
    bool failSubmitOnce = false;  // ... only that one submit fails
    VkResult failSubmitResult = VK_ERROR_DEVICE_LOST;  // ... with this error
    int failAllocOnDevice = -1;   // vkAllocateCommandBuffers on this device fails (from the game's first allocation on)
    bool failAllocArmedByTest = false;     // ... from when the test sets gameAllocated itself
    bool gameAllocated = false;
    int failImageOnDevice = -1;   // vkCreateImage on this device fails
    VkResult presentResult = VK_SUBOPTIMAL_KHR;  // what vkQueuePresentKHR returns
    int outOfDateAcquires = 0;    // the next n acquires return OUT_OF_DATE (a minimised window)
    bool slowPresents = false;    // the presentation engine moves only in acquires and device-idle waits
    std::vector<int> hostWaitStall;  // queues that do not move in vkWaitSemaphores (a hung GPU)
    bool stallTwinAfterFailedImport = false;  // the next host wait after a failed import: GPU1 does not move
    bool stallTwinOnce = false;
    // images and memory: handle -> device
    std::map<uint64_t, int> images, memory;
    std::map<uint64_t, uint64_t> boundTo;  // image -> memory
    // the link's objects: buffers (handle -> device), host-pointer memory, recorded commands
    std::map<uint64_t, int> buffers;
    std::map<uint64_t, bool> hostMemory;            // memory imported from a host pointer
    std::map<int, std::vector<std::string>> cbCmds;  // command buffer -> commands recorded since its begin
    std::vector<std::string> copyLog;               // "Q<q> CB<n>: <commands>" for each submitted CB with commands
    bool noSync2 = false;             // the GPUs do not support synchronization2 (configuration per game)
    bool surfaceNoTransferDst = false;  // the surface does not allow transfer-destination swapchain images
    int failHostImportOnDevice = -1;  // vkGetMemoryHostPointerPropertiesEXT fails on this device
    uint32_t d3d12FenceMask = 0;      // bit i: GPU i reports D3D12_FENCE semaphores as exportable and importable
    const void* belowLink = nullptr;  // the device link of the "layer below" the tested layer (set per game)

    void reset() {
        log.clear();
        loaderLog.clear();
        devices.clear();
        nextKey = 1;
        nextSwapchain = 0;
        nextImage = 0;
        instance = Obj{&keys[0], 0};
        for (int i = 0; i < 2; ++i) pds[i] = Obj{&keys[0], i};  // physical devices share the instance's key
        createDeviceResult = VK_SUCCESS;
        sim = sim::Gpu{};
        rng.seed(1);
        sems.clear();
        tempImport.clear();
        lastImport.clear();
        fds.clear();
        nextFd = 1 << 24;
        fences.clear();
        pools.clear();
        poolFlags.clear();
        cmdbufs.clear();
        cbState.clear();
        cbPool.clear();
        nextHandle = 0;
        submitLog.clear();
        misuse.clear();
        failSubmitOnQueue = failImportAt = failAllocOnDevice = -1;
        failAllocArmedByTest = false;
        failSubmitSkip = 0;
        failSubmitOnce = false;
        failSubmitResult = VK_ERROR_DEVICE_LOST;
        failImageOnDevice = -1;
        presentResult = VK_SUBOPTIMAL_KHR;
        outOfDateAcquires = 0;
        slowPresents = false;
        hostWaitStall.clear();
        stallTwinAfterFailedImport = stallTwinOnce = false;
        buffers.clear();
        hostMemory.clear();
        cbCmds.clear();
        copyLog.clear();
        noSync2 = surfaceNoTransferDst = false;
        failHostImportOnDevice = -1;
        d3d12FenceMask = 0;
        gameAllocated = false;
        images.clear();
        memory.clear();
        boundTo.clear();
        imports = 0;
        acquireToken.clear();
        copyNeeds.clear();
        nextToken = 0;
        sim.onRun = [this](int, const sim::Batch& b, const std::set<uint64_t>& deps) {
            for (uint64_t c : b.cmdbufs) {
                auto it = copyNeeds.find(c);
                if (it != copyNeeds.end() && it->second && !deps.count(it->second))
                    misuse.push_back("CB" + std::to_string(c) + " writes a swapchain image without waiting (through semaphores) for its acquire");
            }
        };
    }
    // Happens-before for swapchain images: each acquire's token (per image index),
    // and per command buffer that copies into a swapchain image the token it must wait for.
    std::map<int, uint64_t> acquireToken;
    std::map<uint64_t, uint64_t> copyNeeds;
    uint64_t nextToken = 0;
    // Run the simulated GPUs until `done` or nothing can move.
    bool runUntil(const std::function<bool()>& done, bool presents = false, std::vector<int> stall = {}) {
        if (slowPresents && !presents) stall.push_back(kPresentQueue);
        return sim.runUntil(rng, done, stall);
    }
    std::string joined() const {
        std::string s;
        for (auto& l : log) s += l + "\n";
        return s;
    }
};
inline Env E;

inline void logf(std::vector<std::string>& to, const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    to.emplace_back(buf);
}

inline int pdIndex(VkPhysicalDevice p) { return reinterpret_cast<Obj*>(p)->id; }
inline Device* dev(VkDevice d) { return reinterpret_cast<Device*>(d); }
inline int qid(VkQueue q) { return reinterpret_cast<Obj*>(q)->id; }
inline int cbid(VkCommandBuffer c) { return reinterpret_cast<Obj*>(c)->id; }
template <typename H>
uint64_t hnd(H h) {
    return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(h));
}
template <typename H>
H toHandle(uint64_t v) {
    return reinterpret_cast<H>(static_cast<uintptr_t>(v));
}
inline uint64_t scid(VkSwapchainKHR s) { return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(s)); }

inline std::string listExt(uint32_t n, const char* const* names) {
    std::string s;
    for (uint32_t i = 0; i < n; ++i) s += std::string(i ? "," : "") + names[i];
    return s;
}
inline std::string listChain(const void* pNext) {
    std::string s;
    for (auto* b = static_cast<const VkBaseInStructure*>(pNext); b; b = b->pNext) {
        // The loader's own structs are for layers; drivers ignore them.
        if (b->sType == VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO ||
            b->sType == VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO)
            continue;
        s += (s.empty() ? "" : ",") + std::to_string(static_cast<int>(b->sType));
    }
    return s;
}

// ---- driver entry points ---------------------------------------------------------
#define FAKE_FN(f) reinterpret_cast<PFN_vkVoidFunction>(f)

inline VKAPI_ATTR VkResult VKAPI_CALL CreateInstance(const VkInstanceCreateInfo* ci, const VkAllocationCallbacks*,
                                                     VkInstance* out) {
    const char* engine = ci->pApplicationInfo ? ci->pApplicationInfo->pEngineName : nullptr;
    logf(E.log, "CreateInstance engine=%s", engine ? engine : "(null)");
    *out = reinterpret_cast<VkInstance>(&E.instance);
    return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL DestroyInstance(VkInstance, const VkAllocationCallbacks*) {
    logf(E.log, "DestroyInstance");
}
inline VKAPI_ATTR VkResult VKAPI_CALL EnumeratePhysicalDevices(VkInstance, uint32_t* n, VkPhysicalDevice* p) {
    uint32_t in = *n;
    VkResult r = VK_SUCCESS;
    if (!p) {
        *n = E.gpus;
    } else {
        uint32_t k = in < E.gpus ? in : E.gpus;
        for (uint32_t i = 0; i < k; ++i) p[i] = reinterpret_cast<VkPhysicalDevice>(&E.pds[i]);
        *n = k;
        r = k < E.gpus ? VK_INCOMPLETE : VK_SUCCESS;
    }
    logf(E.log, "EnumeratePhysicalDevices in=%u list=%d -> %u r=%d", p ? in : 0, p != nullptr, *n, r);
    return r;
}
inline VKAPI_ATTR VkResult VKAPI_CALL EnumeratePhysicalDeviceGroups(VkInstance, uint32_t* n,
                                                                    VkPhysicalDeviceGroupProperties* g) {
    uint32_t in = *n;
    VkResult r = VK_SUCCESS;
    if (!g) {
        *n = E.gpus;  // each GPU is its own group, as on the target PC
    } else {
        uint32_t k = in < E.gpus ? in : E.gpus;
        for (uint32_t i = 0; i < k; ++i) {
            g[i].physicalDeviceCount = 1;
            g[i].physicalDevices[0] = reinterpret_cast<VkPhysicalDevice>(&E.pds[i]);
            g[i].subsetAllocation = VK_FALSE;
        }
        *n = k;
        r = k < E.gpus ? VK_INCOMPLETE : VK_SUCCESS;
    }
    logf(E.log, "EnumeratePhysicalDeviceGroups in=%u list=%d -> %u r=%d", g ? in : 0, g != nullptr, *n, r);
    return r;
}
inline VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceProperties(VkPhysicalDevice p, VkPhysicalDeviceProperties* out) {
    logf(E.log, "GetPhysicalDeviceProperties P%d", pdIndex(p));
    *out = {};
    out->apiVersion = VK_API_VERSION_1_3;
    out->vendorID = E.vendor;
    out->deviceID = E.deviceID[pdIndex(p)];
    out->deviceType = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    std::snprintf(out->deviceName, sizeof out->deviceName, "fake GPU %d", pdIndex(p));
}
inline VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice p, uint32_t* n,
                                                                         VkQueueFamilyProperties* out) {
    logf(E.log, "GetPhysicalDeviceQueueFamilyProperties P%d list=%d", pdIndex(p), out != nullptr);
    if (!out) {
        *n = 2;
        return;
    }
    uint32_t k = *n < 2 ? *n : 2;
    for (uint32_t i = 0; i < k; ++i) {
        out[i] = {};
        out[i].queueFlags = i == 0 ? (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT) : VK_QUEUE_TRANSFER_BIT;
        out[i].queueCount = E.familyCount[i];
        out[i].timestampValidBits = 64;
        out[i].minImageTransferGranularity = {1, 1, 1};
    }
    *n = k;
}
inline VKAPI_ATTR VkResult VKAPI_CALL EnumerateDeviceExtensionProperties(VkPhysicalDevice p, const char*, uint32_t* n,
                                                                         VkExtensionProperties* out) {
    const auto& ext = E.ext[pdIndex(p)];
    uint32_t total = static_cast<uint32_t>(ext.size()), in = *n;
    VkResult r = VK_SUCCESS;
    if (!out) {
        *n = total;
    } else {
        uint32_t k = in < total ? in : total;
        for (uint32_t i = 0; i < k; ++i) {
            out[i] = {};
            std::snprintf(out[i].extensionName, sizeof out[i].extensionName, "%s", ext[i].c_str());
            out[i].specVersion = 1;
        }
        *n = k;
        r = k < total ? VK_INCOMPLETE : VK_SUCCESS;
    }
    logf(E.log, "EnumerateDeviceExtensionProperties P%d list=%d -> %u r=%d", pdIndex(p), out != nullptr, *n, r);
    return r;
}
inline VKAPI_ATTR VkResult VKAPI_CALL CreateDevice(VkPhysicalDevice p, const VkDeviceCreateInfo* ci,
                                                   const VkAllocationCallbacks*, VkDevice* out) {
    std::string queues;
    for (uint32_t i = 0; i < ci->queueCreateInfoCount; ++i)
        queues += (i ? "," : "") + std::to_string(ci->pQueueCreateInfos[i].queueFamilyIndex) + ":" +
                  std::to_string(ci->pQueueCreateInfos[i].queueCount);
    // A layer below the tested one: the chain must point at its link, which it
    // then advances (as every layer does before calling down).
    for (auto* b = static_cast<const VkBaseInStructure*>(ci->pNext); b; b = b->pNext) {
        if (b->sType != VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO) continue;
        auto* link = const_cast<VkLayerDeviceCreateInfo*>(reinterpret_cast<const VkLayerDeviceCreateInfo*>(b));
        if (link->function != VK_LAYER_LINK_INFO) continue;
        if (link->u.pLayerInfo != E.belowLink || !link->u.pLayerInfo) {
            logf(E.log, "CreateDevice P%d chain not at the layer below -> r=%d", pdIndex(p),
                 VK_ERROR_INITIALIZATION_FAILED);
            return VK_ERROR_INITIALIZATION_FAILED;
        }
        link->u.pLayerInfo = link->u.pLayerInfo->pNext;
    }
    VkResult fail = E.createDeviceResult != VK_SUCCESS ? E.createDeviceResult
                    : E.failCreateOnPd == pdIndex(p)    ? VK_ERROR_INITIALIZATION_FAILED
                                                        : VK_SUCCESS;
    if (fail != VK_SUCCESS) {
        logf(E.log, "CreateDevice P%d ext=[%s] queues=[%s] chain=[%s] -> r=%d", pdIndex(p),
             listExt(ci->enabledExtensionCount, ci->ppEnabledExtensionNames).c_str(), queues.c_str(),
             listChain(ci->pNext).c_str(), fail);
        return fail;
    }
    // Unsupported extension: what a driver does.
    for (uint32_t i = 0; i < ci->enabledExtensionCount; ++i) {
        bool ok = false;
        for (auto& e : E.ext[pdIndex(p)]) ok |= e == ci->ppEnabledExtensionNames[i];
        if (E.refuseExt[pdIndex(p)] == ci->ppEnabledExtensionNames[i]) ok = false;
        if (!ok) {
            logf(E.log, "CreateDevice P%d unsupported %s -> r=%d", pdIndex(p), ci->ppEnabledExtensionNames[i],
                 VK_ERROR_EXTENSION_NOT_PRESENT);
            return VK_ERROR_EXTENSION_NOT_PRESENT;
        }
    }
    auto d = std::make_unique<Device>();
    int id = static_cast<int>(E.devices.size());
    // The loader's terminator sets the device's dispatch pointer before any
    // layer sees the handle; queues keep the driver's magic until then.
    d->obj = Obj{&E.keys[E.nextKey++], id};
    d->pd = pdIndex(p);
    for (uint32_t i = 0; i < ci->enabledExtensionCount; ++i) d->ext.emplace_back(ci->ppEnabledExtensionNames[i]);
    for (auto* b = static_cast<const VkBaseInStructure*>(ci->pNext); b; b = b->pNext) {
        if (b->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES)
            d->sync2 |= reinterpret_cast<const VkPhysicalDeviceSynchronization2Features*>(b)->synchronization2 != 0;
        if (b->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES)
            d->sync2 |= reinterpret_cast<const VkPhysicalDeviceVulkan13Features*>(b)->synchronization2 != 0;
    }
    if (d->sync2 && E.noSync2) E.misuse.push_back("synchronization2 enabled on a GPU without it");
    for (int qf = 0; qf < 2; ++qf) d->queues[qf] = Obj{kIcdMagic, id * 10 + qf};
    for (uint32_t i = 0; i < ci->queueCreateInfoCount; ++i) {
        uint32_t f = ci->pQueueCreateInfos[i].queueFamilyIndex & 1;
        if (d->queueCount[f]) E.misuse.push_back("queue family listed twice in vkCreateDevice");
        d->queueCount[f] = ci->pQueueCreateInfos[i].queueCount;
        if (d->queueCount[f] > E.familyCount[f]) E.misuse.push_back("more queues than the family has");
        if (!ci->pQueueCreateInfos[i].pQueuePriorities) E.misuse.push_back("queue create info without priorities");
    }
    logf(E.log, "CreateDevice P%d ext=[%s] queues=[%s] chain=[%s] -> D%d", pdIndex(p),
         listExt(ci->enabledExtensionCount, ci->ppEnabledExtensionNames).c_str(), queues.c_str(),
         listChain(ci->pNext).c_str(), id);
    *out = reinterpret_cast<VkDevice>(d.get());
    E.devices.push_back(std::move(d));
    return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL DestroyDevice(VkDevice d, const VkAllocationCallbacks*) {
    logf(E.log, "DestroyDevice D%d", dev(d)->obj.id);
}
inline VKAPI_ATTR void VKAPI_CALL GetDeviceQueue(VkDevice d, uint32_t family, uint32_t index, VkQueue* q) {
    Device* x = dev(d);
    family &= 1;
    if (index >= x->queueCount[family]) E.misuse.push_back("GetDeviceQueue beyond the created queues");
    Obj* o = &x->queues[family];
    if (index > 0) {
        auto& slot = x->more[{family, index}];
        if (!slot) slot = std::make_unique<Obj>(Obj{kIcdMagic, queueId(x->obj.id, family, index)});
        o = slot.get();
    }
    *q = reinterpret_cast<VkQueue>(o);
    E.sim.queueDevice(o->id, x->obj.id);
    bool known = false;
    for (int s : x->simQueues) known |= s == o->id;
    if (!known) x->simQueues.push_back(o->id);
    logf(E.log, "GetDeviceQueue D%d %u %u -> Q%d", x->obj.id, family, index, qid(*q));
}

// ---- semaphores, fences, command buffers on the simulated GPUs --------------------
inline uint64_t takeImport(uint64_t s) {  // a wait uses a temporary import once
    auto it = E.tempImport.find(s);
    if (it == E.tempImport.end()) return s;
    uint64_t h = it->second;
    E.tempImport.erase(it);
    return h;
}
inline std::string semName(uint64_t s) {
    auto it = E.sems.find(s);
    return it == E.sems.end() ? "s?" : "s" + std::to_string(s & 0xFFFF);
}
inline std::string listOps(const std::vector<sim::SemOp>& ops) {
    std::string s;
    for (auto& o : ops) s += (s.empty() ? "" : ",") + semName(o.sem) + (o.value ? "=" + std::to_string(o.value) : "");
    return s;
}
inline void checkCmdbufs(const std::vector<uint64_t>& cbs, int device) {
    for (uint64_t c : cbs) {
        if (E.cbState[static_cast<int>(c)] != 2) E.misuse.push_back("submit of CB" + std::to_string(c) + " not executable");
        auto p = E.cbPool.find(static_cast<int>(c));
        if (p != E.cbPool.end() && E.pools[p->second] != device)
            E.misuse.push_back("CB" + std::to_string(c) + " submitted to another device's queue");
    }
}
inline void submitToSim(VkQueue q, std::vector<sim::Batch> batches, VkFence f) {
    int device = E.sim.deviceOf(0);  // unused default
    (void)device;
    int qd = 0;
    for (auto& d : E.devices)
        for (int s : d->simQueues)
            if (s == qid(q)) qd = d->obj.id;
    for (auto& b : batches) {
        checkCmdbufs(b.cmdbufs, qd);
        std::string cbs;
        for (uint64_t c : b.cmdbufs) cbs += (cbs.empty() ? "" : ",") + std::string("CB") + std::to_string(c);
        logf(E.submitLog, "Q%d cb=[%s] wait=[%s] signal=[%s]", qid(q), cbs.c_str(), listOps(b.waits).c_str(),
             listOps(b.signals).c_str());
        for (uint64_t c : b.cmdbufs) {
            auto& cmds = E.cbCmds[static_cast<int>(c)];
            for (auto& x : cmds) {  // a copy into a swapchain image: after this image's acquire
                const size_t at = x.find("copyBufferToImage buffer");
                const size_t sw = x.find("-> swap");
                if (at == 0 && sw != std::string::npos) E.copyNeeds[c] = E.acquireToken[std::atoi(x.c_str() + sw + 7)];
            }
            if (cmds.empty()) continue;
            std::string all;
            for (auto& x : cmds) all += (all.empty() ? "" : "; ") + x;
            logf(E.copyLog, "Q%d CB%d: %s", qid(q), static_cast<int>(c), all.c_str());
        }
        for (auto& w : b.waits) w.sem = takeImport(w.sem);
        b.tag = b.cmdbufs.empty() ? -1 : static_cast<int>(b.cmdbufs[0]);  // the test finds the batch by its first CB
    }
    if (f != VK_NULL_HANDLE) logf(E.submitLog, "Q%d fence", qid(q));
    E.sim.submit(qid(q), batches, f != VK_NULL_HANDLE ? hnd(f) : 0);
}
inline VKAPI_ATTR VkResult VKAPI_CALL QueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo* si, VkFence f) {
    logf(E.log, "QueueSubmit Q%d n=%u fence=%d", qid(q), n, f != VK_NULL_HANDLE);
    if (qid(q) == E.failSubmitOnQueue && E.failSubmitSkip-- <= 0) {
        if (E.failSubmitOnce) E.failSubmitOnQueue = -1;
        return E.failSubmitResult;
    }
    // a layer below finds its state through the dispatch pointer: one the loader never set is a crash there
    if (reinterpret_cast<Obj*>(q)->key == kIcdMagic) E.misuse.push_back("submit on a queue without a dispatch pointer");
    std::vector<sim::Batch> batches;
    for (uint32_t i = 0; i < n; ++i) {
        const VkTimelineSemaphoreSubmitInfo* tl = nullptr;
        for (auto* p = static_cast<const VkBaseInStructure*>(si[i].pNext); p; p = p->pNext) {
            if (p->sType == VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO)
                tl = reinterpret_cast<const VkTimelineSemaphoreSubmitInfo*>(p);
            else
                E.misuse.push_back("submit pNext sType " + std::to_string(p->sType));
        }
        sim::Batch b;
        for (uint32_t k = 0; k < si[i].commandBufferCount; ++k) b.cmdbufs.push_back(cbid(si[i].pCommandBuffers[k]));
        for (uint32_t k = 0; k < si[i].waitSemaphoreCount; ++k) {
            uint64_t v = tl && tl->waitSemaphoreValueCount ? tl->pWaitSemaphoreValues[k] : 0;
            if (!si[i].pWaitDstStageMask || si[i].pWaitDstStageMask[k] == 0) E.misuse.push_back("wait with no stage");
            b.waits.push_back({hnd(si[i].pWaitSemaphores[k]), v, si[i].pWaitDstStageMask ? si[i].pWaitDstStageMask[k] : 0});
        }
        for (uint32_t k = 0; k < si[i].signalSemaphoreCount; ++k) {
            uint64_t v = tl && tl->signalSemaphoreValueCount ? tl->pSignalSemaphoreValues[k] : 0;
            b.signals.push_back({hnd(si[i].pSignalSemaphores[k]), v, 0});
        }
        for (auto& op : b.waits)
            if (E.sems.count(op.sem) && E.sems[op.sem].timeline && (!tl || !tl->waitSemaphoreValueCount))
                E.misuse.push_back("timeline wait without a value");
        batches.push_back(b);
    }
    submitToSim(q, batches, f);
    return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL QueueSubmit2(VkQueue q, uint32_t n, const VkSubmitInfo2* si, VkFence f) {
    logf(E.log, "QueueSubmit2 Q%d n=%u fence=%d", qid(q), n, f != VK_NULL_HANDLE);
    if (qid(q) == E.failSubmitOnQueue && E.failSubmitSkip-- <= 0) {
        if (E.failSubmitOnce) E.failSubmitOnQueue = -1;
        return E.failSubmitResult;
    }
    std::vector<sim::Batch> batches;
    for (uint32_t i = 0; i < n; ++i) {
        sim::Batch b;
        for (uint32_t k = 0; k < si[i].commandBufferInfoCount; ++k)
            b.cmdbufs.push_back(cbid(si[i].pCommandBufferInfos[k].commandBuffer));
        for (uint32_t k = 0; k < si[i].waitSemaphoreInfoCount; ++k)
            b.waits.push_back({hnd(si[i].pWaitSemaphoreInfos[k].semaphore), si[i].pWaitSemaphoreInfos[k].value,
                               si[i].pWaitSemaphoreInfos[k].stageMask});
        for (uint32_t k = 0; k < si[i].signalSemaphoreInfoCount; ++k)
            b.signals.push_back({hnd(si[i].pSignalSemaphoreInfos[k].semaphore), si[i].pSignalSemaphoreInfos[k].value, 0});
        batches.push_back(b);
    }
    submitToSim(q, batches, f);
    return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL CreateSemaphore(VkDevice d, const VkSemaphoreCreateInfo* ci,
                                                      const VkAllocationCallbacks*, VkSemaphore* out) {
    Env::Sem s;
    s.device = dev(d)->obj.id;
    uint64_t initial = 0;
    for (auto* p = static_cast<const VkBaseInStructure*>(ci->pNext); p; p = p->pNext) {
        if (p->sType == VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO) {
            auto* t = reinterpret_cast<const VkSemaphoreTypeCreateInfo*>(p);
            s.timeline = t->semaphoreType == VK_SEMAPHORE_TYPE_TIMELINE;
            initial = t->initialValue;
        } else if (p->sType == VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO) {
            auto* x = reinterpret_cast<const VkExportSemaphoreCreateInfo*>(p);
            s.syncFdExport = (x->handleTypes & VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT) != 0;
        }
    }
    uint64_t h = 0x5E00000 + ++E.nextHandle;
    E.sems[h] = s;
    E.sim.semaphore(h, s.timeline, initial, s.device);
    *out = toHandle<VkSemaphore>(h);
    logf(E.log, "CreateSemaphore D%d timeline=%d export=%d -> %s", s.device, s.timeline, s.syncFdExport,
         semName(h).c_str());
    return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL DestroySemaphore(VkDevice d, VkSemaphore s, const VkAllocationCallbacks*) {
    if (s == VK_NULL_HANDLE) return;
    if (!E.sim.waitsDone(hnd(s))) E.misuse.push_back("destroy of a semaphore still waited");
    logf(E.log, "DestroySemaphore D%d %s", dev(d)->obj.id, semName(hnd(s)).c_str());
    E.sems.erase(hnd(s));
}
inline VKAPI_ATTR VkResult VKAPI_CALL GetSemaphoreFdKHR(VkDevice, const VkSemaphoreGetFdInfoKHR* info, int* fd) {
    uint64_t s = hnd(info->semaphore);
    if (info->handleType != VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT || !E.sems[s].syncFdExport)
        E.misuse.push_back("sync_fd export of a semaphore not made for it");
    *fd = E.nextFd++;
    E.fds[*fd] = E.sim.exportSyncFd(s);
    logf(E.log, "GetSemaphoreFdKHR %s -> fd", semName(s).c_str());
    return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL ImportSemaphoreFdKHR(VkDevice, const VkImportSemaphoreFdInfoKHR* info) {
    uint64_t s = hnd(info->semaphore);
    if (E.imports++ == E.failImportAt) {
        E.stallTwinOnce = E.stallTwinAfterFailedImport;
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;  // the caller keeps the fd
    }
    auto it = E.fds.find(info->fd);
    if (it == E.fds.end()) {
        E.misuse.push_back("import of an unknown fd");
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    }
    if (info->handleType != VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT ||
        !(info->flags & VK_SEMAPHORE_IMPORT_TEMPORARY_BIT) || E.sems[s].timeline)
        E.misuse.push_back("sync_fd import must be temporary, into a binary semaphore");
    auto last = E.lastImport.find(s);
    if (last != E.lastImport.end() && !E.sim.waitsDone(last->second))
        E.misuse.push_back("import into " + semName(s) + " while its last import is still waited");
    if (E.tempImport.count(s)) E.misuse.push_back("import into " + semName(s) + " whose last import was never waited");
    E.tempImport[s] = it->second;
    E.lastImport[s] = it->second;
    E.fds.erase(it);  // the import takes the fd
    logf(E.log, "ImportSemaphoreFdKHR %s", semName(s).c_str());
    return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL GetSemaphoreCounterValue(VkDevice, VkSemaphore s, uint64_t* v) {
    *v = E.sim.value(hnd(s));
    return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL WaitSemaphores(VkDevice, const VkSemaphoreWaitInfo* info, uint64_t) {
    bool any = info->flags & VK_SEMAPHORE_WAIT_ANY_BIT;
    std::vector<int> stall = E.hostWaitStall;
    if (E.stallTwinOnce) stall.push_back(10);
    E.stallTwinOnce = false;
    bool ok = E.runUntil([&] {
        uint32_t n = 0;
        for (uint32_t i = 0; i < info->semaphoreCount; ++i) n += E.sim.value(hnd(info->pSemaphores[i])) >= info->pValues[i];
        return any ? n > 0 : n == info->semaphoreCount;
    }, false, stall);
    return ok ? VK_SUCCESS : VK_TIMEOUT;
}
inline VKAPI_ATTR VkResult VKAPI_CALL SignalSemaphore(VkDevice, const VkSemaphoreSignalInfo* info) {
    E.sim.externalSignal(hnd(info->semaphore), info->value);
    return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL CreateFence(VkDevice d, const VkFenceCreateInfo* ci, const VkAllocationCallbacks*,
                                                  VkFence* out) {
    uint64_t h = 0xFE00000 + ++E.nextHandle;
    E.fences[h] = dev(d)->obj.id;
    E.sim.fence(h, (ci->flags & VK_FENCE_CREATE_SIGNALED_BIT) != 0);
    *out = toHandle<VkFence>(h);
    logf(E.log, "CreateFence D%d", dev(d)->obj.id);
    return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL DestroyFence(VkDevice d, VkFence f, const VkAllocationCallbacks*) {
    if (f == VK_NULL_HANDLE) return;
    logf(E.log, "DestroyFence D%d", dev(d)->obj.id);
    E.fences.erase(hnd(f));
}
inline VKAPI_ATTR VkResult VKAPI_CALL WaitForFences(VkDevice, uint32_t n, const VkFence* f, VkBool32 all, uint64_t) {
    bool ok = E.runUntil([&] {
        uint32_t k = 0;
        for (uint32_t i = 0; i < n; ++i) k += E.sim.fenceSignaled(hnd(f[i]));
        return all ? k == n : k > 0;
    });
    return ok ? VK_SUCCESS : VK_TIMEOUT;
}
inline VKAPI_ATTR VkResult VKAPI_CALL ResetFences(VkDevice, uint32_t n, const VkFence* f) {
    for (uint32_t i = 0; i < n; ++i) E.sim.resetFence(hnd(f[i]));
    return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL GetFenceStatus(VkDevice, VkFence f) {
    return E.sim.fenceSignaled(hnd(f)) ? VK_SUCCESS : VK_NOT_READY;
}
inline VKAPI_ATTR VkResult VKAPI_CALL QueueWaitIdle(VkQueue q) {
    int id = qid(q);
    logf(E.log, "QueueWaitIdle Q%d", id);
    return E.runUntil([&] { return E.sim.pending(id) == 0; }) ? VK_SUCCESS : VK_TIMEOUT;
}
inline VKAPI_ATTR VkResult VKAPI_CALL DeviceWaitIdle(VkDevice d) {
    Device* x = dev(d);
    logf(E.log, "DeviceWaitIdle D%d", x->obj.id);
    return E.runUntil([&] {  // the presentation engine's waits count as the device's work here
        for (int s : x->simQueues)
            if (E.sim.pending(s)) return false;
        return E.sim.pending(kPresentQueue) == 0;
    }, true) ? VK_SUCCESS : VK_TIMEOUT;
}
inline VKAPI_ATTR VkResult VKAPI_CALL CreateCommandPool(VkDevice d, const VkCommandPoolCreateInfo* ci,
                                                        const VkAllocationCallbacks*, VkCommandPool* out) {
    uint64_t h = 0xC000000 + ++E.nextHandle;
    E.pools[h] = dev(d)->obj.id;
    E.poolFlags[h] = ci->flags;
    *out = toHandle<VkCommandPool>(h);
    logf(E.log, "CreateCommandPool D%d family=%u", dev(d)->obj.id, ci->queueFamilyIndex);
    return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL DestroyCommandPool(VkDevice d, VkCommandPool p, const VkAllocationCallbacks*) {
    if (p == VK_NULL_HANDLE) return;
    const std::set<uint64_t> pending = E.sim.pendingCmdbufs();
    for (auto& [c, pool] : E.cbPool)
        if (pool == hnd(p) && pending.count(uint64_t(c))) E.misuse.push_back("destroy of a command pool with a pending CB" + std::to_string(c));
    for (auto& [c, pool] : E.cbPool)
        if (pool == hnd(p)) E.cbState[c] = -1;
    logf(E.log, "DestroyCommandPool D%d", dev(d)->obj.id);
    E.pools.erase(hnd(p));
}
inline VKAPI_ATTR VkResult VKAPI_CALL ResetCommandPool(VkDevice, VkCommandPool p, VkCommandPoolResetFlags) {
    for (auto& [c, pool] : E.cbPool)
        if (pool == hnd(p) && E.cbState[c] >= 0) E.cbState[c] = 0;
    return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL AllocateCommandBuffers(VkDevice d, const VkCommandBufferAllocateInfo* ai,
                                                             VkCommandBuffer* out) {
    // (only once the game allocates: the link's own command buffers come first)
    if (dev(d)->obj.id == 0 && !E.failAllocArmedByTest) E.gameAllocated = true;
    if (dev(d)->obj.id == E.failAllocOnDevice && E.gameAllocated) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    std::string ids;
    for (uint32_t i = 0; i < ai->commandBufferCount; ++i) {
        int id = static_cast<int>(E.cmdbufs.size()) + 1;
        E.cmdbufs.push_back(std::make_unique<Obj>(Obj{kIcdMagic, id}));
        E.cbState[id] = 0;
        E.cbPool[id] = hnd(ai->commandPool);
        out[i] = reinterpret_cast<VkCommandBuffer>(E.cmdbufs.back().get());
        ids += (i ? "," : "") + std::string("CB") + std::to_string(id);
    }
    logf(E.log, "AllocateCommandBuffers D%d -> %s", dev(d)->obj.id, ids.c_str());
    return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL FreeCommandBuffers(VkDevice, VkCommandPool, uint32_t n, const VkCommandBuffer* c) {
    for (uint32_t i = 0; i < n; ++i)
        if (c[i]) E.cbState[cbid(c[i])] = -1;
}
inline VKAPI_ATTR VkResult VKAPI_CALL BeginCommandBuffer(VkCommandBuffer c, const VkCommandBufferBeginInfo*) {
    if (reinterpret_cast<Obj*>(c)->key == kIcdMagic) E.misuse.push_back("command buffer without a dispatch pointer");
    int& st = E.cbState[cbid(c)];
    bool canReset = E.poolFlags[E.cbPool[cbid(c)]] & VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    if (st < 0 || st == 1 || (st != 0 && !canReset)) E.misuse.push_back("begin of CB" + std::to_string(cbid(c)) + " in state " + std::to_string(st));
    st = 1;
    E.cbCmds[cbid(c)].clear();
    return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL EndCommandBuffer(VkCommandBuffer c) {
    int& st = E.cbState[cbid(c)];
    if (st != 1) E.misuse.push_back("end of CB" + std::to_string(cbid(c)) + " not recording");
    st = 2;
    return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL ResetCommandBuffer(VkCommandBuffer c, VkCommandBufferResetFlags) {
    int& st = E.cbState[cbid(c)];
    if (st < 0) E.misuse.push_back("reset of a freed CB");
    if (st >= 0 && !(E.poolFlags[E.cbPool[cbid(c)]] & VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT))
        E.misuse.push_back("reset of CB" + std::to_string(cbid(c)) + " from a pool without the reset flag");
    st = 0;
    E.cbCmds[cbid(c)].clear();
    return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL CreateImage(VkDevice d, const VkImageCreateInfo* ci, const VkAllocationCallbacks*,
                                                   VkImage* out) {
    if (dev(d)->obj.id == E.failImageOnDevice) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    uint64_t h = 0x1300000 + ++E.nextHandle;
    E.images[h] = dev(d)->obj.id;
    *out = toHandle<VkImage>(h);
    logf(E.log, "CreateImage D%d %ux%u format=%d usage=0x%x", dev(d)->obj.id, ci->extent.width, ci->extent.height,
         ci->format, ci->usage);
    return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL DestroyImage(VkDevice d, VkImage i, const VkAllocationCallbacks*) {
    if (!i) return;
    if (!E.images.count(hnd(i))) E.misuse.push_back("destroy of an unknown image");
    E.images.erase(hnd(i));
    logf(E.log, "DestroyImage D%d", dev(d)->obj.id);
}
inline VKAPI_ATTR void VKAPI_CALL GetImageMemoryRequirements(VkDevice, VkImage, VkMemoryRequirements* r) {
    *r = {};
    r->size = 1 << 20;
    r->alignment = 256;
    r->memoryTypeBits = 0x3;  // type 0 host-visible only, type 1 device-local
}
inline VKAPI_ATTR VkResult VKAPI_CALL AllocateMemory(VkDevice d, const VkMemoryAllocateInfo* ai,
                                                     const VkAllocationCallbacks*, VkDeviceMemory* out) {
    bool host = false;
    for (auto* b = static_cast<const VkBaseInStructure*>(ai->pNext); b; b = b->pNext)
        if (b->sType == VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT) {
            auto* hp = reinterpret_cast<const VkImportMemoryHostPointerInfoEXT*>(b);
            host = true;
            if (!hp->pHostPointer || (reinterpret_cast<uintptr_t>(hp->pHostPointer) & 4095) || (ai->allocationSize & 4095))
                E.misuse.push_back("host pointer import not page aligned");
        }
    if (host ? ai->memoryTypeIndex != 2 : ai->memoryTypeIndex != 1)
        E.misuse.push_back(host ? "host pointer import into a type that cannot take it" : "image memory not device-local");
    uint64_t h = 0x3E00000 + ++E.nextHandle;
    E.memory[h] = dev(d)->obj.id;
    E.hostMemory[h] = host;
    *out = toHandle<VkDeviceMemory>(h);
    logf(E.log, host ? "AllocateMemory D%d type=%u host" : "AllocateMemory D%d type=%u", dev(d)->obj.id,
         ai->memoryTypeIndex);
    return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL FreeMemory(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks*) {
    if (!m) return;
    for (auto& [obj, mem] : E.boundTo)
        if (mem == hnd(m) && (E.images.count(obj) || E.buffers.count(obj)))
            E.misuse.push_back("memory freed before its image or buffer");
    E.memory.erase(hnd(m));
    logf(E.log, "FreeMemory D%d", dev(d)->obj.id);
}
inline VKAPI_ATTR VkResult VKAPI_CALL BindImageMemory(VkDevice d, VkImage i, VkDeviceMemory m, VkDeviceSize) {
    if (E.images[hnd(i)] != dev(d)->obj.id || E.memory[hnd(m)] != dev(d)->obj.id)
        E.misuse.push_back("image or memory of another device");
    E.boundTo[hnd(i)] = hnd(m);
    return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceMemoryProperties(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* p) {
    *p = {};
    p->memoryTypeCount = 3;
    p->memoryTypes[2].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                      VK_MEMORY_PROPERTY_HOST_CACHED_BIT;  // host pointer imports
    p->memoryTypes[2].heapIndex = 1;
    p->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    p->memoryTypes[0].heapIndex = 1;
    p->memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    p->memoryTypes[1].heapIndex = 0;
    p->memoryHeapCount = 2;
    p->memoryHeaps[0].size = 16ull << 30;
    p->memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
    p->memoryHeaps[1].size = 32ull << 30;
}
inline VKAPI_ATTR VkResult VKAPI_CALL CreateSwapchainKHR(VkDevice d, const VkSwapchainCreateInfoKHR* ci,
                                                         const VkAllocationCallbacks*, VkSwapchainKHR* sc) {
    *sc = reinterpret_cast<VkSwapchainKHR>(uintptr_t(0x5C00 + ++E.nextSwapchain));
    logf(E.log, "CreateSwapchainKHR D%d %ux%u usage=0x%x -> S%llu", dev(d)->obj.id, ci->imageExtent.width,
         ci->imageExtent.height, ci->imageUsage, (unsigned long long)E.nextSwapchain);
    if ((ci->imageUsage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) && E.surfaceNoTransferDst)
        E.misuse.push_back("swapchain usage the surface does not allow");
    return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL DestroySwapchainKHR(VkDevice d, VkSwapchainKHR sc, const VkAllocationCallbacks*) {
    // the presentation engine retires the swapchain's presents (as a driver does before it frees the images)
    while (E.sim.step(kPresentQueue)) {
    }
    if (E.sim.pending(kPresentQueue)) E.misuse.push_back("swapchain destroyed with presents whose waits are not met");
    logf(E.log, "DestroySwapchainKHR D%d S%llu", dev(d)->obj.id, (unsigned long long)(scid(sc) - 0x5C00));
}
inline VKAPI_ATTR VkResult VKAPI_CALL GetSwapchainImagesKHR(VkDevice d, VkSwapchainKHR sc, uint32_t* n, VkImage* imgs) {
    uint32_t in = *n;
    VkResult r = VK_SUCCESS;
    if (!imgs) {
        *n = 3;
    } else {
        uint32_t k = in < 3 ? in : 3;
        for (uint32_t i = 0; i < k; ++i) imgs[i] = reinterpret_cast<VkImage>(uintptr_t(0x1A00 + i));
        *n = k;
        r = k < 3 ? VK_INCOMPLETE : VK_SUCCESS;
    }
    logf(E.log, "GetSwapchainImagesKHR D%d S%llu list=%d -> %u", dev(d)->obj.id,
         (unsigned long long)(scid(sc) - 0x5C00), imgs != nullptr, *n);
    return r;
}
inline VKAPI_ATTR VkResult VKAPI_CALL AcquireNextImageKHR(VkDevice d, VkSwapchainKHR sc, uint64_t, VkSemaphore sem,
                                                          VkFence fence, uint32_t* idx) {
    // the image comes back once its last present ran (3 images)
    if (E.outOfDateAcquires > 0) {
        E.outOfDateAcquires--;
        logf(E.log, "AcquireNextImageKHR D%d S%llu -> OUT_OF_DATE", dev(d)->obj.id, (unsigned long long)(scid(sc) - 0x5C00));
        return VK_ERROR_OUT_OF_DATE_KHR;
    }
    if (!E.runUntil([] { return E.sim.pending(kPresentQueue) < 3; }, true)) E.misuse.push_back("acquire: presents stuck");
    *idx = E.nextImage++ % 3;
    const uint64_t token = (1ull << 48) + ++E.nextToken;
    E.acquireToken[int(*idx)] = sem != VK_NULL_HANDLE ? token : 0;  // a fence-only acquire: free on the host
    if (sem != VK_NULL_HANDLE) E.sim.externalSignal(hnd(sem), 1, token);
    if (fence != VK_NULL_HANDLE) E.sim.fence(hnd(fence), true);
    logf(E.log, "AcquireNextImageKHR D%d S%llu -> %u", dev(d)->obj.id, (unsigned long long)(scid(sc) - 0x5C00), *idx);
    return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL QueuePresentKHR(VkQueue q, const VkPresentInfoKHR* pi) {
    sim::Batch pb;
    for (uint32_t i = 0; i < pi->waitSemaphoreCount; ++i) pb.waits.push_back({takeImport(hnd(pi->pWaitSemaphores[i])), 0, 0});
    logf(E.submitLog, "present Q%d wait=[%s]", qid(q), listOps(pb.waits).c_str());
    E.sim.submit(kPresentQueue, {pb});
    std::string s;
    for (uint32_t i = 0; i < pi->swapchainCount; ++i)
        s += "S" + std::to_string(scid(pi->pSwapchains[i]) - 0x5C00) + ":" + std::to_string(pi->pImageIndices[i]);
    logf(E.log, "QueuePresentKHR Q%d %s", qid(q), s.c_str());
    return E.presentResult;
}

// ---- the link's commands (core/link FrameLink): recorded, never run ------------------
inline std::string imgName(uint64_t i) {
    if (i >= 0x1A00 && i < 0x1A10) return "swap" + std::to_string(i - 0x1A00);
    return E.images.count(i) ? "twin" + std::to_string(i & 0xFFFF) : "img?";
}
inline void record(VkCommandBuffer c, const std::string& cmd) {
    if (E.cbState[cbid(c)] != 1) E.misuse.push_back(cmd + " recorded outside begin/end");
    E.cbCmds[cbid(c)].push_back(cmd);
}
inline Device* deviceOfCb(VkCommandBuffer c) {
    int pd = E.pools.count(E.cbPool[cbid(c)]) ? E.pools[E.cbPool[cbid(c)]] : -1;
    for (auto& d : E.devices)
        if (d->obj.id == pd) return d.get();
    return nullptr;
}
inline VKAPI_ATTR void VKAPI_CALL CmdPipelineBarrier2(VkCommandBuffer c, const VkDependencyInfo* di) {
    Device* d = deviceOfCb(c);
    if (!d || !d->sync2) E.misuse.push_back("vkCmdPipelineBarrier2 on a device without synchronization2");
    std::string s = "barrier";
    for (uint32_t i = 0; i < di->imageMemoryBarrierCount; ++i) {
        const auto& b = di->pImageMemoryBarriers[i];
        s += " " + imgName(hnd(b.image)) + ":" + std::to_string(b.oldLayout) + "->" + std::to_string(b.newLayout);
    }
    if (di->memoryBarrierCount) s += " memory";
    record(c, s);
}
inline VKAPI_ATTR void VKAPI_CALL CmdCopyImageToBuffer(VkCommandBuffer c, VkImage img, VkImageLayout layout, VkBuffer buf,
                                                       uint32_t n, const VkBufferImageCopy* r) {
    char b[160];
    std::snprintf(b, sizeof b, "copyImageToBuffer %s layout=%d -> buffer off=%llu %ux%u n=%u", imgName(hnd(img)).c_str(),
                  layout, (unsigned long long)r[0].bufferOffset, r[0].imageExtent.width, r[0].imageExtent.height, n);
    if (!E.buffers.count(hnd(buf))) E.misuse.push_back("copy into an unknown buffer");
    record(c, b);
}
inline VKAPI_ATTR void VKAPI_CALL CmdCopyBufferToImage(VkCommandBuffer c, VkBuffer buf, VkImage img, VkImageLayout layout,
                                                       uint32_t n, const VkBufferImageCopy* r) {
    char b[160];
    std::snprintf(b, sizeof b, "copyBufferToImage buffer off=%llu -> %s layout=%d %ux%u n=%u",
                  (unsigned long long)r[0].bufferOffset, imgName(hnd(img)).c_str(), layout, r[0].imageExtent.width,
                  r[0].imageExtent.height, n);
    if (!E.buffers.count(hnd(buf))) E.misuse.push_back("copy from an unknown buffer");
    record(c, b);
}
inline VKAPI_ATTR void VKAPI_CALL CmdCopyBuffer(VkCommandBuffer c, VkBuffer, VkBuffer, uint32_t, const VkBufferCopy*) {
    record(c, "copyBuffer");
}
inline VKAPI_ATTR void VKAPI_CALL CmdWriteTimestamp(VkCommandBuffer c, VkPipelineStageFlagBits, VkQueryPool, uint32_t) {
    record(c, "timestamp");
}
inline VKAPI_ATTR VkResult VKAPI_CALL CreateBuffer(VkDevice d, const VkBufferCreateInfo* ci, const VkAllocationCallbacks*,
                                                   VkBuffer* out) {
    bool ext = false;
    for (auto* b = static_cast<const VkBaseInStructure*>(ci->pNext); b; b = b->pNext)
        ext |= b->sType == VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
    uint64_t h = 0xB000000 + ++E.nextHandle;
    E.buffers[h] = dev(d)->obj.id;
    *out = toHandle<VkBuffer>(h);
    logf(E.log, "CreateBuffer D%d size=%llu external=%d", dev(d)->obj.id, (unsigned long long)ci->size, ext);
    return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL DestroyBuffer(VkDevice d, VkBuffer b, const VkAllocationCallbacks*) {
    if (!b) return;
    if (!E.buffers.count(hnd(b))) E.misuse.push_back("destroy of an unknown buffer");
    E.buffers.erase(hnd(b));
    logf(E.log, "DestroyBuffer D%d", dev(d)->obj.id);
}
inline VKAPI_ATTR void VKAPI_CALL GetBufferMemoryRequirements(VkDevice, VkBuffer, VkMemoryRequirements* r) {
    *r = {};
    r->size = 1 << 20;
    r->alignment = 4096;
    r->memoryTypeBits = 0x7;
}
inline VKAPI_ATTR VkResult VKAPI_CALL BindBufferMemory(VkDevice d, VkBuffer b, VkDeviceMemory m, VkDeviceSize) {
    if (E.buffers[hnd(b)] != dev(d)->obj.id || E.memory[hnd(m)] != dev(d)->obj.id)
        E.misuse.push_back("buffer or memory of another device");
    E.boundTo[hnd(b)] = hnd(m);
    return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL GetMemoryHostPointerPropertiesEXT(VkDevice d, VkExternalMemoryHandleTypeFlagBits t,
                                                                        const void*, VkMemoryHostPointerPropertiesEXT* p) {
    if (dev(d)->obj.id == E.failHostImportOnDevice) return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    if (t != VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT) E.misuse.push_back("host pointer of another handle type");
    p->memoryTypeBits = 0x4;
    return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL CreateQueryPool(VkDevice, const VkQueryPoolCreateInfo*, const VkAllocationCallbacks*,
                                                      VkQueryPool* out) {
    *out = toHandle<VkQueryPool>(0x9000000 + ++E.nextHandle);
    return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL DestroyQueryPool(VkDevice, VkQueryPool, const VkAllocationCallbacks*) {}
inline VKAPI_ATTR void VKAPI_CALL ResetQueryPool(VkDevice, VkQueryPool, uint32_t, uint32_t) {}
inline VKAPI_ATTR VkResult VKAPI_CALL GetQueryPoolResults(VkDevice, VkQueryPool, uint32_t, uint32_t, size_t, void*,
                                                          VkDeviceSize, VkQueryResultFlags) {
    return VK_NOT_READY;
}
inline VKAPI_ATTR VkResult VKAPI_CALL CreateImageView(VkDevice, const VkImageViewCreateInfo*, const VkAllocationCallbacks*,
                                                      VkImageView* out) {
    *out = toHandle<VkImageView>(0x7000000 + ++E.nextHandle);
    return VK_SUCCESS;
}
inline VKAPI_ATTR void VKAPI_CALL DestroyImageView(VkDevice, VkImageView, const VkAllocationCallbacks*) {}
inline VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceProperties2(VkPhysicalDevice p, VkPhysicalDeviceProperties2* out) {
    GetPhysicalDeviceProperties(p, &out->properties);
    for (auto* b = static_cast<VkBaseOutStructure*>(out->pNext); b; b = b->pNext)
        if (b->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT)
            reinterpret_cast<VkPhysicalDeviceExternalMemoryHostPropertiesEXT*>(b)->minImportedHostPointerAlignment = 4096;
}
inline VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceFeatures2(VkPhysicalDevice p, VkPhysicalDeviceFeatures2* out) {
    logf(E.log, "GetPhysicalDeviceFeatures2 P%d", pdIndex(p));
    out->features = {};
    for (auto* b = static_cast<VkBaseOutStructure*>(out->pNext); b; b = b->pNext) {
        if (b->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES)
            reinterpret_cast<VkPhysicalDeviceSynchronization2Features*>(b)->synchronization2 = !E.noSync2;
        if (b->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES)
            reinterpret_cast<VkPhysicalDeviceVulkan13Features*>(b)->synchronization2 = !E.noSync2;
    }
}
inline VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceExternalSemaphoreProperties(
    VkPhysicalDevice p, const VkPhysicalDeviceExternalSemaphoreInfo* in, VkExternalSemaphoreProperties* out) {
    out->exportFromImportedHandleTypes = out->compatibleHandleTypes = out->externalSemaphoreFeatures = 0;
    if (in->handleType == VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT) {
        logf(E.log, "GetPhysicalDeviceExternalSemaphoreProperties P%d D3D12_FENCE", pdIndex(p));
        if ((E.d3d12FenceMask >> pdIndex(p)) & 1) {
            out->compatibleHandleTypes = out->exportFromImportedHandleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;
            out->externalSemaphoreFeatures =
                VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
        }
        return;
    }
    if (in->handleType == VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT) {
        out->compatibleHandleTypes = out->exportFromImportedHandleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
        out->externalSemaphoreFeatures =
            VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
    }
}
inline VKAPI_ATTR VkResult VKAPI_CALL GetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice p, VkSurfaceKHR,
                                                                             VkSurfaceCapabilitiesKHR* c) {
    logf(E.log, "GetPhysicalDeviceSurfaceCapabilitiesKHR P%d", pdIndex(p));
    *c = {};
    c->minImageCount = 2;
    c->maxImageCount = 3;
    c->currentExtent = {640, 360};
    c->maxImageArrayLayers = 1;
    c->supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                             (E.surfaceNoTransferDst ? 0 : VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    return VK_SUCCESS;
}

inline VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL Gdpa(VkDevice, const char* n) {
    struct F {
        const char* n;
        PFN_vkVoidFunction f;
    };
    static const F t[] = {
        {"vkGetDeviceProcAddr", FAKE_FN(Gdpa)},
        {"vkDestroyDevice", FAKE_FN(DestroyDevice)},
        {"vkGetDeviceQueue", FAKE_FN(GetDeviceQueue)},
        {"vkQueueSubmit", FAKE_FN(QueueSubmit)},
        {"vkQueueSubmit2", FAKE_FN(QueueSubmit2)},
        {"vkQueueSubmit2KHR", FAKE_FN(QueueSubmit2)},
        {"vkCreateSemaphore", FAKE_FN(CreateSemaphore)},
        {"vkDestroySemaphore", FAKE_FN(DestroySemaphore)},
        {"vkGetSemaphoreFdKHR", FAKE_FN(GetSemaphoreFdKHR)},
        {"vkImportSemaphoreFdKHR", FAKE_FN(ImportSemaphoreFdKHR)},
        {"vkGetSemaphoreCounterValue", FAKE_FN(GetSemaphoreCounterValue)},
        {"vkGetSemaphoreCounterValueKHR", FAKE_FN(GetSemaphoreCounterValue)},
        {"vkWaitSemaphores", FAKE_FN(WaitSemaphores)},
        {"vkWaitSemaphoresKHR", FAKE_FN(WaitSemaphores)},
        {"vkSignalSemaphore", FAKE_FN(SignalSemaphore)},
        {"vkCreateFence", FAKE_FN(CreateFence)},
        {"vkDestroyFence", FAKE_FN(DestroyFence)},
        {"vkWaitForFences", FAKE_FN(WaitForFences)},
        {"vkResetFences", FAKE_FN(ResetFences)},
        {"vkGetFenceStatus", FAKE_FN(GetFenceStatus)},
        {"vkQueueWaitIdle", FAKE_FN(QueueWaitIdle)},
        {"vkDeviceWaitIdle", FAKE_FN(DeviceWaitIdle)},
        {"vkCreateCommandPool", FAKE_FN(CreateCommandPool)},
        {"vkDestroyCommandPool", FAKE_FN(DestroyCommandPool)},
        {"vkResetCommandPool", FAKE_FN(ResetCommandPool)},
        {"vkAllocateCommandBuffers", FAKE_FN(AllocateCommandBuffers)},
        {"vkFreeCommandBuffers", FAKE_FN(FreeCommandBuffers)},
        {"vkBeginCommandBuffer", FAKE_FN(BeginCommandBuffer)},
        {"vkEndCommandBuffer", FAKE_FN(EndCommandBuffer)},
        {"vkResetCommandBuffer", FAKE_FN(ResetCommandBuffer)},
        {"vkCreateImage", FAKE_FN(CreateImage)},
        {"vkDestroyImage", FAKE_FN(DestroyImage)},
        {"vkGetImageMemoryRequirements", FAKE_FN(GetImageMemoryRequirements)},
        {"vkAllocateMemory", FAKE_FN(AllocateMemory)},
        {"vkFreeMemory", FAKE_FN(FreeMemory)},
        {"vkBindImageMemory", FAKE_FN(BindImageMemory)},
        {"vkCreateSwapchainKHR", FAKE_FN(CreateSwapchainKHR)},
        {"vkDestroySwapchainKHR", FAKE_FN(DestroySwapchainKHR)},
        {"vkGetSwapchainImagesKHR", FAKE_FN(GetSwapchainImagesKHR)},
        {"vkAcquireNextImageKHR", FAKE_FN(AcquireNextImageKHR)},
        {"vkQueuePresentKHR", FAKE_FN(QueuePresentKHR)},
        {"vkCmdPipelineBarrier2", FAKE_FN(CmdPipelineBarrier2)},
        {"vkCmdPipelineBarrier2KHR", FAKE_FN(CmdPipelineBarrier2)},
        {"vkCmdCopyImageToBuffer", FAKE_FN(CmdCopyImageToBuffer)},
        {"vkCmdCopyBufferToImage", FAKE_FN(CmdCopyBufferToImage)},
        {"vkCmdCopyBuffer", FAKE_FN(CmdCopyBuffer)},
        {"vkCmdWriteTimestamp", FAKE_FN(CmdWriteTimestamp)},
        {"vkCreateBuffer", FAKE_FN(CreateBuffer)},
        {"vkDestroyBuffer", FAKE_FN(DestroyBuffer)},
        {"vkGetBufferMemoryRequirements", FAKE_FN(GetBufferMemoryRequirements)},
        {"vkBindBufferMemory", FAKE_FN(BindBufferMemory)},
        {"vkGetMemoryHostPointerPropertiesEXT", FAKE_FN(GetMemoryHostPointerPropertiesEXT)},
        {"vkCreateQueryPool", FAKE_FN(CreateQueryPool)},
        {"vkDestroyQueryPool", FAKE_FN(DestroyQueryPool)},
        {"vkResetQueryPool", FAKE_FN(ResetQueryPool)},
        {"vkGetQueryPoolResults", FAKE_FN(GetQueryPoolResults)},
        {"vkCreateImageView", FAKE_FN(CreateImageView)},
        {"vkDestroyImageView", FAKE_FN(DestroyImageView)},
    };
    for (const F& e : t)
        if (!std::strcmp(n, e.n)) return e.f;
    return nullptr;
}
inline VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL Gipa(VkInstance inst, const char* n) {
    if (!std::strcmp(n, "vkCreateInstance")) return FAKE_FN(CreateInstance);
    if (!std::strcmp(n, "vkGetInstanceProcAddr")) return FAKE_FN(Gipa);
    if (!inst) return nullptr;
    struct F {
        const char* n;
        PFN_vkVoidFunction f;
    };
    static const F t[] = {
        {"vkDestroyInstance", FAKE_FN(DestroyInstance)},
        {"vkEnumeratePhysicalDevices", FAKE_FN(EnumeratePhysicalDevices)},
        {"vkEnumeratePhysicalDeviceGroups", FAKE_FN(EnumeratePhysicalDeviceGroups)},
        {"vkEnumeratePhysicalDeviceGroupsKHR", FAKE_FN(EnumeratePhysicalDeviceGroups)},
        {"vkGetPhysicalDeviceProperties", FAKE_FN(GetPhysicalDeviceProperties)},
        {"vkGetPhysicalDeviceQueueFamilyProperties", FAKE_FN(GetPhysicalDeviceQueueFamilyProperties)},
        {"vkGetPhysicalDeviceMemoryProperties", FAKE_FN(GetPhysicalDeviceMemoryProperties)},
        {"vkEnumerateDeviceExtensionProperties", FAKE_FN(EnumerateDeviceExtensionProperties)},
        {"vkCreateDevice", FAKE_FN(CreateDevice)},
        {"vkGetPhysicalDeviceProperties2", FAKE_FN(GetPhysicalDeviceProperties2)},
        {"vkGetPhysicalDeviceFeatures2", FAKE_FN(GetPhysicalDeviceFeatures2)},
        {"vkGetPhysicalDeviceExternalSemaphoreProperties", FAKE_FN(GetPhysicalDeviceExternalSemaphoreProperties)},
        {"vkGetPhysicalDeviceSurfaceCapabilitiesKHR", FAKE_FN(GetPhysicalDeviceSurfaceCapabilitiesKHR)},
    };
    for (const F& e : t)
        if (!std::strcmp(n, e.n)) return e.f;
    return Gdpa(VK_NULL_HANDLE, n);
}

// ---- loader callbacks -------------------------------------------------------------
struct LoaderSeen {
    PFN_vkGetInstanceProcAddr layerGipaPassed = nullptr;
};
inline LoaderSeen LS;

inline VKAPI_ATTR VkResult VKAPI_CALL SetDeviceLoaderData(VkDevice d, void* object) {
    auto* o = static_cast<Obj*>(object);
    logf(E.loaderLog, "SetDeviceLoaderData D%d obj%d", dev(d)->obj.id, o->id);
    o->key = dev(d)->obj.key;
    return VK_SUCCESS;
}
inline VKAPI_ATTR VkResult VKAPI_CALL SetInstanceLoaderData(VkInstance, void*) { return VK_SUCCESS; }
inline VKAPI_ATTR VkResult VKAPI_CALL LayerCreateDevice(VkInstance, VkPhysicalDevice pd, const VkDeviceCreateInfo* ci,
                                                        const VkAllocationCallbacks* a, VkDevice* out,
                                                        PFN_vkGetInstanceProcAddr layerGIPA,
                                                        PFN_vkGetDeviceProcAddr* nextGDPA) {
    logf(E.loaderLog, "LayerCreateDevice P%d", pdIndex(pd));
    LS.layerGipaPassed = layerGIPA;
    // The layer is the only one: the chain below it is the driver.
    VkResult r = CreateDevice(pd, ci, a, out);
    if (r == VK_SUCCESS && nextGDPA) *nextGDPA = Gdpa;
    return r;
}
inline VKAPI_ATTR void VKAPI_CALL LayerDestroyDevice(VkDevice d, const VkAllocationCallbacks* a,
                                                     PFN_vkDestroyDevice destroy) {
    logf(E.loaderLog, "LayerDestroyDevice D%d", dev(d)->obj.id);
    destroy(d, a);
}

// ---- the layer, opened like the loader does ------------------------------------------
struct Layer {
    void* lib = nullptr;
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    PFN_vkGetDeviceProcAddr gdpa = nullptr;
    PFN_o2gAfrLayerDeviceInfo deviceInfo = nullptr;
    PFN_o2gAfrLayerInstanceInfo instanceInfo = nullptr;
    PFN_o2gAfrLayerCounters counters = nullptr;
    bool open(const char* path) {
        lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (!lib) return false;
        auto negotiate = reinterpret_cast<PFN_vkNegotiateLoaderLayerInterfaceVersion>(
            dlsym(lib, "vkNegotiateLoaderLayerInterfaceVersion"));
        deviceInfo = reinterpret_cast<PFN_o2gAfrLayerDeviceInfo>(dlsym(lib, "o2gAfrLayerDeviceInfo"));
        instanceInfo = reinterpret_cast<PFN_o2gAfrLayerInstanceInfo>(dlsym(lib, "o2gAfrLayerInstanceInfo"));
        counters = reinterpret_cast<PFN_o2gAfrLayerCounters>(dlsym(lib, "o2gAfrLayerCounters"));
        VkNegotiateLayerInterface v{LAYER_NEGOTIATE_INTERFACE_STRUCT, nullptr, 2};
        if (!negotiate || negotiate(&v) != VK_SUCCESS) return false;
        gipa = v.pfnGetInstanceProcAddr;
        gdpa = v.pfnGetDeviceProcAddr;
        return deviceInfo != nullptr && instanceInfo != nullptr && counters != nullptr;
    }
};
inline Layer L;

}  // namespace fake
