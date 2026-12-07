// Open2GPU layer tests: a fake Vulkan driver (ICD) for the real loader.
// One CPU-only "physical device", one queue family; vkQueuePresentKHR only
// counts. Lets the load test run the system Vulkan loader with no GPU driver.
// With O2G_FAKE_ICD_ROUTE=1 it also has what the layer's submit routing needs
// (a second queue, VK_KHR_external_semaphore_fd, semaphores, fences, command
// buffers); work "runs" at submit time.
// SPDX-License-Identifier: MIT
#include <vulkan/vk_icd.h>
#include <vulkan/vulkan.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <new>
#include <map>
#include <string>
#include <vector>

#define O2G_EXPORT extern "C" __attribute__((visibility("default")))

namespace {

// Every API call that reaches the driver, in order: the load test compares
// this log with and without the layer. Proc-address lookups are not logged
// (they are the loader's business, not the game's calls).
std::mutex gLogLock;
std::string gLog;
void logCall(const std::string& line) {
    std::lock_guard<std::mutex> lk(gLogLock);
    gLog += line;
    gLog += '\n';
}

// Dispatchable objects start with the loader's data block (ICD loader magic).
struct DispObj {
    VK_LOADER_DATA loaderData;
};
DispObj* newDisp() {
    auto* o = new (std::nothrow) DispObj;
    if (o) set_loader_magic_value(o);
    return o;
}

DispObj gPhys[2];  // physical devices, live as long as the library; O2G_FAKE_ICD_GPUS=2 shows both
std::atomic<int> gPresents{0}, gDevices{0}, gInstances{0}, gSubmits{0}, gSwapchains{0}, gAcquires{0};
bool routeMode() {
    const char* v = std::getenv("O2G_FAKE_ICD_ROUTE");
    return v && !std::strcmp(v, "1");
}
uint32_t gpuCount() {
    const char* v = std::getenv("O2G_FAKE_ICD_GPUS");
    return (v && !std::strcmp(v, "2")) ? 2 : 1;
}
constexpr VkResult kPresentResult = VK_SUBOPTIMAL_KHR;  // the load test checks it comes back unchanged

const VkExtensionProperties kInstExts[] = {{"VK_KHR_surface", 25}, {"VK_EXT_headless_surface", 1}};
const VkExtensionProperties kDevExts[] = {{"VK_KHR_swapchain", 70}, {"VK_EXT_external_memory_host", 1},
                                         {"VK_KHR_external_semaphore_fd", 1}};

template <typename T>
VkResult fill(const T* src, uint32_t n, uint32_t* count, T* out) {
    if (!out) {
        *count = n;
        return VK_SUCCESS;
    }
    uint32_t k = *count < n ? *count : n;
    std::memcpy(out, src, k * sizeof(T));
    *count = k;
    return k < n ? VK_INCOMPLETE : VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL EnumerateInstanceExtensionProperties(const char* layer, uint32_t* n,
                                                                    VkExtensionProperties* p) {
    logCall("EnumerateInstanceExtensionProperties");
    if (layer) return VK_ERROR_LAYER_NOT_PRESENT;
    return fill(kInstExts, 2, n, p);
}
VKAPI_ATTR VkResult VKAPI_CALL EnumerateInstanceVersion(uint32_t* v) {
    logCall("EnumerateInstanceVersion");
    *v = VK_API_VERSION_1_3;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateInstance(const VkInstanceCreateInfo*, const VkAllocationCallbacks*,
                                              VkInstance* out) {
    logCall("CreateInstance");
    DispObj* o = newDisp();
    if (!o) return VK_ERROR_OUT_OF_HOST_MEMORY;
    set_loader_magic_value(&gPhys[0]);
    set_loader_magic_value(&gPhys[1]);
    gInstances++;
    *out = reinterpret_cast<VkInstance>(o);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyInstance(VkInstance i, const VkAllocationCallbacks*) {
    logCall("DestroyInstance");
    if (!i) return;
    gInstances--;
    delete reinterpret_cast<DispObj*>(i);
}
VKAPI_ATTR VkResult VKAPI_CALL EnumeratePhysicalDevices(VkInstance, uint32_t* n, VkPhysicalDevice* p) {
    logCall(std::string("EnumeratePhysicalDevices list=") + (p ? "1 in=" + std::to_string(*n) : "0"));
    VkPhysicalDevice pd[2] = {reinterpret_cast<VkPhysicalDevice>(&gPhys[0]),
                              reinterpret_cast<VkPhysicalDevice>(&gPhys[1])};
    return fill(pd, gpuCount(), n, p);
}
VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceProperties(VkPhysicalDevice, VkPhysicalDeviceProperties* p) {
    logCall("GetPhysicalDeviceProperties");
    *p = {};
    p->apiVersion = VK_API_VERSION_1_3;
    p->driverVersion = 1;
    // O2G_FAKE_ICD_VENDOR=test: the vendor ID the layer accepts for creating a twin.
    const char* v = std::getenv("O2G_FAKE_ICD_VENDOR");
    p->vendorID = (v && !std::strcmp(v, "test")) ? 0x1FFFF : 0xFFFF;
    p->deviceID = 1;
    p->deviceType = VK_PHYSICAL_DEVICE_TYPE_CPU;
    std::strcpy(p->deviceName, "o2g fake driver");
}
VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceProperties2(VkPhysicalDevice pd, VkPhysicalDeviceProperties2* p) {
    logCall("GetPhysicalDeviceProperties2");
    GetPhysicalDeviceProperties(pd, &p->properties);
}
VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceFeatures(VkPhysicalDevice, VkPhysicalDeviceFeatures* f) {
    logCall("GetPhysicalDeviceFeatures"); *f = {}; }
bool routeMode();
VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceMemoryProperties(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* m) {
    logCall("GetPhysicalDeviceMemoryProperties");
    *m = {};
    if (routeMode()) {  // one device-local type
        m->memoryTypeCount = 1;
        m->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        m->memoryHeapCount = 1;
        m->memoryHeaps[0].size = 1ull << 30;
        m->memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
    }
}
VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceFormatProperties(VkPhysicalDevice, VkFormat, VkFormatProperties* f) {
    logCall("GetPhysicalDeviceFormatProperties");
    *f = {};
}
VKAPI_ATTR VkResult VKAPI_CALL GetPhysicalDeviceImageFormatProperties(VkPhysicalDevice, VkFormat, VkImageType,
                                                                      VkImageTiling, VkImageUsageFlags,
                                                                      VkImageCreateFlags, VkImageFormatProperties* p) {
    logCall("GetPhysicalDeviceImageFormatProperties");
    *p = {};
    return VK_ERROR_FORMAT_NOT_SUPPORTED;
}
VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceSparseImageFormatProperties(VkPhysicalDevice, VkFormat, VkImageType,
                                                                        VkSampleCountFlagBits, VkImageUsageFlags,
                                                                        VkImageTiling, uint32_t* n,
                                                                        VkSparseImageFormatProperties*) {
    logCall("GetPhysicalDeviceSparseImageFormatProperties");
    *n = 0;
}
VKAPI_ATTR VkResult VKAPI_CALL EnumerateDeviceLayerProperties(VkPhysicalDevice, uint32_t* n, VkLayerProperties*) {
    logCall("EnumerateDeviceLayerProperties");
    *n = 0;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice, uint32_t* n,
                                                                  VkQueueFamilyProperties* p) {
    logCall("GetPhysicalDeviceQueueFamilyProperties");
    VkQueueFamilyProperties q{};
    q.queueFlags = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
    q.queueCount = routeMode() ? 2 : 1;
    fill(&q, 1, n, p);
}
VKAPI_ATTR VkResult VKAPI_CALL EnumerateDeviceExtensionProperties(VkPhysicalDevice, const char* layer, uint32_t* n,
                                                                  VkExtensionProperties* p) {
    logCall("EnumerateDeviceExtensionProperties");
    if (layer) return VK_ERROR_LAYER_NOT_PRESENT;
    return fill(kDevExts, routeMode() ? 3 : 2, n, p);
}

struct QueueObj {
    VK_LOADER_DATA loaderData;  // must be first: dispatchable
    int dev = 0, index = 0;
};
struct Device {
    DispObj disp;       // must be first: the device handle is a dispatchable object
    QueueObj queue[2];  // index 1 only in route mode
    uint32_t nextImage = 0;
    int id = 0;         // creation order
};
std::atomic<int> gNextDevice{0};
std::atomic<int> gQueueSubmits[4][2];  // per device (creation order) and queue index
VKAPI_ATTR VkResult VKAPI_CALL CreateDevice(VkPhysicalDevice pd, const VkDeviceCreateInfo* ci,
                                            const VkAllocationCallbacks*, VkDevice* out) {
    std::string line = "CreateDevice P" + std::to_string(reinterpret_cast<DispObj*>(pd) - gPhys) + " ext=[";
    for (uint32_t i = 0; ci && i < ci->enabledExtensionCount; ++i)
        line += std::string(i ? "," : "") + ci->ppEnabledExtensionNames[i];
    logCall(line + "]");
    auto* d = new (std::nothrow) Device;
    if (!d) return VK_ERROR_OUT_OF_HOST_MEMORY;
    set_loader_magic_value(&d->disp);
    set_loader_magic_value(&d->queue[0]);
    set_loader_magic_value(&d->queue[1]);
    d->id = gNextDevice++ & 3;
    for (int i = 0; i < 2; ++i) d->queue[i].dev = d->id, d->queue[i].index = i;
    gDevices++;
    *out = reinterpret_cast<VkDevice>(d);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyDevice(VkDevice dev, const VkAllocationCallbacks*) {
    logCall("DestroyDevice");
    if (!dev) return;
    gDevices--;
    delete reinterpret_cast<Device*>(dev);
}
VKAPI_ATTR void VKAPI_CALL GetDeviceQueue(VkDevice dev, uint32_t, uint32_t index, VkQueue* q) {
    logCall("GetDeviceQueue");
    *q = reinterpret_cast<VkQueue>(&reinterpret_cast<Device*>(dev)->queue[index & 1]);
}
VKAPI_ATTR void VKAPI_CALL GetDeviceQueue2(VkDevice dev, const VkDeviceQueueInfo2* info, VkQueue* q) {
    logCall("GetDeviceQueue2");
    *q = reinterpret_cast<VkQueue>(&reinterpret_cast<Device*>(dev)->queue[info->queueIndex & 1]);
}
// ---- route mode: semaphores, fences, command buffers; work runs at submit ------
struct Sem {
    bool timeline = false;
    uint64_t value = 0;  // timeline value, or binary 0/1
};
std::mutex gObjLock;
std::atomic<int> gSemaphores{0}, gFences{0}, gPools{0}, gCmdBuffers{0}, gBadWaits{0};
void signal(VkSemaphore s, uint64_t v) {
    auto* x = reinterpret_cast<Sem*>(s);
    x->value = x->timeline ? (v > x->value ? v : x->value) : 1;
}
bool waitOk(VkSemaphore s, uint64_t v) {
    auto* x = reinterpret_cast<Sem*>(s);
    bool ok = x->timeline ? x->value >= v : x->value == 1;
    if (!x->timeline) x->value = 0;
    return ok;
}
VKAPI_ATTR VkResult VKAPI_CALL QueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo* si, VkFence fence) {
    logCall("QueueSubmit");
    gSubmits++;
    if (!routeMode()) return VK_SUCCESS;
    auto* qo = reinterpret_cast<QueueObj*>(q);
    gQueueSubmits[qo->dev][qo->index]++;
    std::lock_guard<std::mutex> lk(gObjLock);
    for (uint32_t i = 0; i < n; ++i) {
        const VkTimelineSemaphoreSubmitInfo* tl = nullptr;
        for (auto* p = static_cast<const VkBaseInStructure*>(si[i].pNext); p; p = p->pNext)
            if (p->sType == VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO)
                tl = reinterpret_cast<const VkTimelineSemaphoreSubmitInfo*>(p);
        // work runs in submit order here: a wait not met yet would be a hang on a GPU
        for (uint32_t k = 0; k < si[i].waitSemaphoreCount; ++k)
            if (!waitOk(si[i].pWaitSemaphores[k], tl && k < tl->waitSemaphoreValueCount ? tl->pWaitSemaphoreValues[k] : 0))
                gBadWaits++;
        for (uint32_t k = 0; k < si[i].signalSemaphoreCount; ++k)
            signal(si[i].pSignalSemaphores[k], tl && k < tl->signalSemaphoreValueCount ? tl->pSignalSemaphoreValues[k] : 0);
    }
    if (fence) *reinterpret_cast<int*>(fence) = 1;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateSemaphore(VkDevice, const VkSemaphoreCreateInfo* ci, const VkAllocationCallbacks*,
                                               VkSemaphore* out) {
    logCall("CreateSemaphore");
    auto* x = new (std::nothrow) Sem;
    if (!x) return VK_ERROR_OUT_OF_HOST_MEMORY;
    for (auto* p = static_cast<const VkBaseInStructure*>(ci->pNext); p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO) {
            auto* t = reinterpret_cast<const VkSemaphoreTypeCreateInfo*>(p);
            x->timeline = t->semaphoreType == VK_SEMAPHORE_TYPE_TIMELINE;
            x->value = t->initialValue;
        }
    gSemaphores++;
    *out = reinterpret_cast<VkSemaphore>(x);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroySemaphore(VkDevice, VkSemaphore s, const VkAllocationCallbacks*) {
    logCall("DestroySemaphore");
    if (!s) return;
    gSemaphores--;
    delete reinterpret_cast<Sem*>(s);
}
VKAPI_ATTR VkResult VKAPI_CALL GetSemaphoreCounterValue(VkDevice, VkSemaphore s, uint64_t* v) {
    std::lock_guard<std::mutex> lk(gObjLock);
    *v = reinterpret_cast<Sem*>(s)->value;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL WaitSemaphores(VkDevice, const VkSemaphoreWaitInfo* wi, uint64_t) {
    logCall("WaitSemaphores");
    std::lock_guard<std::mutex> lk(gObjLock);
    for (uint32_t i = 0; i < wi->semaphoreCount; ++i)
        if (reinterpret_cast<Sem*>(wi->pSemaphores[i])->value < wi->pValues[i]) return VK_TIMEOUT;
    return VK_SUCCESS;
}
// sync_fd: work is done at submit, so the payload is always "already signalled" (fd -1).
VKAPI_ATTR VkResult VKAPI_CALL GetSemaphoreFdKHR(VkDevice, const VkSemaphoreGetFdInfoKHR* gi, int* fd) {
    logCall("GetSemaphoreFdKHR");
    std::lock_guard<std::mutex> lk(gObjLock);
    auto* x = reinterpret_cast<Sem*>(gi->semaphore);
    if (x->timeline || x->value != 1) gBadWaits++;
    x->value = 0;
    *fd = -1;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL ImportSemaphoreFdKHR(VkDevice, const VkImportSemaphoreFdInfoKHR* ii) {
    logCall("ImportSemaphoreFdKHR");
    std::lock_guard<std::mutex> lk(gObjLock);
    if (ii->fd != -1 || !(ii->flags & VK_SEMAPHORE_IMPORT_TEMPORARY_BIT)) return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    reinterpret_cast<Sem*>(ii->semaphore)->value = 1;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateFence(VkDevice, const VkFenceCreateInfo* ci, const VkAllocationCallbacks*,
                                           VkFence* out) {
    logCall("CreateFence");
    auto* f = new (std::nothrow) int((ci->flags & VK_FENCE_CREATE_SIGNALED_BIT) ? 1 : 0);
    if (!f) return VK_ERROR_OUT_OF_HOST_MEMORY;
    gFences++;
    *out = reinterpret_cast<VkFence>(f);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyFence(VkDevice, VkFence f, const VkAllocationCallbacks*) {
    logCall("DestroyFence");
    if (!f) return;
    gFences--;
    delete reinterpret_cast<int*>(f);
}
VKAPI_ATTR VkResult VKAPI_CALL WaitForFences(VkDevice, uint32_t n, const VkFence* f, VkBool32, uint64_t) {
    logCall("WaitForFences");
    std::lock_guard<std::mutex> lk(gObjLock);
    for (uint32_t i = 0; i < n; ++i)
        if (!*reinterpret_cast<int*>(f[i])) return VK_TIMEOUT;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL ResetFences(VkDevice, uint32_t n, const VkFence* f) {
    logCall("ResetFences");
    std::lock_guard<std::mutex> lk(gObjLock);
    for (uint32_t i = 0; i < n; ++i) *reinterpret_cast<int*>(f[i]) = 0;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL QueueWaitIdle(VkQueue) {
    logCall("QueueWaitIdle");
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL DeviceWaitIdle(VkDevice) {
    logCall("DeviceWaitIdle");
    return VK_SUCCESS;
}
struct Pool {
    std::vector<DispObj*> cbs;
};
VKAPI_ATTR VkResult VKAPI_CALL CreateCommandPool(VkDevice, const VkCommandPoolCreateInfo*, const VkAllocationCallbacks*,
                                                 VkCommandPool* out) {
    logCall("CreateCommandPool");
    auto* p = new (std::nothrow) Pool;
    if (!p) return VK_ERROR_OUT_OF_HOST_MEMORY;
    gPools++;
    *out = reinterpret_cast<VkCommandPool>(p);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyCommandPool(VkDevice, VkCommandPool p, const VkAllocationCallbacks*) {
    logCall("DestroyCommandPool");
    if (!p) return;
    auto* pool = reinterpret_cast<Pool*>(p);
    gCmdBuffers -= static_cast<int>(pool->cbs.size());  // its command buffers go with it
    for (DispObj* o : pool->cbs) delete o;
    gPools--;
    delete pool;
}
VKAPI_ATTR VkResult VKAPI_CALL ResetCommandPool(VkDevice, VkCommandPool, VkCommandPoolResetFlags) {
    logCall("ResetCommandPool");
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL AllocateCommandBuffers(VkDevice, const VkCommandBufferAllocateInfo* ai,
                                                      VkCommandBuffer* out) {
    logCall("AllocateCommandBuffers");
    auto* pool = reinterpret_cast<Pool*>(ai->commandPool);
    for (uint32_t i = 0; i < ai->commandBufferCount; ++i) {
        DispObj* o = newDisp();
        if (!o) return VK_ERROR_OUT_OF_HOST_MEMORY;
        pool->cbs.push_back(o);
        out[i] = reinterpret_cast<VkCommandBuffer>(o);
    }
    gCmdBuffers += static_cast<int>(ai->commandBufferCount);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL FreeCommandBuffers(VkDevice, VkCommandPool p, uint32_t n, const VkCommandBuffer* c) {
    logCall("FreeCommandBuffers");
    auto* pool = reinterpret_cast<Pool*>(p);
    for (uint32_t i = 0; i < n; ++i)
        for (size_t k = 0; k < pool->cbs.size(); ++k)
            if (c[i] && pool->cbs[k] == reinterpret_cast<DispObj*>(c[i])) {
                delete pool->cbs[k];
                pool->cbs.erase(pool->cbs.begin() + static_cast<long>(k));
                gCmdBuffers--;
                break;
            }
}
std::atomic<int> gImages{0}, gMemory{0};
VKAPI_ATTR VkResult VKAPI_CALL CreateImage(VkDevice, const VkImageCreateInfo*, const VkAllocationCallbacks*, VkImage* out) {
    logCall("CreateImage");
    auto* i = new (std::nothrow) uint64_t(0x1E);
    if (!i) return VK_ERROR_OUT_OF_HOST_MEMORY;
    gImages++;
    *out = reinterpret_cast<VkImage>(i);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyImage(VkDevice, VkImage i, const VkAllocationCallbacks*) {
    logCall("DestroyImage");
    if (!i) return;
    gImages--;
    delete reinterpret_cast<uint64_t*>(i);
}
VKAPI_ATTR void VKAPI_CALL GetImageMemoryRequirements(VkDevice, VkImage, VkMemoryRequirements* r) {
    *r = {};
    r->size = 4096;
    r->alignment = 256;
    r->memoryTypeBits = 1;
}
VKAPI_ATTR VkResult VKAPI_CALL AllocateMemory(VkDevice, const VkMemoryAllocateInfo*, const VkAllocationCallbacks*,
                                              VkDeviceMemory* out) {
    logCall("AllocateMemory");
    auto* m = new (std::nothrow) uint64_t(0x3E);  // no backing: nothing maps or reads it
    if (!m) return VK_ERROR_OUT_OF_HOST_MEMORY;
    gMemory++;
    *out = reinterpret_cast<VkDeviceMemory>(m);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL FreeMemory(VkDevice, VkDeviceMemory m, const VkAllocationCallbacks*) {
    logCall("FreeMemory");
    if (!m) return;
    gMemory--;
    delete reinterpret_cast<uint64_t*>(m);
}
VKAPI_ATTR VkResult VKAPI_CALL BindImageMemory(VkDevice, VkImage, VkDeviceMemory, VkDeviceSize) {
    logCall("BindImageMemory");
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL BeginCommandBuffer(VkCommandBuffer, const VkCommandBufferBeginInfo*) {
    logCall("BeginCommandBuffer");
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL EndCommandBuffer(VkCommandBuffer) {
    logCall("EndCommandBuffer");
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL ResetCommandBuffer(VkCommandBuffer, VkCommandBufferResetFlags) {
    logCall("ResetCommandBuffer");
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL QueueSubmit2(VkQueue, uint32_t, const VkSubmitInfo2*, VkFence) {
    logCall("QueueSubmit2");
    gSubmits++;
    return VK_SUCCESS;
}
// Swapchains: three images, handed out in turn. No surface or memory behind them.
struct Swapchain {
    uint64_t images[3];
};
VKAPI_ATTR VkResult VKAPI_CALL CreateSwapchainKHR(VkDevice, const VkSwapchainCreateInfoKHR*,
                                                  const VkAllocationCallbacks*, VkSwapchainKHR* out) {
    logCall("CreateSwapchainKHR");
    auto* sc = new (std::nothrow) Swapchain{{0x1A01, 0x1A02, 0x1A03}};
    if (!sc) return VK_ERROR_OUT_OF_HOST_MEMORY;
    gSwapchains++;
    *out = reinterpret_cast<VkSwapchainKHR>(sc);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroySwapchainKHR(VkDevice, VkSwapchainKHR sc, const VkAllocationCallbacks*) {
    logCall("DestroySwapchainKHR");
    if (!sc) return;
    gSwapchains--;
    delete reinterpret_cast<Swapchain*>(sc);
}
VKAPI_ATTR VkResult VKAPI_CALL GetSwapchainImagesKHR(VkDevice, VkSwapchainKHR sc, uint32_t* n, VkImage* imgs) {
    logCall("GetSwapchainImagesKHR");
    auto* s = reinterpret_cast<Swapchain*>(sc);
    VkImage all[3];
    for (int i = 0; i < 3; ++i) all[i] = reinterpret_cast<VkImage>(static_cast<uintptr_t>(s->images[i]));
    return fill(all, 3, n, imgs);
}
void signal(VkSemaphore s, uint64_t v);
VKAPI_ATTR VkResult VKAPI_CALL AcquireNextImageKHR(VkDevice dev, VkSwapchainKHR, uint64_t, VkSemaphore sem, VkFence,
                                                   uint32_t* idx) {
    logCall("AcquireNextImageKHR");
    if (sem && routeMode()) {
        std::lock_guard<std::mutex> lk(gObjLock);
        signal(sem, 1);  // the image is ready at once
    }
    gAcquires++;
    *idx = reinterpret_cast<Device*>(dev)->nextImage++ % 3;
    return VK_SUCCESS;
}
// The loader creates the driver's own surface from the headless create info.
std::atomic<int> gSurfaces{0};
VKAPI_ATTR VkResult VKAPI_CALL CreateHeadlessSurfaceEXT(VkInstance, const VkHeadlessSurfaceCreateInfoEXT*,
                                                        const VkAllocationCallbacks*, VkSurfaceKHR* out) {
    logCall("CreateHeadlessSurfaceEXT");
    auto* s = new (std::nothrow) uint64_t(0x5F);
    if (!s) return VK_ERROR_OUT_OF_HOST_MEMORY;
    gSurfaces++;
    *out = reinterpret_cast<VkSurfaceKHR>(s);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroySurfaceKHR(VkInstance, VkSurfaceKHR s, const VkAllocationCallbacks*) {
    logCall("DestroySurfaceKHR");
    if (!s) return;
    gSurfaces--;
    delete reinterpret_cast<uint64_t*>(s);
}
VKAPI_ATTR VkResult VKAPI_CALL QueuePresentKHR(VkQueue, const VkPresentInfoKHR*) {
    logCall("QueuePresentKHR");
    gPresents++;
    return kPresentResult;
}

#define FN(f) reinterpret_cast<PFN_vkVoidFunction>(f)
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetDeviceProcAddr(VkDevice, const char* n) {
    if (!std::strcmp(n, "vkGetDeviceProcAddr")) return FN(GetDeviceProcAddr);
    if (!std::strcmp(n, "vkDestroyDevice")) return FN(DestroyDevice);
    if (!std::strcmp(n, "vkGetDeviceQueue")) return FN(GetDeviceQueue);
    if (!std::strcmp(n, "vkGetDeviceQueue2")) return FN(GetDeviceQueue2);
    if (!std::strcmp(n, "vkQueueSubmit")) return FN(QueueSubmit);
    if (!std::strcmp(n, "vkQueueSubmit2")) return FN(QueueSubmit2);
    if (!std::strcmp(n, "vkCreateSwapchainKHR")) return FN(CreateSwapchainKHR);
    if (!std::strcmp(n, "vkDestroySwapchainKHR")) return FN(DestroySwapchainKHR);
    if (!std::strcmp(n, "vkGetSwapchainImagesKHR")) return FN(GetSwapchainImagesKHR);
    if (!std::strcmp(n, "vkAcquireNextImageKHR")) return FN(AcquireNextImageKHR);
    if (!std::strcmp(n, "vkQueuePresentKHR")) return FN(QueuePresentKHR);
    struct E {
        const char* n;
        PFN_vkVoidFunction f;
    };
    static const E route[] = {
        {"vkCreateSemaphore", FN(CreateSemaphore)},
        {"vkDestroySemaphore", FN(DestroySemaphore)},
        {"vkGetSemaphoreCounterValue", FN(GetSemaphoreCounterValue)},
        {"vkWaitSemaphores", FN(WaitSemaphores)},
        {"vkGetSemaphoreFdKHR", FN(GetSemaphoreFdKHR)},
        {"vkImportSemaphoreFdKHR", FN(ImportSemaphoreFdKHR)},
        {"vkCreateFence", FN(CreateFence)},
        {"vkDestroyFence", FN(DestroyFence)},
        {"vkWaitForFences", FN(WaitForFences)},
        {"vkResetFences", FN(ResetFences)},
        {"vkQueueWaitIdle", FN(QueueWaitIdle)},
        {"vkDeviceWaitIdle", FN(DeviceWaitIdle)},
        {"vkCreateCommandPool", FN(CreateCommandPool)},
        {"vkDestroyCommandPool", FN(DestroyCommandPool)},
        {"vkResetCommandPool", FN(ResetCommandPool)},
        {"vkAllocateCommandBuffers", FN(AllocateCommandBuffers)},
        {"vkFreeCommandBuffers", FN(FreeCommandBuffers)},
        {"vkBeginCommandBuffer", FN(BeginCommandBuffer)},
        {"vkEndCommandBuffer", FN(EndCommandBuffer)},
        {"vkResetCommandBuffer", FN(ResetCommandBuffer)},
        {"vkCreateImage", FN(CreateImage)},
        {"vkDestroyImage", FN(DestroyImage)},
        {"vkGetImageMemoryRequirements", FN(GetImageMemoryRequirements)},
        {"vkAllocateMemory", FN(AllocateMemory)},
        {"vkFreeMemory", FN(FreeMemory)},
        {"vkBindImageMemory", FN(BindImageMemory)},
    };
    for (const E& e : route)
        if (!std::strcmp(n, e.n)) return e.f;
    return nullptr;
}
PFN_vkVoidFunction instanceProc(const char* n) {
    struct E {
        const char* n;
        PFN_vkVoidFunction f;
    };
    static const E table[] = {
        {"vkEnumerateInstanceExtensionProperties", FN(EnumerateInstanceExtensionProperties)},
        {"vkEnumerateInstanceVersion", FN(EnumerateInstanceVersion)},
        {"vkCreateInstance", FN(CreateInstance)},
        {"vkDestroyInstance", FN(DestroyInstance)},
        {"vkEnumeratePhysicalDevices", FN(EnumeratePhysicalDevices)},
        {"vkGetPhysicalDeviceProperties", FN(GetPhysicalDeviceProperties)},
        {"vkGetPhysicalDeviceProperties2", FN(GetPhysicalDeviceProperties2)},
        {"vkGetPhysicalDeviceFeatures", FN(GetPhysicalDeviceFeatures)},
        {"vkGetPhysicalDeviceMemoryProperties", FN(GetPhysicalDeviceMemoryProperties)},
        {"vkGetPhysicalDeviceFormatProperties", FN(GetPhysicalDeviceFormatProperties)},
        {"vkGetPhysicalDeviceImageFormatProperties", FN(GetPhysicalDeviceImageFormatProperties)},
        {"vkGetPhysicalDeviceSparseImageFormatProperties", FN(GetPhysicalDeviceSparseImageFormatProperties)},
        {"vkEnumerateDeviceLayerProperties", FN(EnumerateDeviceLayerProperties)},
        {"vkGetPhysicalDeviceQueueFamilyProperties", FN(GetPhysicalDeviceQueueFamilyProperties)},
        {"vkEnumerateDeviceExtensionProperties", FN(EnumerateDeviceExtensionProperties)},
        {"vkCreateDevice", FN(CreateDevice)},
        {"vkGetDeviceProcAddr", FN(GetDeviceProcAddr)},
        {"vkDestroySurfaceKHR", FN(DestroySurfaceKHR)},
        {"vkCreateHeadlessSurfaceEXT", FN(CreateHeadlessSurfaceEXT)},
    };
    for (const E& e : table)
        if (!std::strcmp(n, e.n)) return e.f;
    return nullptr;
}

}  // namespace

O2G_EXPORT VKAPI_ATTR VkResult VKAPI_CALL vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t* pVersion) {
    if (*pVersion < 5) return VK_ERROR_INCOMPATIBLE_DRIVER;
    *pVersion = 5;
    return VK_SUCCESS;
}
O2G_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance, const char* n) {
    if (PFN_vkVoidFunction f = instanceProc(n)) return f;
    return GetDeviceProcAddr(VK_NULL_HANDLE, n);
}
O2G_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetPhysicalDeviceProcAddr(VkInstance, const char*) {
    return nullptr;
}

// For the load test: what reached the driver.
O2G_EXPORT int o2gFakeIcdPresents() { return gPresents.load(); }
O2G_EXPORT int o2gFakeIcdLiveDevices() { return gDevices.load(); }
O2G_EXPORT int o2gFakeIcdSubmits() { return gSubmits.load(); }
O2G_EXPORT int o2gFakeIcdLiveSwapchains() { return gSwapchains.load(); }
O2G_EXPORT int o2gFakeIcdAcquires() { return gAcquires.load(); }
O2G_EXPORT int o2gFakeIcdLiveSurfaces() { return gSurfaces.load(); }
O2G_EXPORT int o2gFakeIcdLiveSemaphores() { return gSemaphores.load(); }
O2G_EXPORT int o2gFakeIcdLiveFences() { return gFences.load(); }
O2G_EXPORT int o2gFakeIcdLiveCommandBuffers() { return gCmdBuffers.load(); }
O2G_EXPORT int o2gFakeIcdLivePools() { return gPools.load(); }
O2G_EXPORT int o2gFakeIcdLiveImages() { return gImages.load(); }
O2G_EXPORT int o2gFakeIcdLiveMemory() { return gMemory.load(); }
O2G_EXPORT int o2gFakeIcdBadWaits() { return gBadWaits.load(); }  // a wait not met when it ran, or a bad export
O2G_EXPORT int o2gFakeIcdQueueSubmits(int dev, int index) { return gQueueSubmits[dev & 3][index & 1].load(); }
O2G_EXPORT const char* o2gFakeIcdCallLog() {
    std::lock_guard<std::mutex> lk(gLogLock);
    static std::string copy;
    copy = gLog;
    return copy.c_str();
}
