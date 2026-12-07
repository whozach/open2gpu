// Open2GPU layer tests: a fake Vulkan driver (ICD) for the real loader.
// One CPU-only "physical device", one queue family; vkQueuePresentKHR only
// counts. Lets the load test run the system Vulkan loader with no GPU driver.
// With O2G_FAKE_ICD_ROUTE=1 it also has what the layer's submit routing needs
// (a second queue, VK_KHR_external_semaphore_fd, semaphores, fences, command
// buffers), and what the layer's frame link needs (Vulkan 1.3 with
// synchronization2, host-pointer import, buffers, copies); work "runs" at
// submit time and copies only count.
// For the layer probe (tools/layerprobe), each off unless set:
//   O2G_FAKE_ICD_PCI=<pci>,<pci>   VK_EXT_pci_bus_info with these addresses per GPU
//   O2G_FAKE_ICD_EXEC=1            recorded clears and copies (image to buffer, buffer to
//                                  image, image to image, buffer to buffer) run at submit;
//                                  an image is one colour (every texel the same), memory
//                                  of up to 64 MiB has bytes (device-local memory too, which
//                                  cannot be mapped), as has imported host memory;
//                                  swapchains allow transfer source. A command that
//                                  names an object of another device is not recorded and is
//                                  counted as misuse (o2gFakeIcdMisuse). Image layouts are
//                                  tracked per image as the commands run (an image starts in
//                                  its initial layout, a swapchain's in UNDEFINED): a barrier
//                                  whose old layout is neither UNDEFINED nor the image's, a
//                                  clear or copy naming another layout than the image's, and a
//                                  present of an image not in PRESENT_SRC_KHR count as misuse
//                                  too (and in o2gFakeIcdLayoutErrors).
//   O2G_FAKE_ICD_PRESENT_LOG=<file> (with EXEC) one line per presented image: its colour
//                                  as rrggbb and the misuse count so far
//   O2G_FAKE_ICD_CORRUPT=1         (with EXEC) copies write a wrong first byte (buffer to
//                                  buffer: only copies into device-local memory)
//   O2G_FAKE_ICD_TIMESTAMPS=1      (with EXEC) queues have 64-bit timestamps (period 1 ns):
//                                  a recorded timestamp is the host's steady clock when the
//                                  submit runs it; query results are ready after the submit
//   O2G_FAKE_ICD_LOSE_AT_SUBMIT=n  the n-th queue submit and every later one return
//                                  VK_ERROR_DEVICE_LOST
// With O2G_FAKE_ICD_ROUTE=1 it also has vkCmdO2gTestFutureCommand (does
// nothing): a command no Vulkan header knows, as a newer driver would have.
// SPDX-License-Identifier: MIT
#include <vulkan/vk_icd.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <new>
#include <map>
#include <string>
#include <utility>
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
bool envIs(const char* name, const char* v) {
    const char* e = std::getenv(name);
    return e && !std::strcmp(e, v);
}
bool execMode() { return envIs("O2G_FAKE_ICD_EXEC", "1"); }
bool timestampMode() { return execMode() && envIs("O2G_FAKE_ICD_TIMESTAMPS", "1"); }
// O2G_FAKE_ICD_PCI: "dddd:bb:dd.f,dddd:bb:dd.f" (GPU 0, GPU 1); false if unset or malformed
bool pciOf(int gpu, VkPhysicalDevicePCIBusInfoPropertiesEXT& out) {
    const char* v = std::getenv("O2G_FAKE_ICD_PCI");
    if (!v) return false;
    std::string l = v;
    size_t at = 0;
    for (int k = 0; k < gpu; ++k) {
        at = l.find(',', at);
        if (at == std::string::npos) return false;
        ++at;
    }
    unsigned d = 0, b = 0, dev = 0, f = 0;
    if (std::sscanf(l.c_str() + at, "%x:%x:%x.%x", &d, &b, &dev, &f) != 4) return false;
    out.pciDomain = d, out.pciBus = b, out.pciDevice = dev, out.pciFunction = f;
    return true;
}
uint32_t gpuCount() {
    const char* v = std::getenv("O2G_FAKE_ICD_GPUS");
    return (v && !std::strcmp(v, "2")) ? 2 : 1;
}
constexpr VkResult kPresentResult = VK_SUBOPTIMAL_KHR;  // the load test checks it comes back unchanged

const VkExtensionProperties kInstExts[] = {{"VK_KHR_surface", 25}, {"VK_EXT_headless_surface", 1}};
const VkExtensionProperties kDevExts[] = {{"VK_KHR_swapchain", 70}, {"VK_EXT_external_memory_host", 1},
                                         {"VK_KHR_external_semaphore_fd", 1}};
const VkExtensionProperties kPciExt = {"VK_EXT_pci_bus_info", 2};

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
    p->limits.timestampPeriod = timestampMode() ? 1.0f : 0.0f;  // TIMESTAMPS: nanoseconds
}
VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceProperties2(VkPhysicalDevice pd, VkPhysicalDeviceProperties2* p) {
    logCall("GetPhysicalDeviceProperties2");
    GetPhysicalDeviceProperties(pd, &p->properties);
    for (auto* s = static_cast<VkBaseOutStructure*>(p->pNext); s; s = s->pNext) {
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT)
            reinterpret_cast<VkPhysicalDeviceExternalMemoryHostPropertiesEXT*>(s)->minImportedHostPointerAlignment = 4096;
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PCI_BUS_INFO_PROPERTIES_EXT)
            pciOf(int(reinterpret_cast<DispObj*>(pd) - gPhys), *reinterpret_cast<VkPhysicalDevicePCIBusInfoPropertiesEXT*>(s));
    }
}
VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceFeatures(VkPhysicalDevice, VkPhysicalDeviceFeatures* f) {
    logCall("GetPhysicalDeviceFeatures"); *f = {}; }
