// Open2GPU core/link: GPU-free unit test of the shutdown order and of what the
// link objects destroy (or deliberately do not destroy) when a GPU hangs.
// SPDX-License-Identifier: MIT
//
// The real FrameLink / KeepAlive code runs against a fake Vulkan driver given
// through ExternalDevice::getInstanceProcAddr. The binary is built with
// O2G_LINK_NO_CORE and does not link libvulkan, so it cannot reach a GPU.
#include "link/frame_link.h"
#include "link/keep_alive.h"
#include "link/teardown.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <exception>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace o2g::link;

namespace {

// ------------------------------------------------------------ fake driver --
struct Obj {
    std::string kind;
    std::string dev;  // label of the owning device
};
struct Fake {
    std::recursive_mutex mu;
    uintptr_t next = 0x100000;
    std::map<uintptr_t, Obj> live;            // created and not yet destroyed
    std::map<uintptr_t, std::string> devName; // VkDevice -> label
    std::map<uintptr_t, uint64_t> sem;        // timeline values
    std::map<uintptr_t, bool> fence;
    std::map<uintptr_t, std::string> queueDev;  // VkQueue -> device label
    std::set<std::string> hung, lost;         // device labels
    std::vector<std::string> log;             // Destroy<kind>@<dev>, DeviceWaitIdle@<dev>, QueueWaitIdle@<dev>
    std::vector<std::string> errors;
    int submits = 0;
    // submits whose timeline waits are not met yet; per queue in order (a blocked one blocks later ones)
    struct Pending {
        uintptr_t queue;
        std::vector<std::pair<uintptr_t, uint64_t>> waits, signals;
        uintptr_t fence;
    };
    std::vector<Pending> pending;
    bool noSignalSemaphore = false;  // the driver does not offer vkSignalSemaphore
} F;
using Lock = std::lock_guard<std::recursive_mutex>;

const uintptr_t kPhys0 = 0xA000, kPhys1 = 0xA100, kInst = 0xB000;
const uintptr_t kDev0 = 0xD000, kDev1 = 0xD100;

template <class H> uintptr_t U(H h) { return reinterpret_cast<uintptr_t>(h); }
std::string devOf(VkDevice d) {
    Lock l(F.mu);
    auto it = F.devName.find(U(d));
    return it == F.devName.end() ? "?" : it->second;
}
template <class H> H mk(const char* kind, VkDevice d) {
    Lock l(F.mu);
    F.next += 0x10;
    F.live[F.next] = {kind, devOf(d)};
    return reinterpret_cast<H>(F.next);
}
template <class H> void rm(H h, const char* kind) {
    if (!h) return;
    Lock l(F.mu);
    auto it = F.live.find(U(h));
    if (it == F.live.end()) {
        F.errors.push_back(std::string("destroy of a dead or unknown ") + kind);
        return;
    }
    F.log.push_back(std::string("Destroy") + kind + "@" + it->second.dev);
    F.live.erase(it);
}
bool isHung(const std::string& d) { return F.hung.count(d) > 0; }
bool isLost(const std::string& d) { return F.lost.count(d) > 0; }

// instance level
VKAPI_ATTR void VKAPI_CALL fGetProps(VkPhysicalDevice, VkPhysicalDeviceProperties* p) {
    *p = {};
    p->apiVersion = VK_API_VERSION_1_3;
    p->limits.timestampPeriod = 1.0f;
    strcpy(p->deviceName, "fake");
}
VKAPI_ATTR void VKAPI_CALL fGetProps2(VkPhysicalDevice pd, VkPhysicalDeviceProperties2* p) {
    fGetProps(pd, &p->properties);
    for (auto* n = static_cast<VkBaseOutStructure*>(p->pNext); n; n = n->pNext)
        if (n->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT)
            reinterpret_cast<VkPhysicalDeviceExternalMemoryHostPropertiesEXT*>(n)->minImportedHostPointerAlignment = 4096;
}
VKAPI_ATTR void VKAPI_CALL fMemProps(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* m) {
    *m = {};
    m->memoryHeapCount = 2;
    m->memoryHeaps[0] = {8ull << 30, VK_MEMORY_HEAP_DEVICE_LOCAL_BIT};
    m->memoryHeaps[1] = {8ull << 30, 0};
    m->memoryTypeCount = 2;
    m->memoryTypes[0] = {VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0};
    m->memoryTypes[1] = {VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 1};
}
VKAPI_ATTR void VKAPI_CALL fMemProps2(VkPhysicalDevice pd, VkPhysicalDeviceMemoryProperties2* m) { fMemProps(pd, &m->memoryProperties); }
VKAPI_ATTR void VKAPI_CALL fQueueFamilies(VkPhysicalDevice, uint32_t* n, VkQueueFamilyProperties* p) {
    const VkQueueFamilyProperties f[3] = {
        {VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT, 16, 64, {1, 1, 1}},
        {VK_QUEUE_TRANSFER_BIT, 2, 64, {1, 1, 1}},
        {VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT, 8, 64, {1, 1, 1}}};
    if (!p) { *n = 3; return; }
    *n = std::min<uint32_t>(*n, 3);
    std::copy(f, f + *n, p);
}
VKAPI_ATTR void VKAPI_CALL fExtSemProps(VkPhysicalDevice, const VkPhysicalDeviceExternalSemaphoreInfo*, VkExternalSemaphoreProperties* p) {
    p->exportFromImportedHandleTypes = p->compatibleHandleTypes = 0;
    p->externalSemaphoreFeatures = 0;
}
VKAPI_ATTR VkResult VKAPI_CALL fCreateDevice(VkPhysicalDevice pd, const VkDeviceCreateInfo*, const VkAllocationCallbacks*, VkDevice* d) {
    Lock l(F.mu);
    const std::string owner = U(pd) == kPhys1 ? "gpu1" : "gpu0";
    *d = mk<VkDevice>("Device", reinterpret_cast<VkDevice>(U(pd) == kPhys1 ? kDev1 : kDev0));
    F.devName[U(*d)] = "own@" + owner;  // KeepAlive's own device on that GPU
    F.live[U(*d)].dev = "own@" + owner;
    if (isHung(owner)) F.hung.insert("own@" + owner);
    if (isLost(owner)) F.lost.insert("own@" + owner);
    return VK_SUCCESS;
}

// device level
VKAPI_ATTR void VKAPI_CALL fDestroyDevice(VkDevice d, const VkAllocationCallbacks*) { rm(d, "Device"); }
VKAPI_ATTR VkResult VKAPI_CALL fDeviceWaitIdle(VkDevice d) {
    Lock l(F.mu);
    F.log.push_back("DeviceWaitIdle@" + devOf(d));
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL fGetDeviceQueue(VkDevice d, uint32_t fam, uint32_t i, VkQueue* q) {
    Lock l(F.mu);
    *q = reinterpret_cast<VkQueue>(U(d) + 0x1 + fam * 4 + i);  // devices are 0x10 apart: no clash for i < 4
    F.queueDev[U(*q)] = devOf(d);
}
// Runs every queued submit whose waits are met, in queue order, until nothing changes.
// A hung GPU never completes anything.
void pump() {
    for (bool again = true; again;) {
        again = false;
        std::set<uintptr_t> blocked;
        for (size_t i = 0; i < F.pending.size();) {
            Fake::Pending& p = F.pending[i];
            const std::string dev = F.queueDev[p.queue];
            const bool met = std::all_of(p.waits.begin(), p.waits.end(), [](auto& w) { return F.sem[w.first] >= w.second; });
            if (blocked.count(p.queue) || !met || isHung(dev)) {
                blocked.insert(p.queue);
                i++;
                continue;
            }
            for (auto& sg : p.signals) F.sem[sg.first] = std::max(F.sem[sg.first], sg.second);
            if (p.fence) F.fence[p.fence] = true;
            F.pending.erase(F.pending.begin() + long(i));
            again = true;
        }
    }
}
size_t pendingOn(const std::string& dev) {
    Lock l(F.mu);
    return size_t(std::count_if(F.pending.begin(), F.pending.end(), [&](auto& p) { return F.queueDev[p.queue] == dev; }));
}
VKAPI_ATTR VkResult VKAPI_CALL fQueueSubmit2(VkQueue q, uint32_t n, const VkSubmitInfo2* si, VkFence fe) {
    Lock l(F.mu);
    const std::string dev = F.queueDev[U(q)];
    if (isLost(dev)) return VK_ERROR_DEVICE_LOST;
    F.submits++;
    for (uint32_t i = 0; i < n; i++) {
        Fake::Pending p{U(q), {}, {}, i + 1 == n ? U(fe) : 0};
        for (uint32_t k = 0; k < si[i].waitSemaphoreInfoCount; k++)
            p.waits.push_back({U(si[i].pWaitSemaphoreInfos[k].semaphore), si[i].pWaitSemaphoreInfos[k].value});
        for (uint32_t k = 0; k < si[i].signalSemaphoreInfoCount; k++)
            p.signals.push_back({U(si[i].pSignalSemaphoreInfos[k].semaphore), si[i].pSignalSemaphoreInfos[k].value});
        F.pending.push_back(std::move(p));
    }
    if (!n && fe) F.pending.push_back({U(q), {}, {}, U(fe)});
    pump();
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL fSignalSemaphore(VkDevice d, const VkSemaphoreSignalInfo* si) {
    Lock l(F.mu);
    if (isLost(devOf(d))) return VK_ERROR_DEVICE_LOST;
    F.log.push_back("HostSignal@" + devOf(d));
    F.sem[U(si->semaphore)] = std::max(F.sem[U(si->semaphore)], si->value);
    pump();
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL fQueueSubmit(VkQueue q, uint32_t, const VkSubmitInfo*, VkFence fe) {
    Lock l(F.mu);
    const std::string dev = F.queueDev[U(q)];
    if (isLost(dev)) return VK_ERROR_DEVICE_LOST;
    F.submits++;
    if (fe && !isHung(dev)) F.fence[U(fe)] = true;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL fQueueWaitIdle(VkQueue q) {
    Lock l(F.mu);
    F.log.push_back("QueueWaitIdle@" + F.queueDev[U(q)]);
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL fCreateCommandPool(VkDevice d, const VkCommandPoolCreateInfo*, const VkAllocationCallbacks*, VkCommandPool* p) {
    *p = mk<VkCommandPool>("CommandPool", d);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL fDestroyCommandPool(VkDevice, VkCommandPool p, const VkAllocationCallbacks*) { rm(p, "CommandPool"); }
VKAPI_ATTR VkResult VKAPI_CALL fAllocCbs(VkDevice, const VkCommandBufferAllocateInfo* ai, VkCommandBuffer* cb) {
    Lock l(F.mu);
    for (uint32_t i = 0; i < ai->commandBufferCount; i++) cb[i] = reinterpret_cast<VkCommandBuffer>(F.next += 0x10);  // freed with the pool
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL fFreeCbs(VkDevice, VkCommandPool, uint32_t, const VkCommandBuffer*) {}
VKAPI_ATTR VkResult VKAPI_CALL fResetCb(VkCommandBuffer, VkCommandBufferResetFlags) { return VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL fBeginCb(VkCommandBuffer, const VkCommandBufferBeginInfo*) { return VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL fEndCb(VkCommandBuffer) { return VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL fCreateSemaphore(VkDevice d, const VkSemaphoreCreateInfo*, const VkAllocationCallbacks*, VkSemaphore* s) {
    Lock l(F.mu);
    *s = mk<VkSemaphore>("Semaphore", d);
    F.sem[U(*s)] = 0;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL fDestroySemaphore(VkDevice, VkSemaphore s, const VkAllocationCallbacks*) { rm(s, "Semaphore"); }
// Waits poll like a driver would block: until ready, device lost, or the timeout.
template <class Ready> VkResult waitUntil(VkDevice d, uint64_t timeoutNs, Ready ready) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::nanoseconds(std::min<uint64_t>(timeoutNs, 60'000'000'000ull));
    for (;;) {
        {
            Lock l(F.mu);
            if (isLost(devOf(d))) return VK_ERROR_DEVICE_LOST;
            if (ready()) return VK_SUCCESS;
        }
        if (std::chrono::steady_clock::now() >= until) return VK_TIMEOUT;
        std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
}
VKAPI_ATTR VkResult VKAPI_CALL fWaitSemaphores(VkDevice d, const VkSemaphoreWaitInfo* wi, uint64_t timeout) {
    return waitUntil(d, timeout, [&] {
        for (uint32_t i = 0; i < wi->semaphoreCount; i++)
            if (F.sem[U(wi->pSemaphores[i])] < wi->pValues[i]) return false;
        return true;
    });
}
VKAPI_ATTR VkResult VKAPI_CALL fGetCounter(VkDevice, VkSemaphore s, uint64_t* v) {
    Lock l(F.mu);
    *v = F.sem[U(s)];
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL fCreateFence(VkDevice d, const VkFenceCreateInfo* ci, const VkAllocationCallbacks*, VkFence* f) {
    Lock l(F.mu);
    *f = mk<VkFence>("Fence", d);
    F.fence[U(*f)] = ci->flags & VK_FENCE_CREATE_SIGNALED_BIT;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL fDestroyFence(VkDevice, VkFence f, const VkAllocationCallbacks*) { rm(f, "Fence"); }
VKAPI_ATTR VkResult VKAPI_CALL fGetFenceStatus(VkDevice d, VkFence f) {
    Lock l(F.mu);
    if (isLost(devOf(d))) return VK_ERROR_DEVICE_LOST;
    return F.fence[U(f)] ? VK_SUCCESS : VK_NOT_READY;
}
VKAPI_ATTR VkResult VKAPI_CALL fResetFences(VkDevice, uint32_t n, const VkFence* f) {
    Lock l(F.mu);
    for (uint32_t i = 0; i < n; i++) F.fence[U(f[i])] = false;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL fWaitForFences(VkDevice d, uint32_t n, const VkFence* f, VkBool32, uint64_t timeout) {
    return waitUntil(d, timeout, [&] {
        for (uint32_t i = 0; i < n; i++)
            if (!F.fence[U(f[i])]) return false;
        return true;
    });
}
VKAPI_ATTR VkResult VKAPI_CALL fCreateQueryPool(VkDevice d, const VkQueryPoolCreateInfo*, const VkAllocationCallbacks*, VkQueryPool* p) {
    *p = mk<VkQueryPool>("QueryPool", d);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL fDestroyQueryPool(VkDevice, VkQueryPool p, const VkAllocationCallbacks*) { rm(p, "QueryPool"); }
VKAPI_ATTR void VKAPI_CALL fResetQueryPool(VkDevice, VkQueryPool, uint32_t, uint32_t) {}
VKAPI_ATTR VkResult VKAPI_CALL fGetQueryResults(VkDevice, VkQueryPool, uint32_t, uint32_t, size_t, void*, VkDeviceSize, VkQueryResultFlags) {
    return VK_NOT_READY;
}
VKAPI_ATTR VkResult VKAPI_CALL fCreateBuffer(VkDevice d, const VkBufferCreateInfo*, const VkAllocationCallbacks*, VkBuffer* b) {
    *b = mk<VkBuffer>("Buffer", d);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL fDestroyBuffer(VkDevice, VkBuffer b, const VkAllocationCallbacks*) { rm(b, "Buffer"); }
VKAPI_ATTR void VKAPI_CALL fBufReq(VkDevice, VkBuffer, VkMemoryRequirements* r) { *r = {65536, 256, 3}; }
VKAPI_ATTR VkResult VKAPI_CALL fBindBuf(VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize) { return VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL fCreateImage(VkDevice d, const VkImageCreateInfo*, const VkAllocationCallbacks*, VkImage* i) {
    *i = mk<VkImage>("Image", d);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL fDestroyImage(VkDevice, VkImage i, const VkAllocationCallbacks*) { rm(i, "Image"); }
VKAPI_ATTR void VKAPI_CALL fImgReq(VkDevice, VkImage, VkMemoryRequirements* r) { *r = {1 << 20, 4096, 1}; }
VKAPI_ATTR VkResult VKAPI_CALL fBindImg(VkDevice, VkImage, VkDeviceMemory, VkDeviceSize) { return VK_SUCCESS; }
VKAPI_ATTR VkResult VKAPI_CALL fCreateView(VkDevice d, const VkImageViewCreateInfo*, const VkAllocationCallbacks*, VkImageView* v) {
    *v = mk<VkImageView>("ImageView", d);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL fDestroyView(VkDevice, VkImageView v, const VkAllocationCallbacks*) { rm(v, "ImageView"); }
VKAPI_ATTR VkResult VKAPI_CALL fAllocMem(VkDevice d, const VkMemoryAllocateInfo*, const VkAllocationCallbacks*, VkDeviceMemory* m) {
    *m = mk<VkDeviceMemory>("Memory", d);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL fFreeMem(VkDevice, VkDeviceMemory m, const VkAllocationCallbacks*) { rm(m, "Memory"); }
VKAPI_ATTR void VKAPI_CALL fCmdTs(VkCommandBuffer, VkPipelineStageFlagBits, VkQueryPool, uint32_t) {}
VKAPI_ATTR void VKAPI_CALL fCmdBarrier2(VkCommandBuffer, const VkDependencyInfo*) {}
VKAPI_ATTR void VKAPI_CALL fCmdImgToBuf(VkCommandBuffer, VkImage, VkImageLayout, VkBuffer, uint32_t, const VkBufferImageCopy*) {}
VKAPI_ATTR void VKAPI_CALL fCmdBufToImg(VkCommandBuffer, VkBuffer, VkImage, VkImageLayout, uint32_t, const VkBufferImageCopy*) {}
VKAPI_ATTR void VKAPI_CALL fCmdCopyBuf(VkCommandBuffer, VkBuffer, VkBuffer, uint32_t, const VkBufferCopy*) {}
VKAPI_ATTR VkResult VKAPI_CALL fHostPtrProps(VkDevice, VkExternalMemoryHandleTypeFlagBits, const void*, VkMemoryHostPointerPropertiesEXT* p) {
    p->memoryTypeBits = 2;  // host-visible type
    return VK_SUCCESS;
}

// assigning to PFN_vk<name> checks every signature at compile time
#define O2G_FAKE(name, fn)                       \
    if (!strcmp(n, "vk" #name)) {                \
        PFN_vk##name p = fn;                     \
        return reinterpret_cast<PFN_vkVoidFunction>(p); \
    }
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL fGdpa(VkDevice, const char* n) {
    O2G_FAKE(DestroyDevice, fDestroyDevice) O2G_FAKE(DeviceWaitIdle, fDeviceWaitIdle) O2G_FAKE(GetDeviceQueue, fGetDeviceQueue)
    O2G_FAKE(QueueSubmit, fQueueSubmit) O2G_FAKE(QueueSubmit2, fQueueSubmit2) O2G_FAKE(QueueWaitIdle, fQueueWaitIdle)
    O2G_FAKE(CreateCommandPool, fCreateCommandPool) O2G_FAKE(DestroyCommandPool, fDestroyCommandPool)
    O2G_FAKE(AllocateCommandBuffers, fAllocCbs) O2G_FAKE(FreeCommandBuffers, fFreeCbs) O2G_FAKE(ResetCommandBuffer, fResetCb)
    O2G_FAKE(BeginCommandBuffer, fBeginCb) O2G_FAKE(EndCommandBuffer, fEndCb) O2G_FAKE(CreateSemaphore, fCreateSemaphore)
    O2G_FAKE(DestroySemaphore, fDestroySemaphore) O2G_FAKE(WaitSemaphores, fWaitSemaphores)
    O2G_FAKE(GetSemaphoreCounterValue, fGetCounter) O2G_FAKE(CreateFence, fCreateFence) O2G_FAKE(DestroyFence, fDestroyFence)
    O2G_FAKE(GetFenceStatus, fGetFenceStatus) O2G_FAKE(ResetFences, fResetFences) O2G_FAKE(WaitForFences, fWaitForFences)
    O2G_FAKE(CreateQueryPool, fCreateQueryPool) O2G_FAKE(DestroyQueryPool, fDestroyQueryPool) O2G_FAKE(ResetQueryPool, fResetQueryPool)
    O2G_FAKE(GetQueryPoolResults, fGetQueryResults) O2G_FAKE(CreateBuffer, fCreateBuffer) O2G_FAKE(DestroyBuffer, fDestroyBuffer)
    O2G_FAKE(GetBufferMemoryRequirements, fBufReq) O2G_FAKE(BindBufferMemory, fBindBuf) O2G_FAKE(CreateImage, fCreateImage)
    O2G_FAKE(DestroyImage, fDestroyImage) O2G_FAKE(GetImageMemoryRequirements, fImgReq) O2G_FAKE(BindImageMemory, fBindImg)
    O2G_FAKE(CreateImageView, fCreateView) O2G_FAKE(DestroyImageView, fDestroyView) O2G_FAKE(AllocateMemory, fAllocMem)
    O2G_FAKE(FreeMemory, fFreeMem) O2G_FAKE(CmdWriteTimestamp, fCmdTs) O2G_FAKE(CmdPipelineBarrier2, fCmdBarrier2)
    O2G_FAKE(CmdCopyImageToBuffer, fCmdImgToBuf) O2G_FAKE(CmdCopyBufferToImage, fCmdBufToImg) O2G_FAKE(CmdCopyBuffer, fCmdCopyBuf)
    O2G_FAKE(GetMemoryHostPointerPropertiesEXT, fHostPtrProps)
    if (!F.noSignalSemaphore) { O2G_FAKE(SignalSemaphore, fSignalSemaphore) O2G_FAKE(SignalSemaphoreKHR, fSignalSemaphore) }
    return nullptr;  // sync_fd, calibrated timestamps: not offered
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL fGipa(VkInstance, const char* n) {
    O2G_FAKE(GetPhysicalDeviceProperties, fGetProps) O2G_FAKE(GetPhysicalDeviceProperties2, fGetProps2)
    O2G_FAKE(GetPhysicalDeviceMemoryProperties, fMemProps) O2G_FAKE(GetPhysicalDeviceMemoryProperties2, fMemProps2)
    O2G_FAKE(GetPhysicalDeviceQueueFamilyProperties, fQueueFamilies)
    O2G_FAKE(GetPhysicalDeviceExternalSemaphoreProperties, fExtSemProps) O2G_FAKE(CreateDevice, fCreateDevice)
    O2G_FAKE(GetDeviceProcAddr, fGdpa)
    return nullptr;
}
#undef O2G_FAKE

void resetFake(std::set<std::string> hung = {}, std::set<std::string> lost = {}) {
    Lock l(F.mu);
    F.live.clear(); F.sem.clear(); F.fence.clear(); F.queueDev.clear(); F.log.clear(); F.errors.clear();
    F.pending.clear();
    F.noSignalSemaphore = false;
    F.devName = {{kDev0, "gpu0"}, {kDev1, "gpu1"}};
    F.hung = std::move(hung);
    F.lost = std::move(lost);
    F.submits = 0;
}

ExternalDevice ext(int gpu) {
    ExternalDevice e;
    e.instance = reinterpret_cast<VkInstance>(kInst);
    e.physicalDevice = reinterpret_cast<VkPhysicalDevice>(gpu ? kPhys1 : kPhys0);
    e.device = reinterpret_cast<VkDevice>(gpu ? kDev1 : kDev0);
    e.getInstanceProcAddr = fGipa;
    fGetDeviceQueue(e.device, 1, 0, &e.transferQueue);
    e.transferFamily = 1;
    fGetDeviceQueue(e.device, 0, 0, &e.graphicsQueue);
    e.graphicsFamily = 0;
    e.enabledExtensions = {VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME};
    e.enabledFeatures.timelineSemaphore = e.enabledFeatures.synchronization2 = true;
    e.label = gpu ? "gpu1" : "gpu0";
    return e;
}

FrameLinkConfig linkCfg() {
    FrameLinkConfig c;
    c.slotBytes = 64 * 64 * 4;
    c.slots = 3;
    return c;
}
void sendSome(FrameLink& fl, int n) {
    for (int i = 0; i < n; i++)
        fl.send(reinterpret_cast<VkImage>(0x51), VK_IMAGE_LAYOUT_GENERAL, VK_NULL_HANDLE, 0, reinterpret_cast<VkImage>(0x52),
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, {64, 64}, VK_FORMAT_R8G8B8A8_UNORM);
}

// ------------------------------------------------------------------ checks --
int submitsNow() {
    Lock l(F.mu);
    return F.submits;
}
int failures = 0;
#define CHECK(c)                                                              \
    do {                                                                      \
        if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); failures++; } \
    } while (0)

size_t countLog(const std::string& prefix) {
    Lock l(F.mu);
    return size_t(std::count_if(F.log.begin(), F.log.end(), [&](const std::string& s) { return s.rfind(prefix, 0) == 0; }));
}
size_t liveOn(const std::string& dev) {
    Lock l(F.mu);
    return size_t(std::count_if(F.live.begin(), F.live.end(), [&](auto& kv) { return kv.second.dev == dev; }));
}
bool contains(const std::string& s, const char* part) { return s.find(part) != std::string::npos; }

// 1. the order, with plain callbacks
void testOrder() {
    printf("order of the steps, and every step runs after a failure\n");
    std::vector<std::string> seen;
    ShutdownSteps s;
    s.drainLink = [&] { seen.push_back("drain"); return TeardownReport{false, true, "timeout"}; };
    s.shutdownPresenter = [&] { seen.push_back("presenter"); return TeardownReport{}; };
    s.shutdownLink = [&] { seen.push_back("link"); return TeardownReport{false, false, "abandoned"}; };
    s.quiet = [&] { seen.push_back("quiet"); };
    s.stopKeepAlive = [&] { seen.push_back("keepalive"); return TeardownReport{}; };
    ShutdownReport r = runShutdown(s);
    CHECK((seen == std::vector<std::string>{"drain", "presenter", "link", "quiet", "keepalive"}));
    CHECK((r.steps == std::vector<std::string>{"drain link", "presenter", "link", "quiet", "keepalive"}));
    CHECK(!r.clean);
    CHECK(contains(r.detail, "timeout") && contains(r.detail, "abandoned"));
    ShutdownReport e = shutdownLinkStack(nullptr, nullptr);
    CHECK(e.clean && e.steps.empty());
}

// 2. healthy GPUs: everything destroyed, link before KeepAlive, never a device/queue wait
void testHealthy() {
    printf("healthy: all destroyed, link objects before KeepAlive, no vkDeviceWaitIdle\n");
    resetFake();
    {
        FrameLink fl(ext(1), ext(0), linkCfg());
        KeepAliveConfig kc;
        kc.periodUs = 1000;
        KeepAlive ka(ext(1), kc);
        sendSome(fl, 7);  // wraps the 3 slots twice
        ShutdownConfig cfg;
        cfg.quietMs = 20;
        ShutdownReport r = shutdownLinkStack(&fl, &ka, cfg);
        CHECK(r.clean);
        CHECK(r.detail.empty());
        CHECK((r.steps == std::vector<std::string>{"drain link", "link", "quiet", "keepalive"}));
        CHECK(ka.submits() > 0);
        TeardownReport again = fl.shutdown();  // idempotent
        CHECK(again.drained && again.released);
    }  // destructors run after shutdown: must not destroy anything twice
    Lock l(F.mu);
    CHECK(F.errors.empty());
    for (auto& e : F.errors) printf("    %s\n", e.c_str());
    CHECK(F.live.empty());
    CHECK(countLog("DeviceWaitIdle") == 0);
    CHECK(countLog("QueueWaitIdle") == 0);
    // KeepAlive's objects (own device on gpu1) are destroyed after every link object
    size_t lastLink = 0, firstKa = F.log.size();
    for (size_t i = 0; i < F.log.size(); i++) {
        const std::string& e = F.log[i];
        const bool linkObj = contains(e, "Destroy") && !contains(e, "@own@") && (contains(e, "@gpu0") || contains(e, "@gpu1"));
        if (linkObj) lastLink = i;
        if (contains(F.log[i], "@own@gpu1")) firstKa = std::min(firstKa, i);
    }
    CHECK(lastLink < firstKa);
    CHECK(countLog("DestroyDevice") == 1);  // KeepAlive's own device, nothing of the app's
}

// 3. GPU1 hangs: nothing is destroyed, nothing is waited on without a timeout, the call returns
void testHung(const char* what, std::set<std::string> hung, std::set<std::string> lost, const char* expectWhy) {
    printf("%s: nothing destroyed, no vkDeviceWaitIdle, returns quickly\n", what);
    resetFake();
    size_t liveBefore = 0;
    {
        FrameLink fl(ext(1), ext(0), linkCfg());
        KeepAliveConfig kc;
        kc.periodUs = 1000;
        KeepAlive ka(ext(1), kc);
        {
            Lock l(F.mu);  // the hang starts after setup
            for (auto& d : hung) F.hung.insert({d, "own@" + d});
        }
        sendSome(fl, 2);  // 2 sends < 3 slots: send() itself never waits
        const int s0 = submitsNow();  // and KeepAlive submits at least once into the hang
        for (int i = 0; i < 500 && submitsNow() <= s0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        {
            Lock l(F.mu);
            for (auto& d : lost) F.lost.insert({d, "own@" + d});
            liveBefore = F.live.size();
        }
        const auto t0 = std::chrono::steady_clock::now();
        ShutdownConfig cfg;
        cfg.drainTimeoutNs = cfg.keepAliveTimeoutNs = 200'000'000ull;  // 0.2 s instead of 5 s / 2 s
        ShutdownReport r = shutdownLinkStack(&fl, &ka, cfg);
        const double sec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        CHECK(!r.clean);
        CHECK(contains(r.detail, expectWhy));
        CHECK(contains(r.detail, "host ring"));
        CHECK(contains(r.detail, "KeepAlive"));
        CHECK(sec < 2.0);
        if (sec >= 2.0) printf("    took %.2f s\n", sec);
    }
    Lock l(F.mu);
    CHECK(F.errors.empty());
    CHECK(countLog("Destroy") == 0);  // not one object freed, also not by the destructors
    CHECK(countLog("DeviceWaitIdle") == 0);
    CHECK(countLog("QueueWaitIdle") == 0);
    CHECK(F.live.size() == liveBefore);
    CHECK(liveOn("gpu1") > 0 && liveOn("gpu0") > 0);
}

// 4. KeepAlive alone on a hung GPU (shared graphics queue: never destroys the app's device)
void testKeepAliveShared() {
    printf("KeepAlive on the app's queue, GPU hung: nothing destroyed, app device untouched\n");
    resetFake();
    std::mutex qlock;
    {
        KeepAliveConfig kc;
        kc.where = KeepAliveConfig::Where::SharedGraphicsQueue;
        kc.graphicsQueueLock = &qlock;
        kc.periodUs = 1000;
        KeepAlive ka(ext(1), kc);
        {
            Lock l(F.mu);
            F.hung.insert("gpu1");
        }
        // let at least one copy be submitted into the hang
        const int s0 = submitsNow();
        for (int i = 0; i < 500 && submitsNow() <= s0; i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        TeardownReport r = ka.shutdown(200'000'000ull);
        CHECK(!r.released);
        CHECK(!contains(r.detail, "own VkDevice"));
    }
    Lock l(F.mu);
    CHECK(countLog("Destroy") == 0);
    CHECK(countLog("DeviceWaitIdle") == 0);
}

// 5. host relay: the copy-in is submitted at once and waits on a GPU0 timeline the relay signals
FrameLinkConfig relayCfg(HostRelay* relay) {
    FrameLinkConfig c = linkCfg();
    c.sync = SyncMode::HostRelay;
    c.relay = relay;
    return c;
}
Ticket sendOne(FrameLink& fl) {
    return fl.send(reinterpret_cast<VkImage>(0x51), VK_IMAGE_LAYOUT_GENERAL, VK_NULL_HANDLE, 0, reinterpret_cast<VkImage>(0x52),
                   VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, {64, 64}, VK_FORMAT_R8G8B8A8_UNORM);
}
uint64_t semValue(VkSemaphore s) {
    Lock l(F.mu);
    return F.sem[U(s)];
}
void testRelayWaitsOnRelay() {
    printf("host relay: the copy-in waits for the relay's host signal, then completes\n");
    resetFake();
    {
        HostRelay relay(HostRelay::Mode::Manual);
        FrameLink fl(ext(1), ext(0), relayCfg(&relay));
        CHECK(contains(fl.describe(), "host-relay"));
        const int s0 = submitsNow();
        Ticket t1 = sendOne(fl), t2 = sendOne(fl);  // 2 < 3 slots: send() does not wait
        CHECK(submitsNow() - s0 == 4);              // copy-out and copy-in both submitted by send()
        CHECK(semValue(t2.dstTimeline) < t1.dstValue);  // copy-ins blocked: nobody signalled yet
        CHECK(pendingOn("gpu0") == 2 && pendingOn("gpu1") == 0);
        CHECK(countLog("HostSignal") == 0);
        relay.runPending();
        CHECK(semValue(t2.dstTimeline) >= t2.dstValue);
        CHECK(pendingOn("gpu0") == 0);
        CHECK(countLog("HostSignal@gpu0") == 2);
        RelayStats st = relay.stats();
        CHECK(st.posted == 2 && st.relayed == 2 && st.forced == 0 && st.pending == 0);
        TeardownReport r = fl.shutdown();
        CHECK(r.drained && r.released);
    }
    Lock l(F.mu);
    CHECK(F.errors.empty());
    CHECK(F.live.empty());  // incl. the relay timeline
}
void testRelayHealthy(bool ownRelay) {
    printf("host relay (%s), healthy: every value relayed, nothing forced, all destroyed\n", ownRelay ? "own" : "shared");
    resetFake();
    {
        HostRelay shared;
        FrameLink fl(ext(1), ext(0), relayCfg(ownRelay ? nullptr : &shared));
        sendSome(fl, 7);  // wraps the 3 slots twice: send() waits for the relay
        ShutdownConfig cfg;
        cfg.quietMs = 1;
        ShutdownReport r = shutdownLinkStack(&fl, nullptr, cfg);
        CHECK(r.clean);
        if (!ownRelay) {
            RelayStats st = shared.stats();
            CHECK(st.posted == 7 && st.relayed == 7 && st.forced == 0 && st.signalErrors == 0 && st.pending == 0);
            CHECK(st.wakeToSignalNsMax >= st.wakeToSignalNsSum / 7);
        }
    }
    Lock l(F.mu);
    CHECK(F.errors.empty());
    CHECK(F.live.empty());
    CHECK(F.pending.empty());
    CHECK(countLog("HostSignal@gpu0") == 7);
    CHECK(countLog("DeviceWaitIdle") == 0);
}
void testRelayHung(bool ownRelay) {
    printf("host relay (%s), GPU1 hung: not drained, nothing destroyed, no copy-in left waiting\n", ownRelay ? "own" : "shared");
    resetFake();
    {
        HostRelay shared(HostRelay::Mode::Thread, 10'000'000ull);  // 10 ms slices
        FrameLink fl(ext(1), ext(0), relayCfg(ownRelay ? nullptr : &shared));
        {
            Lock l(F.mu);
            F.hung.insert("gpu1");
        }
        sendSome(fl, 2);
        CHECK(pendingOn("gpu0") == 2);  // waiting on values GPU1 never reaches
        const auto t0 = std::chrono::steady_clock::now();
        ShutdownConfig cfg;
        cfg.drainTimeoutNs = 200'000'000ull;
        ShutdownReport r = shutdownLinkStack(&fl, nullptr, cfg);
        CHECK(!r.clean);
        CHECK(contains(r.detail, "timeout"));
        CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < 2.0);
        if (!ownRelay) {
            CHECK(pendingOn("gpu0") == 2);  // a shared relay is stopped by its owner
            shared.stop(true);
            RelayStats st = shared.stats();
            CHECK(st.forced == 2 && st.relayed == 0 && st.pending == 0);
        }
        CHECK(pendingOn("gpu0") == 0);  // forced: GPU0's queue is not left waiting
        CHECK(pendingOn("gpu1") == 2);
    }
    Lock l(F.mu);
    CHECK(F.errors.empty());
    CHECK(countLog("Destroy") == 0);
    CHECK(countLog("DeviceWaitIdle") == 0);
}
void testRelayNeedsSignal() {
    printf("host relay without vkSignalSemaphore: refused, nothing created\n");
    resetFake();
    {
        Lock l(F.mu);
        F.noSignalSemaphore = true;
    }
    std::string err;
    try {
        FrameLink fl(ext(1), ext(0), relayCfg(nullptr));
    } catch (const std::exception& e) {
        err = e.what();
    }
    CHECK(contains(err.c_str(), "host relay needs") && contains(err.c_str(), "vkSignalSemaphore"));
    Lock l(F.mu);
    CHECK(F.live.empty());
}

}  // namespace

int main() {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    testOrder();
    testHealthy();
    testHung("GPU1 hung after setup", {"gpu1"}, {}, "timeout");
    testHung("GPU1 device lost", {}, {"gpu1"}, "device lost");
    testKeepAliveShared();
    testRelayWaitsOnRelay();
    testRelayHealthy(false);
    testRelayHealthy(true);
    testRelayHung(false);
    testRelayHung(true);
    testRelayNeedsSignal();
    printf(failures ? "FAILED: %d check(s)\n" : "all teardown checks passed\n", failures);
    return failures ? 1 : 0;
}