bool routeMode();
// route mode: timeline semaphores and synchronization2 (what the link needs)
VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceFeatures2(VkPhysicalDevice, VkPhysicalDeviceFeatures2* f) {
    logCall("GetPhysicalDeviceFeatures2");
    f->features = {};
    for (auto* s = static_cast<VkBaseOutStructure*>(f->pNext); s; s = s->pNext) {
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES)
            reinterpret_cast<VkPhysicalDeviceSynchronization2Features*>(s)->synchronization2 = routeMode();
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES)
            reinterpret_cast<VkPhysicalDeviceTimelineSemaphoreFeatures*>(s)->timelineSemaphore = routeMode();
    }
}
VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceExternalSemaphoreProperties(VkPhysicalDevice,
                                                                        const VkPhysicalDeviceExternalSemaphoreInfo* in,
                                                                        VkExternalSemaphoreProperties* out) {
    logCall("GetPhysicalDeviceExternalSemaphoreProperties");
    const bool fd = routeMode() && in->handleType == VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
    out->exportFromImportedHandleTypes = fd ? VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT : 0;
    out->compatibleHandleTypes = fd ? VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT : 0;
    out->externalSemaphoreFeatures =
        fd ? VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT : 0;
}
VKAPI_ATTR VkResult VKAPI_CALL GetPhysicalDeviceSurfaceCapabilitiesKHR(VkPhysicalDevice, VkSurfaceKHR,
                                                                       VkSurfaceCapabilitiesKHR* c) {
    logCall("GetPhysicalDeviceSurfaceCapabilitiesKHR");
    *c = {};
    c->minImageCount = 2;
    c->maxImageCount = 3;
    c->currentExtent = {640, 360};
    c->minImageExtent = {1, 1};
    c->maxImageExtent = {4096, 4096};
    c->maxImageArrayLayers = 1;
    c->supportedTransforms = c->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    c->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    c->supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                             (execMode() ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL GetPhysicalDeviceSurfaceSupportKHR(VkPhysicalDevice, uint32_t, VkSurfaceKHR, VkBool32* s) {
    logCall("GetPhysicalDeviceSurfaceSupportKHR");
    *s = VK_TRUE;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL GetPhysicalDeviceSurfaceFormatsKHR(VkPhysicalDevice, VkSurfaceKHR, uint32_t* n,
                                                                 VkSurfaceFormatKHR* f) {
    logCall("GetPhysicalDeviceSurfaceFormatsKHR");
    const VkSurfaceFormatKHR fmts[] = {{VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR},
                                       {VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR}};
    return fill(fmts, 2, n, f);
}
VKAPI_ATTR VkResult VKAPI_CALL GetPhysicalDeviceSurfacePresentModesKHR(VkPhysicalDevice, VkSurfaceKHR, uint32_t* n,
                                                                      VkPresentModeKHR* m) {
    logCall("GetPhysicalDeviceSurfacePresentModesKHR");
    const VkPresentModeKHR modes[] = {VK_PRESENT_MODE_FIFO_KHR};
    return fill(modes, 1, n, m);
}
VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceMemoryProperties(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties* m) {
    logCall("GetPhysicalDeviceMemoryProperties");
    *m = {};
    if (routeMode()) {  // a device-local type, and a host one (for imported host memory)
        m->memoryTypeCount = 2;
        m->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        m->memoryTypes[1].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        m->memoryTypes[1].heapIndex = 1;
        m->memoryHeapCount = 2;
        m->memoryHeaps[0].size = 1ull << 30;
        m->memoryHeaps[0].flags = VK_MEMORY_HEAP_DEVICE_LOCAL_BIT;
        m->memoryHeaps[1].size = 1ull << 30;
    }
}
VKAPI_ATTR void VKAPI_CALL GetPhysicalDeviceMemoryProperties2(VkPhysicalDevice pd, VkPhysicalDeviceMemoryProperties2* m) {
    GetPhysicalDeviceMemoryProperties(pd, &m->memoryProperties);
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
    q.timestampValidBits = timestampMode() ? 64 : 0;
    fill(&q, 1, n, p);
}
VKAPI_ATTR VkResult VKAPI_CALL EnumerateDeviceExtensionProperties(VkPhysicalDevice, const char* layer, uint32_t* n,
                                                                  VkExtensionProperties* p) {
    logCall("EnumerateDeviceExtensionProperties");
    if (layer) return VK_ERROR_LAYER_NOT_PRESENT;
    VkPhysicalDevicePCIBusInfoPropertiesEXT bus{};
    if (!pciOf(0, bus)) return fill(kDevExts, routeMode() ? 3 : 2, n, p);
    std::vector<VkExtensionProperties> all(kDevExts, kDevExts + (routeMode() ? 3 : 2));
    all.push_back(kPciExt);
    return fill(all.data(), uint32_t(all.size()), n, p);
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
// ---- EXEC mode: recorded clears and image-to-buffer copies run at submit ----------
// Only swapchain images hold a colour (set by a clear); only memory the fake
// allocated itself (not imported host memory) has bytes behind it.
struct Op {
    enum Kind { Clear, ToBuffer, FromBuffer, ImageToImage, BufferToBuffer, Timestamp, QueryReset, Fill, Update, Layout } kind = Clear;
    uint64_t image = 0;   // the cleared image, the copy's image, or the destination of ImageToImage
    uint64_t source = 0;  // ImageToImage: the source image
    float colour[4] = {};
    uint64_t buffer = 0;
    VkBufferImageCopy region{};
    uint64_t dstBuffer = 0;  // BufferToBuffer: buffer -> dstBuffer
    VkBufferCopy copy{};
    uint64_t pool = 0;       // Timestamp, QueryReset: the query pool
    uint32_t query = 0, count = 0;
    VkDeviceSize offset = 0, size = 0;  // Fill, Update: the range of `buffer` (size VK_WHOLE_SIZE: to its end)
    uint32_t value = 0;                 // Fill: the 4-byte word
    std::vector<uint8_t> bytes;         // Update: the bytes (copied when recorded, as the API does)
    // the layout the command names for image (Layout: the barrier's new layout) and for source
    // (Layout: the barrier's old layout)
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED, sourceLayout = VK_IMAGE_LAYOUT_UNDEFINED;
};
std::map<const void*, std::vector<Op>> gOps;             // per command buffer (under gObjLock)
std::map<uint64_t, std::array<uint8_t, 4>> gImageBytes;            // swapchain image -> its texel bytes
std::map<uint64_t, bool> gImageBgra;                     // swapchain image -> B8G8R8A8
std::map<uint64_t, std::vector<uint8_t>> gBacking;       // memory -> bytes
std::map<uint64_t, std::vector<std::pair<bool, uint64_t>>> gQueries;  // TIMESTAMPS: pool -> (written, value)
std::map<uint64_t, bool> gDeviceLocalMem;                // backed memory that cannot be mapped (device-local)
std::map<uint64_t, VkDeviceSize> gBufferSize;            // buffer -> size
std::map<uint64_t, std::pair<uint64_t, VkDeviceSize>> gBufferBind;  // buffer -> memory, offset
std::map<uint64_t, std::pair<uint8_t*, VkDeviceSize>> gHostMem;  // imported host memory -> its bytes
std::map<uint64_t, int> gOwner;                          // object -> the device (creation order) it belongs to
std::map<uint64_t, bool> gBufferHostOk;                  // buffer -> created for host-allocation imports
std::atomic<int> gBadBinds{0};                           // binds the API forbids (counted as misuse too)
std::atomic<int> gMisuse{0};                             // commands that named another device's object
uint64_t hkey(const void* p) { return reinterpret_cast<uint64_t>(p); }
std::map<uint64_t, VkImageLayout> gLayout;               // image -> its layout as the commands ran
std::atomic<int> gLayoutErrors{0};                       // commands and presents in the wrong layout
// EXEC: a command or present uses img in layout `want` (caller holds gObjLock).
void layoutUse(uint64_t img, VkImageLayout want) {
    auto it = gLayout.find(img);
    if (it == gLayout.end() || it->second == want) return;
    gLayoutErrors++;
    gMisuse++;
}
// EXEC: one image barrier, recorded to run at submit (caller holds gObjLock).
void recordLayout(const void* cb, VkImage img, VkImageLayout from, VkImageLayout to) {
    Op op;
    op.kind = Op::Layout;
    op.image = hkey(img);
    op.sourceLayout = from;
    op.layout = to;
    gOps[cb].push_back(op);
}
// The bytes behind a memory object (allocated by the fake, or imported host memory); null if none.
uint8_t* memBytes(uint64_t m, VkDeviceSize& size) {
    auto b = gBacking.find(m);
    if (b != gBacking.end()) return size = b->second.size(), b->second.data();
    auto h = gHostMem.find(m);
    if (h != gHostMem.end()) return size = h->second.second, h->second.first;
    return size = 0, nullptr;
}
// EXEC: every object a command names belongs to the command buffer's device (caller holds gObjLock).
bool sameDevice(const void* cb, std::initializer_list<uint64_t> objs) {
    auto c = gOwner.find(hkey(cb));
    if (c == gOwner.end()) return true;
    for (uint64_t o : objs) {
        auto it = gOwner.find(o);
        if (it != gOwner.end() && it->second != c->second) {
            gMisuse++;
            return false;
        }
    }
    return true;
}
uint8_t unorm8(float f) { return uint8_t(f <= 0 ? 0 : f >= 1 ? 255 : int(f * 255.0f + 0.5f)); }
void runOps(VkCommandBuffer cb) {
    auto it = gOps.find(cb);
    if (it == gOps.end()) return;
    for (const Op& op : it->second) {
        if (op.kind == Op::Layout) {  // UNDEFINED as the old layout discards: any layout is fine
            auto l = gLayout.find(op.image);
            if (l == gLayout.end()) continue;
            if (op.sourceLayout != VK_IMAGE_LAYOUT_UNDEFINED && op.sourceLayout != l->second) gLayoutErrors++, gMisuse++;
            l->second = op.layout;
            continue;
        }
        if (op.kind == Op::Clear || op.kind == Op::ToBuffer || op.kind == Op::FromBuffer) layoutUse(op.image, op.layout);
        if (op.kind == Op::ImageToImage) layoutUse(op.source, op.sourceLayout), layoutUse(op.image, op.layout);
        if (op.kind == Op::Clear) {
            auto f = gImageBgra.find(op.image);
            if (f == gImageBgra.end()) continue;
            uint8_t* px = gImageBytes[op.image].data();
            const uint8_t r = unorm8(op.colour[0]), g = unorm8(op.colour[1]), b = unorm8(op.colour[2]);
            px[0] = f->second ? b : r, px[1] = g, px[2] = f->second ? r : b, px[3] = unorm8(op.colour[3]);
            continue;
        }
        if (op.kind == Op::ImageToImage) {
            auto src = gImageBytes.find(op.source), dst = gImageBytes.find(op.image);
            if (src != gImageBytes.end() && dst != gImageBytes.end()) dst->second = src->second;
            continue;
        }
        if (op.kind == Op::Timestamp || op.kind == Op::QueryReset) {
            auto q = gQueries.find(op.pool);
            if (q == gQueries.end()) continue;
            const uint64_t now = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                              std::chrono::steady_clock::now().time_since_epoch()).count());
            for (uint32_t i = op.query; i < op.query + (op.kind == Op::Timestamp ? 1 : op.count) && i < q->second.size(); ++i)
                q->second[i] = op.kind == Op::Timestamp ? std::make_pair(true, now) : std::make_pair(false, uint64_t(0));
            continue;
        }
        if (op.kind == Op::Fill || op.kind == Op::Update) {  // bytes into a buffer whose memory has bytes
            auto b = gBufferBind.find(op.buffer);
            auto bs = gBufferSize.find(op.buffer);
            if (b == gBufferBind.end() || bs == gBufferSize.end() || op.offset > bs->second) continue;
            VkDeviceSize ms = 0;
            uint8_t* m = memBytes(b->second.first, ms);
            VkDeviceSize n = op.kind == Op::Update ? op.bytes.size()
                             : op.size == VK_WHOLE_SIZE ? (bs->second - op.offset) & ~VkDeviceSize(3) : op.size;
            n = std::min(n, bs->second - op.offset);
            const VkDeviceSize at = b->second.second + op.offset;
            if (!m || at + n > ms) continue;
            if (op.kind == Op::Update) std::memcpy(m + at, op.bytes.data(), size_t(n));
            else
                for (VkDeviceSize i = 0; i + 4 <= n; i += 4) std::memcpy(m + at + i, &op.value, 4);
            continue;
        }
        if (op.kind == Op::BufferToBuffer) {  // bytes between two buffers whose memory has bytes
            auto sb = gBufferBind.find(op.buffer), db = gBufferBind.find(op.dstBuffer);
            if (sb == gBufferBind.end() || db == gBufferBind.end()) continue;
            VkDeviceSize ss = 0, ds = 0;
            uint8_t* sm = memBytes(sb->second.first, ss);
            uint8_t* dm = memBytes(db->second.first, ds);
            const VkDeviceSize so = sb->second.second + op.copy.srcOffset, dO = db->second.second + op.copy.dstOffset;
            if (!sm || !dm || so + op.copy.size > ss || dO + op.copy.size > ds) continue;
            std::memmove(dm + dO, sm + so, size_t(op.copy.size));
            // CORRUPT: a copy into device-local memory comes out wrong (its first byte)
            if (envIs("O2G_FAKE_ICD_CORRUPT", "1") && op.copy.size && gDeviceLocalMem.count(db->second.first)) dm[dO] ^= 0x40;
            continue;
        }
        auto img = gImageBytes.find(op.image);
        auto bind = gBufferBind.find(op.buffer);
        if (img == gImageBytes.end() || bind == gBufferBind.end()) continue;
        VkDeviceSize size = 0;
        uint8_t* mem = memBytes(bind->second.first, size);
        if (!mem) continue;
        const VkDeviceSize start = bind->second.second + op.region.bufferOffset;
        if (op.kind == Op::FromBuffer) {  // the image takes the first texel's bytes
            if (start + 4 <= size) std::memcpy(img->second.data(), mem + start, 4);
            continue;
        }
        uint8_t texel[4];
        std::memcpy(texel, img->second.data(), 4);
        if (envIs("O2G_FAKE_ICD_CORRUPT", "1")) texel[0] ^= 0x40;
        const VkDeviceSize texels = VkDeviceSize(op.region.imageExtent.width) * op.region.imageExtent.height;
        for (VkDeviceSize t = 0; t < texels && start + 4 * t + 4 <= size; ++t) std::memcpy(mem + start + 4 * t, texel, 4);
    }
}
std::atomic<int> gLostSubmits{0};
bool loseThisSubmit() {  // O2G_FAKE_ICD_LOSE_AT_SUBMIT=n: the n-th submit (1-based) and later
    const char* v = std::getenv("O2G_FAKE_ICD_LOSE_AT_SUBMIT");
    if (!v || std::atoi(v) <= 0 || gSubmits.load() < std::atoi(v)) return false;
    gLostSubmits++;
    return true;
}
VKAPI_ATTR VkResult VKAPI_CALL QueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo* si, VkFence fence) {
    logCall("QueueSubmit");
    gSubmits++;
    if (loseThisSubmit()) return VK_ERROR_DEVICE_LOST;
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
        for (uint32_t k = 0; k < si[i].commandBufferCount; ++k) runOps(si[i].pCommandBuffers[k]);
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
int ownerId(VkDevice dev);
VKAPI_ATTR VkResult VKAPI_CALL AllocateCommandBuffers(VkDevice dev, const VkCommandBufferAllocateInfo* ai,
                                                      VkCommandBuffer* out) {
    logCall("AllocateCommandBuffers");
    auto* pool = reinterpret_cast<Pool*>(ai->commandPool);
    for (uint32_t i = 0; i < ai->commandBufferCount; ++i) {
        DispObj* o = newDisp();
        if (!o) return VK_ERROR_OUT_OF_HOST_MEMORY;
        pool->cbs.push_back(o);
        out[i] = reinterpret_cast<VkCommandBuffer>(o);
        if (execMode()) {
            std::lock_guard<std::mutex> lk(gObjLock);
            gOwner[hkey(o)] = ownerId(dev);
        }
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
int ownerId(VkDevice dev) { return reinterpret_cast<Device*>(dev)->id; }
VKAPI_ATTR VkResult VKAPI_CALL CreateImage(VkDevice dev, const VkImageCreateInfo* ci, const VkAllocationCallbacks*,
                                           VkImage* out) {
    logCall("CreateImage");
    auto* i = new (std::nothrow) uint64_t(0x1E);
    if (!i) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (execMode()) {  // every image holds a colour (one for all its texels)
        std::lock_guard<std::mutex> lk(gObjLock);
        gImageBytes[hkey(i)] = {0, 0, 0, 0};
        gImageBgra[hkey(i)] = ci && ci->format == VK_FORMAT_B8G8R8A8_UNORM;
        gOwner[hkey(i)] = ownerId(dev);
        gLayout[hkey(i)] = ci ? ci->initialLayout : VK_IMAGE_LAYOUT_UNDEFINED;
    }
    gImages++;
    *out = reinterpret_cast<VkImage>(i);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyImage(VkDevice, VkImage i, const VkAllocationCallbacks*) {
    logCall("DestroyImage");
    if (!i) return;
    gImages--;
    {
        std::lock_guard<std::mutex> lk(gObjLock);
        gImageBytes.erase(hkey(i));
        gImageBgra.erase(hkey(i));
        gOwner.erase(hkey(i));
        gLayout.erase(hkey(i));
    }
    delete reinterpret_cast<uint64_t*>(i);
}
VKAPI_ATTR void VKAPI_CALL GetImageMemoryRequirements(VkDevice, VkImage, VkMemoryRequirements* r) {
    *r = {};
    r->size = 4096;
    r->alignment = 256;
    r->memoryTypeBits = 1;
}
std::atomic<int> gHostImportsSeen{0};
VKAPI_ATTR VkResult VKAPI_CALL AllocateMemory(VkDevice dev, const VkMemoryAllocateInfo* ai, const VkAllocationCallbacks*,
                                              VkDeviceMemory* out) {
    logCall("AllocateMemory");
    for (auto* p = static_cast<const VkBaseInStructure*>(ai->pNext); p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT) {
            if (ai->memoryTypeIndex != 1) return VK_ERROR_INVALID_EXTERNAL_HANDLE;
            gHostImportsSeen++;
        }
    auto* m = new (std::nothrow) uint64_t(0x3E);  // no backing: nothing maps or reads it (EXEC: see below)
    if (!m) return VK_ERROR_OUT_OF_HOST_MEMORY;
    const VkImportMemoryHostPointerInfoEXT* imported = nullptr;
    for (auto* p = static_cast<const VkBaseInStructure*>(ai->pNext); p; p = p->pNext)
        if (p->sType == VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT)
            imported = reinterpret_cast<const VkImportMemoryHostPointerInfoEXT*>(p);
    if (execMode()) {
        std::lock_guard<std::mutex> lk(gObjLock);
        gOwner[hkey(m)] = ownerId(dev);
        if (imported)  // its bytes are the host memory (both devices see the same bytes)
            gHostMem[hkey(m)] = {static_cast<uint8_t*>(imported->pHostPointer), ai->allocationSize};
        else if (ai->allocationSize <= (64u << 20)) {
            gBacking[hkey(m)].assign(size_t(ai->allocationSize), 0);
            if (ai->memoryTypeIndex != 1) gDeviceLocalMem[hkey(m)] = true;
        }
    }
    gMemory++;
    *out = reinterpret_cast<VkDeviceMemory>(m);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL FreeMemory(VkDevice, VkDeviceMemory m, const VkAllocationCallbacks*) {
    logCall("FreeMemory");
    if (!m) return;
    gMemory--;
    {
        std::lock_guard<std::mutex> lk(gObjLock);
        gBacking.erase(hkey(m));
        gDeviceLocalMem.erase(hkey(m));
        gHostMem.erase(hkey(m));
        gOwner.erase(hkey(m));
    }
    delete reinterpret_cast<uint64_t*>(m);
}
void checkBind(VkDevice dev, uint64_t obj, uint64_t mem, bool hostOk);
VKAPI_ATTR VkResult VKAPI_CALL BindImageMemory(VkDevice dev, VkImage i, VkDeviceMemory m, VkDeviceSize) {
    logCall("BindImageMemory");
    if (execMode()) {  // no image here is made for host-allocation imports
        std::lock_guard<std::mutex> lk(gObjLock);
        checkBind(dev, hkey(i), hkey(m), false);
    }
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL BeginCommandBuffer(VkCommandBuffer cb, const VkCommandBufferBeginInfo*) {
    logCall("BeginCommandBuffer");
    if (execMode()) {
        std::lock_guard<std::mutex> lk(gObjLock);
        gOps.erase(cb);
    }
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL EndCommandBuffer(VkCommandBuffer) {
    logCall("EndCommandBuffer");
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL ResetCommandBuffer(VkCommandBuffer cb, VkCommandBufferResetFlags) {
    logCall("ResetCommandBuffer");
    if (execMode()) {
        std::lock_guard<std::mutex> lk(gObjLock);
        gOps.erase(cb);
    }
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL QueueSubmit2(VkQueue q, uint32_t n, const VkSubmitInfo2* si, VkFence fence) {
    logCall("QueueSubmit2");
    gSubmits++;
    if (loseThisSubmit()) return VK_ERROR_DEVICE_LOST;
    if (!routeMode()) return VK_SUCCESS;
    auto* qo = reinterpret_cast<QueueObj*>(q);
    gQueueSubmits[qo->dev][qo->index]++;
    std::lock_guard<std::mutex> lk(gObjLock);
    for (uint32_t i = 0; i < n; ++i) {
        for (uint32_t k = 0; k < si[i].waitSemaphoreInfoCount; ++k)
            if (!waitOk(si[i].pWaitSemaphoreInfos[k].semaphore, si[i].pWaitSemaphoreInfos[k].value)) gBadWaits++;
        for (uint32_t k = 0; k < si[i].commandBufferInfoCount; ++k) runOps(si[i].pCommandBufferInfos[k].commandBuffer);
        for (uint32_t k = 0; k < si[i].signalSemaphoreInfoCount; ++k)
            signal(si[i].pSignalSemaphoreInfos[k].semaphore, si[i].pSignalSemaphoreInfos[k].value);
    }
    if (fence) *reinterpret_cast<int*>(fence) = 1;
    return VK_SUCCESS;
}
// ---- route mode: what the frame link records and allocates ----------------
std::atomic<int> gBuffers{0}, gQueryPools{0}, gCopiesOut{0}, gCopiesIn{0}, gBarriers2{0};
VKAPI_ATTR VkResult VKAPI_CALL GetFenceStatus(VkDevice, VkFence f) {
    std::lock_guard<std::mutex> lk(gObjLock);
    return *reinterpret_cast<int*>(f) ? VK_SUCCESS : VK_NOT_READY;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateBuffer(VkDevice dev, const VkBufferCreateInfo* ci, const VkAllocationCallbacks*,
                                            VkBuffer* out) {
    logCall("CreateBuffer");
    auto* b = new (std::nothrow) uint64_t(0xB0);
    if (!b) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (execMode()) {
        std::lock_guard<std::mutex> lk(gObjLock);
        gBufferSize[hkey(b)] = ci->size;
        gOwner[hkey(b)] = ownerId(dev);
        bool hostOk = false;
        for (auto* p = static_cast<const VkBaseInStructure*>(ci->pNext); p; p = p->pNext)
            if (p->sType == VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO)
                hostOk = hostOk || (reinterpret_cast<const VkExternalMemoryBufferCreateInfo*>(p)->handleTypes &
                                    VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT);
        gBufferHostOk[hkey(b)] = hostOk;
    }
    gBuffers++;
    *out = reinterpret_cast<VkBuffer>(b);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyBuffer(VkDevice, VkBuffer b, const VkAllocationCallbacks*) {
    logCall("DestroyBuffer");
    if (!b) return;
    gBuffers--;
    {
        std::lock_guard<std::mutex> lk(gObjLock);
        gBufferSize.erase(hkey(b));
        gBufferBind.erase(hkey(b));
        gBufferHostOk.erase(hkey(b));
        gOwner.erase(hkey(b));
    }
    delete reinterpret_cast<uint64_t*>(b);
}
VKAPI_ATTR void VKAPI_CALL GetBufferMemoryRequirements(VkDevice, VkBuffer b, VkMemoryRequirements* r) {
    *r = {};
    r->size = 4096;
    if (execMode()) {
        std::lock_guard<std::mutex> lk(gObjLock);
        auto it = gBufferSize.find(hkey(b));
        if (it != gBufferSize.end() && it->second > r->size) r->size = (it->second + 255) & ~VkDeviceSize(255);
    }
    r->alignment = 256;
    r->memoryTypeBits = 3;
}
// EXEC: a bind the API forbids is counted as misuse: an object of another device, or imported
// host memory under a buffer not created for that handle type (VUID-vkBindBufferMemory-memory-02985).
void checkBind(VkDevice dev, uint64_t obj, uint64_t mem, bool hostOk) {
    auto o = gOwner.find(obj), m = gOwner.find(mem);
    const int d = ownerId(dev);
    const bool bad = (o != gOwner.end() && o->second != d) || (m != gOwner.end() && m->second != d) ||
                     (gHostMem.count(mem) && !hostOk);
    if (bad) gBadBinds++, gMisuse++;
}
VKAPI_ATTR VkResult VKAPI_CALL BindBufferMemory(VkDevice dev, VkBuffer b, VkDeviceMemory m, VkDeviceSize off) {
    logCall("BindBufferMemory");
    if (execMode()) {
        std::lock_guard<std::mutex> lk(gObjLock);
        checkBind(dev, hkey(b), hkey(m), gBufferHostOk[hkey(b)]);
        gBufferBind[hkey(b)] = {hkey(m), off};
    }
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL MapMemory(VkDevice, VkDeviceMemory m, VkDeviceSize off, VkDeviceSize, VkMemoryMapFlags,
                                         void** out) {
    logCall("MapMemory");
    std::lock_guard<std::mutex> lk(gObjLock);
    auto h = gHostMem.find(hkey(m));
    if (h != gHostMem.end()) {  // imported host memory: its own pages
        if (off > h->second.second) return VK_ERROR_MEMORY_MAP_FAILED;
        *out = h->second.first + off;
        return VK_SUCCESS;
    }
    auto it = gBacking.find(hkey(m));
    if (it == gBacking.end() || off > it->second.size() || gDeviceLocalMem.count(hkey(m))) return VK_ERROR_MEMORY_MAP_FAILED;
    *out = it->second.data() + off;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL UnmapMemory(VkDevice, VkDeviceMemory) { logCall("UnmapMemory"); }
VKAPI_ATTR void VKAPI_CALL CmdPipelineBarrier(VkCommandBuffer cb, VkPipelineStageFlags, VkPipelineStageFlags,
                                              VkDependencyFlags, uint32_t, const VkMemoryBarrier*, uint32_t nb,
                                              const VkBufferMemoryBarrier* bb, uint32_t ni, const VkImageMemoryBarrier* ib) {
    logCall("CmdPipelineBarrier");
    if (!execMode()) return;
    std::lock_guard<std::mutex> lk(gObjLock);
    for (uint32_t i = 0; i < nb; ++i) sameDevice(cb, {hkey(bb[i].buffer)});
    for (uint32_t i = 0; i < ni; ++i)
        if (sameDevice(cb, {hkey(ib[i].image)})) recordLayout(cb, ib[i].image, ib[i].oldLayout, ib[i].newLayout);
}
VKAPI_ATTR void VKAPI_CALL CmdClearColorImage(VkCommandBuffer cb, VkImage img, VkImageLayout layout, const VkClearColorValue* c,
                                              uint32_t, const VkImageSubresourceRange*) {
    logCall("CmdClearColorImage");
    if (!execMode()) return;
    std::lock_guard<std::mutex> lk(gObjLock);
    if (!sameDevice(cb, {hkey(img)})) return;
    Op op;
    op.kind = Op::Clear;
    op.image = hkey(img);
    op.layout = layout;
    std::memcpy(op.colour, c->float32, sizeof op.colour);
    gOps[cb].push_back(op);
}
VKAPI_ATTR VkResult VKAPI_CALL GetMemoryHostPointerPropertiesEXT(VkDevice, VkExternalMemoryHandleTypeFlagBits t,
                                                                  const void* p, VkMemoryHostPointerPropertiesEXT* out) {
    logCall("GetMemoryHostPointerPropertiesEXT");
    if (t != VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT || (reinterpret_cast<uintptr_t>(p) & 4095))
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    out->memoryTypeBits = 2;  // the host type
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL CreateQueryPool(VkDevice, const VkQueryPoolCreateInfo* ci, const VkAllocationCallbacks*,
                                               VkQueryPool* out) {
    logCall("CreateQueryPool");
    auto* q = new (std::nothrow) uint64_t(0x90);
    if (!q) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (timestampMode()) {
        std::lock_guard<std::mutex> lk(gObjLock);
        gQueries[hkey(q)].assign(ci->queryCount, {false, 0});
    }
    gQueryPools++;
    *out = reinterpret_cast<VkQueryPool>(q);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL DestroyQueryPool(VkDevice, VkQueryPool q, const VkAllocationCallbacks*) {
    logCall("DestroyQueryPool");
    if (!q) return;
    {
        std::lock_guard<std::mutex> lk(gObjLock);
        gQueries.erase(hkey(q));
    }
    gQueryPools--;
    delete reinterpret_cast<uint64_t*>(q);
}
VKAPI_ATTR void VKAPI_CALL ResetQueryPool(VkDevice, VkQueryPool, uint32_t, uint32_t) {}
VKAPI_ATTR VkResult VKAPI_CALL GetQueryPoolResults(VkDevice, VkQueryPool pool, uint32_t first, uint32_t count,
                                                   size_t size, void* data, VkDeviceSize stride, VkQueryResultFlags flags) {
    std::lock_guard<std::mutex> lk(gObjLock);
    auto q = gQueries.find(hkey(pool));
    if (q == gQueries.end() || !(flags & VK_QUERY_RESULT_64_BIT) || first + count > q->second.size() ||
        size < (count ? (count - 1) * stride + 8 : 0))
        return VK_NOT_READY;
    for (uint32_t i = 0; i < count; ++i)
        if (!q->second[first + i].first) return VK_NOT_READY;
    for (uint32_t i = 0; i < count; ++i)
        std::memcpy(static_cast<uint8_t*>(data) + i * stride, &q->second[first + i].second, 8);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL CmdResetQueryPool(VkCommandBuffer cb, VkQueryPool pool, uint32_t first, uint32_t count) {
    if (!timestampMode()) return;
    std::lock_guard<std::mutex> lk(gObjLock);
    Op op;
    op.kind = Op::QueryReset;
    op.pool = hkey(pool);
    op.query = first;
    op.count = count;
    gOps[cb].push_back(op);
}
VKAPI_ATTR VkResult VKAPI_CALL CreateImageView(VkDevice, const VkImageViewCreateInfo*, const VkAllocationCallbacks*,
                                               VkImageView*) {
    return VK_ERROR_OUT_OF_HOST_MEMORY;  // nothing in the link makes views
}
VKAPI_ATTR void VKAPI_CALL DestroyImageView(VkDevice, VkImageView, const VkAllocationCallbacks*) {}
VKAPI_ATTR void VKAPI_CALL CmdWriteTimestamp(VkCommandBuffer cb, VkPipelineStageFlagBits, VkQueryPool pool, uint32_t query) {
    if (!timestampMode()) return;
    std::lock_guard<std::mutex> lk(gObjLock);
    Op op;
    op.kind = Op::Timestamp;
    op.pool = hkey(pool);
    op.query = query;
    gOps[cb].push_back(op);
}
VKAPI_ATTR void VKAPI_CALL CmdPipelineBarrier2(VkCommandBuffer cb, const VkDependencyInfo* di) {
    logCall("CmdPipelineBarrier2");
    gBarriers2++;
    if (!execMode() || !di) return;
    std::lock_guard<std::mutex> lk(gObjLock);
    for (uint32_t i = 0; i < di->bufferMemoryBarrierCount; ++i) sameDevice(cb, {hkey(di->pBufferMemoryBarriers[i].buffer)});
    for (uint32_t i = 0; i < di->imageMemoryBarrierCount; ++i) {
        const VkImageMemoryBarrier2& b = di->pImageMemoryBarriers[i];
        if (sameDevice(cb, {hkey(b.image)})) recordLayout(cb, b.image, b.oldLayout, b.newLayout);
    }
}
VKAPI_ATTR void VKAPI_CALL CmdCopyImageToBuffer(VkCommandBuffer cb, VkImage img, VkImageLayout layout, VkBuffer buf, uint32_t n,
                                                const VkBufferImageCopy* regions) {
    logCall("CmdCopyImageToBuffer");
    gCopiesOut++;
    if (!execMode()) return;
    std::lock_guard<std::mutex> lk(gObjLock);
    if (!sameDevice(cb, {hkey(img), hkey(buf)})) return;
    for (uint32_t i = 0; i < n; ++i) {
        Op op;
        op.kind = Op::ToBuffer;
        op.image = hkey(img);
        op.layout = layout;
        op.buffer = hkey(buf);
        op.region = regions[i];
        gOps[cb].push_back(op);
    }
}
VKAPI_ATTR void VKAPI_CALL CmdCopyBufferToImage(VkCommandBuffer cb, VkBuffer buf, VkImage img, VkImageLayout layout,
                                                uint32_t n, const VkBufferImageCopy* regions) {
    logCall("CmdCopyBufferToImage");
    gCopiesIn++;
    if (!execMode()) return;
    std::lock_guard<std::mutex> lk(gObjLock);
    if (!sameDevice(cb, {hkey(img), hkey(buf)})) return;
    for (uint32_t i = 0; i < n; ++i) {
        Op op;
        op.kind = Op::FromBuffer;
        op.image = hkey(img);
        op.layout = layout;
        op.buffer = hkey(buf);
        op.region = regions[i];
        gOps[cb].push_back(op);
    }
}
VKAPI_ATTR void VKAPI_CALL CmdCopyImage(VkCommandBuffer cb, VkImage src, VkImageLayout srcLayout, VkImage dst,
                                        VkImageLayout dstLayout,
                                        uint32_t n, const VkImageCopy*) {
    logCall("CmdCopyImage");
    if (!execMode() || n == 0) return;
    std::lock_guard<std::mutex> lk(gObjLock);
    if (!sameDevice(cb, {hkey(src), hkey(dst)})) return;
    Op op;
    op.kind = Op::ImageToImage;
    op.source = hkey(src);
    op.image = hkey(dst);
    op.sourceLayout = srcLayout;
    op.layout = dstLayout;
    gOps[cb].push_back(op);
}
VKAPI_ATTR void VKAPI_CALL CmdO2gTestFutureCommand(VkCommandBuffer) { logCall("CmdO2gTestFutureCommand"); }
VKAPI_ATTR void VKAPI_CALL CmdCopyBuffer(VkCommandBuffer cb, VkBuffer src, VkBuffer dst, uint32_t n, const VkBufferCopy* r) {
    logCall("CmdCopyBuffer");
    if (!execMode()) return;
    std::lock_guard<std::mutex> lk(gObjLock);
    if (!sameDevice(cb, {hkey(src), hkey(dst)})) return;
    for (uint32_t i = 0; i < n; ++i) {
        Op op;
        op.kind = Op::BufferToBuffer;
        op.buffer = hkey(src);
        op.dstBuffer = hkey(dst);
        op.copy = r[i];
        gOps[cb].push_back(op);
    }
}
VKAPI_ATTR void VKAPI_CALL CmdFillBuffer(VkCommandBuffer cb, VkBuffer dst, VkDeviceSize off, VkDeviceSize size,
                                         uint32_t value) {
    logCall("CmdFillBuffer");
    if (!execMode()) return;
    std::lock_guard<std::mutex> lk(gObjLock);
    if (!sameDevice(cb, {hkey(dst)})) return;
    Op op;
    op.kind = Op::Fill;
    op.buffer = hkey(dst);
    op.offset = off;
    op.size = size;
    op.value = value;
    gOps[cb].push_back(op);
}
VKAPI_ATTR void VKAPI_CALL CmdUpdateBuffer(VkCommandBuffer cb, VkBuffer dst, VkDeviceSize off, VkDeviceSize size,
                                           const void* data) {
    logCall("CmdUpdateBuffer");
    if (!execMode()) return;
    std::lock_guard<std::mutex> lk(gObjLock);
    if (!sameDevice(cb, {hkey(dst)})) return;
    Op op;
    op.kind = Op::Update;
    op.buffer = hkey(dst);
    op.offset = off;
    const auto* p = static_cast<const uint8_t*>(data);
    op.bytes.assign(p, p + size_t(size));
    gOps[cb].push_back(op);
}
// Swapchains: three images, handed out in turn. No surface or memory behind them.
struct Swapchain {
    uint64_t images[3];
};
VKAPI_ATTR VkResult VKAPI_CALL CreateSwapchainKHR(VkDevice dev, const VkSwapchainCreateInfoKHR* ci,
                                                  const VkAllocationCallbacks*, VkSwapchainKHR* out) {
    logCall("CreateSwapchainKHR");
    auto* sc = new (std::nothrow) Swapchain{{0x1A01, 0x1A02, 0x1A03}};
    if (!sc) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (execMode()) {
        std::lock_guard<std::mutex> lk(gObjLock);
        for (uint64_t i : sc->images) {
            gImageBgra[i] = ci->imageFormat == VK_FORMAT_B8G8R8A8_UNORM;
            gImageBytes[i] = {0, 0, 0, 0};
            gOwner[i] = ownerId(dev);
            gLayout[i] = VK_IMAGE_LAYOUT_UNDEFINED;  // a new swapchain's images
        }
    }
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
VKAPI_ATTR VkResult VKAPI_CALL QueuePresentKHR(VkQueue, const VkPresentInfoKHR* pi) {
    logCall("QueuePresentKHR");
    gPresents++;
    if (execMode() && pi && pi->pSwapchains && pi->pImageIndices) {  // a presented image is in PRESENT_SRC_KHR
        std::lock_guard<std::mutex> lk(gObjLock);
        for (uint32_t i = 0; i < pi->swapchainCount; ++i)
            layoutUse(reinterpret_cast<Swapchain*>(pi->pSwapchains[i])->images[pi->pImageIndices[i] % 3],
                      VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    }
    const char* path = std::getenv("O2G_FAKE_ICD_PRESENT_LOG");
    if (execMode() && path && pi && pi->pSwapchains && pi->pImageIndices) {
        std::lock_guard<std::mutex> lk(gObjLock);
        if (FILE* f = std::fopen(path, "a")) {
            for (uint32_t i = 0; i < pi->swapchainCount; ++i) {
                const uint64_t img = reinterpret_cast<Swapchain*>(pi->pSwapchains[i])->images[pi->pImageIndices[i] % 3];
                const auto& px = gImageBytes[img];
                const bool bgra = gImageBgra[img];
                std::fprintf(f, "%02x%02x%02x %d\n", bgra ? px[2] : px[0], px[1], bgra ? px[0] : px[2], gMisuse.load());
            }
            std::fclose(f);
        }
    }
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
        {"vkGetFenceStatus", FN(GetFenceStatus)},
        {"vkCreateBuffer", FN(CreateBuffer)},
        {"vkDestroyBuffer", FN(DestroyBuffer)},
        {"vkGetBufferMemoryRequirements", FN(GetBufferMemoryRequirements)},
        {"vkBindBufferMemory", FN(BindBufferMemory)},
        {"vkGetMemoryHostPointerPropertiesEXT", FN(GetMemoryHostPointerPropertiesEXT)},
        {"vkCreateQueryPool", FN(CreateQueryPool)},
        {"vkDestroyQueryPool", FN(DestroyQueryPool)},
        {"vkResetQueryPool", FN(ResetQueryPool)},
        {"vkGetQueryPoolResults", FN(GetQueryPoolResults)},
        {"vkCmdResetQueryPool", FN(CmdResetQueryPool)},
        {"vkCreateImageView", FN(CreateImageView)},
        {"vkDestroyImageView", FN(DestroyImageView)},
        {"vkCmdWriteTimestamp", FN(CmdWriteTimestamp)},
        {"vkCmdPipelineBarrier2", FN(CmdPipelineBarrier2)},
        {"vkCmdCopyImageToBuffer", FN(CmdCopyImageToBuffer)},
        {"vkCmdCopyBufferToImage", FN(CmdCopyBufferToImage)},
        {"vkCmdCopyBuffer", FN(CmdCopyBuffer)},
        {"vkCmdFillBuffer", FN(CmdFillBuffer)},
        {"vkCmdUpdateBuffer", FN(CmdUpdateBuffer)},
        {"vkCmdCopyImage", FN(CmdCopyImage)},
        {"vkMapMemory", FN(MapMemory)},
        {"vkUnmapMemory", FN(UnmapMemory)},
        {"vkCmdPipelineBarrier", FN(CmdPipelineBarrier)},
        {"vkCmdClearColorImage", FN(CmdClearColorImage)},
        {"vkCmdO2gTestFutureCommand", FN(CmdO2gTestFutureCommand)},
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
        {"vkGetPhysicalDeviceFeatures2", FN(GetPhysicalDeviceFeatures2)},
        {"vkGetPhysicalDeviceMemoryProperties", FN(GetPhysicalDeviceMemoryProperties)},
        {"vkGetPhysicalDeviceMemoryProperties2", FN(GetPhysicalDeviceMemoryProperties2)},
        {"vkGetPhysicalDeviceExternalSemaphoreProperties", FN(GetPhysicalDeviceExternalSemaphoreProperties)},
        {"vkGetPhysicalDeviceSurfaceCapabilitiesKHR", FN(GetPhysicalDeviceSurfaceCapabilitiesKHR)},
        {"vkGetPhysicalDeviceSurfaceSupportKHR", FN(GetPhysicalDeviceSurfaceSupportKHR)},
        {"vkGetPhysicalDeviceSurfaceFormatsKHR", FN(GetPhysicalDeviceSurfaceFormatsKHR)},
        {"vkGetPhysicalDeviceSurfacePresentModesKHR", FN(GetPhysicalDeviceSurfacePresentModesKHR)},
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
O2G_EXPORT int o2gFakeIcdLiveBuffers() { return gBuffers.load(); }
O2G_EXPORT int o2gFakeIcdLiveQueryPools() { return gQueryPools.load(); }
O2G_EXPORT int o2gFakeIcdCopiesOut() { return gCopiesOut.load(); }  // recorded, not run
O2G_EXPORT int o2gFakeIcdCopiesIn() { return gCopiesIn.load(); }
O2G_EXPORT int o2gFakeIcdBarriers2() { return gBarriers2.load(); }
O2G_EXPORT int o2gFakeIcdHostImports() { return gHostImportsSeen.load(); }
O2G_EXPORT int o2gFakeIcdLostSubmits() { return gLostSubmits.load(); }
O2G_EXPORT int o2gFakeIcdMisuse() { return gMisuse.load(); }  // EXEC: commands that named another device's object
O2G_EXPORT int o2gFakeIcdLayoutErrors() { return gLayoutErrors.load(); }  // EXEC: wrong layouts (also in misuse)
O2G_EXPORT int o2gFakeIcdQueueSubmits(int dev, int index) { return gQueueSubmits[dev & 3][index & 1].load(); }
O2G_EXPORT const char* o2gFakeIcdCallLog() {
    std::lock_guard<std::mutex> lk(gLogLock);
    static std::string copy;
    copy = gLog;
    return copy.c_str();
}
