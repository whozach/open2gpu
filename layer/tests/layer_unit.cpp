// Open2GPU layer unit test: the test plays the Vulkan loader (negotiation and
// chain info) and a fake driver below the layer. No Vulkan loader or GPU
// driver is linked or loaded; the layer library is opened with dlopen.
// SPDX-License-Identifier: MIT
#include "afr_layer.h"

#include <vulkan/vk_layer.h>
#include <vulkan/vulkan.h>

#include <dlfcn.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#ifndef O2G_LAYER_PATH
#error "O2G_LAYER_PATH must name the built layer library"
#endif

namespace {

int gChecks = 0, gFailed = 0;
std::string gTest;
#define CHECK(cond)                                                                          \
    do {                                                                                     \
        ++gChecks;                                                                           \
        if (!(cond)) {                                                                       \
            ++gFailed;                                                                       \
            std::fprintf(stderr, "FAIL [%s] %s:%d: %s\n", gTest.c_str(), __FILE__, __LINE__, \
                         #cond);                                                             \
        }                                                                                    \
    } while (0)

// ---- fake driver --------------------------------------------------------------
// Dispatchable objects start with a dispatch pointer, as the loader sets it:
// physical devices share their instance's, queues share their device's.
struct FakeObj {
    void* dispatch;
};
char gInstanceDispatch[4], gDeviceDispatch[4];
FakeObj gInstanceObj{&gInstanceDispatch[0]};
FakeObj gPhysObj{&gInstanceDispatch[0]};
FakeObj gPhysObj2{&gInstanceDispatch[0]};  // a second GPU of the same model
FakeObj gDeviceObj{&gDeviceDispatch[0]};
FakeObj gQueueObj{&gDeviceDispatch[0]};
FakeObj gQueueObj2{&gDeviceDispatch[0]};  // queue family 1

struct Driver {
    int createInstance = 0, destroyInstance = 0, createDevice = 0, destroyDevice = 0;
    std::atomic<int> present{0};
    int cmdDraw = 0;
    const void* instanceLinkSeen = nullptr;  // chain position the driver sees
    const void* deviceLinkSeen = nullptr;
    const VkDeviceCreateInfo* deviceCiSeen = nullptr;
    const VkAllocationCallbacks* allocSeen = nullptr;
    VkPhysicalDevice physSeen = VK_NULL_HANDLE;
    std::atomic<VkQueue> presentQueueSeen{VK_NULL_HANDLE};  // atomics: the stress test calls from threads
    std::atomic<const VkPresentInfoKHR*> presentInfoSeen{nullptr};
    VkResult createDeviceResult = VK_SUCCESS;
    VkResult presentResult = VK_SUCCESS;
    bool deviceHasSwapchain = true;
    // GPUs and what the layer asks about them
    uint32_t physCount = 1;
    bool hasExternalMemoryHost = true;
    int enumPhysCalls = 0, propsCalls = 0, devExtCalls = 0;
    // queues, submits, swapchains
    std::atomic<int> getQueue{0}, getQueue2{0};
    std::atomic<int> submit{0}, submit2{0}, submit2khr{0};
    std::atomic<uint32_t> submitCountSeen{0};
    std::atomic<const void*> submitsSeen{nullptr};
    std::atomic<VkFence> fenceSeen{VK_NULL_HANDLE};
    VkResult submitResult = VK_SUCCESS;
    std::atomic<int> createSwapchain{0}, destroySwapchain{0}, getImages{0}, acquire{0}, acquire2{0};
    std::atomic<uint64_t> nextSwapchain{0x5C000};
    std::atomic<uint32_t> nextImage{0};
    VkResult acquireResult = VK_SUCCESS;
} D;

template <typename T>
const T* findChain(const void* pNext, VkStructureType sType) {
    for (auto* s = static_cast<const VkBaseInStructure*>(pNext); s; s = s->pNext)
        if (s->sType == sType && reinterpret_cast<const T*>(s)->function == VK_LAYER_LINK_INFO)
            return reinterpret_cast<const T*>(s);
    return nullptr;
}

VKAPI_ATTR VkResult VKAPI_CALL drvCreateInstance(const VkInstanceCreateInfo* ci, const VkAllocationCallbacks* a,
                                                 VkInstance* out) {
    D.createInstance++;
    auto* c = findChain<VkLayerInstanceCreateInfo>(ci->pNext, VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO);
    D.instanceLinkSeen = c ? c->u.pLayerInfo : nullptr;
    D.allocSeen = a;
    *out = reinterpret_cast<VkInstance>(&gInstanceObj);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL drvDestroyInstance(VkInstance, const VkAllocationCallbacks*) { D.destroyInstance++; }
VKAPI_ATTR VkResult VKAPI_CALL drvEnumPhys(VkInstance, uint32_t* n, VkPhysicalDevice* p) {
    D.enumPhysCalls++;
    if (!p) {
        *n = D.physCount;
        return VK_SUCCESS;
    }
    VkPhysicalDevice all[2] = {reinterpret_cast<VkPhysicalDevice>(&gPhysObj),
                               reinterpret_cast<VkPhysicalDevice>(&gPhysObj2)};
    uint32_t k = *n < D.physCount ? *n : D.physCount;
    for (uint32_t i = 0; i < k; ++i) p[i] = all[i];
    *n = k;
    return k < D.physCount ? VK_INCOMPLETE : VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL drvProps(VkPhysicalDevice, VkPhysicalDeviceProperties* p) {
    D.propsCalls++;
    *p = {};
    p->vendorID = 0x10de;
    p->deviceID = 0x2c05;
    std::strcpy(p->deviceName, "fake GPU");
}
VKAPI_ATTR VkResult VKAPI_CALL drvDevExt(VkPhysicalDevice, const char*, uint32_t* n, VkExtensionProperties* p) {
    D.devExtCalls++;
    VkExtensionProperties e[2] = {{"VK_KHR_swapchain", 70}, {"VK_EXT_external_memory_host", 1}};
    uint32_t total = D.hasExternalMemoryHost ? 2 : 1;
    if (!p) {
        *n = total;
        return VK_SUCCESS;
    }
    uint32_t k = *n < total ? *n : total;
    for (uint32_t i = 0; i < k; ++i) p[i] = e[i];
    *n = k;
    return k < total ? VK_INCOMPLETE : VK_SUCCESS;
}
int gDrvDeviceTotal = 0, gAppDeviceTotal = 0;  // over the whole run
VKAPI_ATTR VkResult VKAPI_CALL drvCreateDevice(VkPhysicalDevice pd, const VkDeviceCreateInfo* ci,
                                               const VkAllocationCallbacks* a, VkDevice* out) {
    D.createDevice++;
    gDrvDeviceTotal++;
    auto* c = findChain<VkLayerDeviceCreateInfo>(ci->pNext, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
    D.deviceLinkSeen = c ? c->u.pLayerInfo : nullptr;
    D.deviceCiSeen = ci;
    D.allocSeen = a;
    D.physSeen = pd;
    if (D.createDeviceResult != VK_SUCCESS) return D.createDeviceResult;
    *out = reinterpret_cast<VkDevice>(&gDeviceObj);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL drvDestroyDevice(VkDevice, const VkAllocationCallbacks* a) {
    D.destroyDevice++;
    D.allocSeen = a;
}
VKAPI_ATTR VkResult VKAPI_CALL drvPresent(VkQueue q, const VkPresentInfoKHR* p) {
    D.present++;
    D.presentQueueSeen = q;
    D.presentInfoSeen = p;
    return D.presentResult;
}
VKAPI_ATTR void VKAPI_CALL drvGetQueue(VkDevice, uint32_t family, uint32_t, VkQueue* q) {
    D.getQueue++;
    *q = reinterpret_cast<VkQueue>(family == 0 ? &gQueueObj : &gQueueObj2);
}
VKAPI_ATTR void VKAPI_CALL drvGetQueue2(VkDevice, const VkDeviceQueueInfo2* info, VkQueue* q) {
    D.getQueue2++;
    *q = reinterpret_cast<VkQueue>(info->queueFamilyIndex == 0 ? &gQueueObj : &gQueueObj2);
}
VKAPI_ATTR VkResult VKAPI_CALL drvSubmit(VkQueue, uint32_t n, const VkSubmitInfo* s, VkFence f) {
    D.submit++;
    D.submitCountSeen = n;
    D.submitsSeen = s;
    D.fenceSeen = f;
    return D.submitResult;
}
VKAPI_ATTR VkResult VKAPI_CALL drvSubmit2(VkQueue, uint32_t n, const VkSubmitInfo2* s, VkFence f) {
    D.submit2++;
    D.submitCountSeen = n;
    D.submitsSeen = s;
    D.fenceSeen = f;
    return D.submitResult;
}
VKAPI_ATTR VkResult VKAPI_CALL drvSubmit2KHR(VkQueue, uint32_t n, const VkSubmitInfo2* s, VkFence f) {
    D.submit2khr++;
    D.submitCountSeen = n;
    D.submitsSeen = s;
    D.fenceSeen = f;
    return D.submitResult;
}
VKAPI_ATTR VkResult VKAPI_CALL drvCreateSwapchain(VkDevice, const VkSwapchainCreateInfoKHR*,
                                                  const VkAllocationCallbacks*, VkSwapchainKHR* sc) {
    D.createSwapchain++;
    *sc = reinterpret_cast<VkSwapchainKHR>(++D.nextSwapchain);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL drvDestroySwapchain(VkDevice, VkSwapchainKHR, const VkAllocationCallbacks*) {
    D.destroySwapchain++;
}
VKAPI_ATTR VkResult VKAPI_CALL drvGetImages(VkDevice, VkSwapchainKHR, uint32_t* n, VkImage* imgs) {
    D.getImages++;
    if (!imgs) {
        *n = 3;
        return VK_SUCCESS;
    }
    uint32_t k = *n < 3 ? *n : 3;
    for (uint32_t i = 0; i < k; ++i) imgs[i] = reinterpret_cast<VkImage>(uintptr_t(0x1A000 + i));
    *n = k;
    return k < 3 ? VK_INCOMPLETE : VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL drvAcquire(VkDevice, VkSwapchainKHR, uint64_t, VkSemaphore, VkFence, uint32_t* idx) {
    D.acquire++;
    if (D.acquireResult == VK_SUCCESS || D.acquireResult == VK_SUBOPTIMAL_KHR) *idx = D.nextImage++ % 3;
    return D.acquireResult;
}
VKAPI_ATTR VkResult VKAPI_CALL drvAcquire2(VkDevice, const VkAcquireNextImageInfoKHR*, uint32_t* idx) {
    D.acquire2++;
    if (D.acquireResult == VK_SUCCESS || D.acquireResult == VK_SUBOPTIMAL_KHR) *idx = D.nextImage++ % 3;
    return D.acquireResult;
}
VKAPI_ATTR void VKAPI_CALL drvCmdDraw(VkCommandBuffer, uint32_t, uint32_t, uint32_t, uint32_t) { D.cmdDraw++; }

#define FN(f) reinterpret_cast<PFN_vkVoidFunction>(f)

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL drvGdpa(VkDevice, const char* n);
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL drvGipa(VkInstance inst, const char* n) {
    if (!std::strcmp(n, "vkCreateInstance")) return FN(drvCreateInstance);
    if (!std::strcmp(n, "vkGetInstanceProcAddr")) return FN(drvGipa);
    if (!inst) return nullptr;
    if (!std::strcmp(n, "vkDestroyInstance")) return FN(drvDestroyInstance);
    if (!std::strcmp(n, "vkEnumeratePhysicalDevices")) return FN(drvEnumPhys);
    if (!std::strcmp(n, "vkCreateDevice")) return FN(drvCreateDevice);
    if (!std::strcmp(n, "vkGetPhysicalDeviceProperties")) return FN(drvProps);
    if (!std::strcmp(n, "vkEnumerateDeviceExtensionProperties")) return FN(drvDevExt);
    return drvGdpa(reinterpret_cast<VkDevice>(&gDeviceObj), n);  // device commands via gipa
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL drvGdpa(VkDevice, const char* n) {
    if (!std::strcmp(n, "vkGetDeviceProcAddr")) return FN(drvGdpa);
    if (!std::strcmp(n, "vkDestroyDevice")) return FN(drvDestroyDevice);
    if (!std::strcmp(n, "vkCmdDraw")) return FN(drvCmdDraw);
    if (!std::strcmp(n, "vkGetDeviceQueue")) return FN(drvGetQueue);
    if (!std::strcmp(n, "vkGetDeviceQueue2")) return FN(drvGetQueue2);
    if (!std::strcmp(n, "vkQueueSubmit")) return FN(drvSubmit);
    if (!std::strcmp(n, "vkQueueSubmit2")) return FN(drvSubmit2);
    if (!std::strcmp(n, "vkQueueSubmit2KHR")) return FN(drvSubmit2KHR);
    if (!D.deviceHasSwapchain) return nullptr;
    if (!std::strcmp(n, "vkQueuePresentKHR")) return FN(drvPresent);
    if (!std::strcmp(n, "vkCreateSwapchainKHR")) return FN(drvCreateSwapchain);
    if (!std::strcmp(n, "vkDestroySwapchainKHR")) return FN(drvDestroySwapchain);
    if (!std::strcmp(n, "vkGetSwapchainImagesKHR")) return FN(drvGetImages);
    if (!std::strcmp(n, "vkAcquireNextImageKHR")) return FN(drvAcquire);
    if (!std::strcmp(n, "vkAcquireNextImage2KHR")) return FN(drvAcquire2);
    return nullptr;
}

// A second chain link stands for "the next layer": after the layer advances
// the chain, the driver must see this one.
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL markerGipa(VkInstance, const char*) { return nullptr; }
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL markerGdpa(VkDevice, const char*) { return nullptr; }

// ---- fake loader -------------------------------------------------------------
struct Layer {
    void* lib = nullptr;
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    PFN_vkGetDeviceProcAddr gdpa = nullptr;
    PFN_o2gAfrLayerCounters counters = nullptr;
    PFN_o2gAfrLayerDeviceInfo deviceInfo = nullptr;
    O2gAfrDeviceInfo info(VkDevice d) {
        O2gAfrDeviceInfo x{};
        CHECK(deviceInfo(d, &x) == 0);
        return x;
    }
    O2gAfrLayerCounters c() {
        O2gAfrLayerCounters x{};
        counters(&x);
        return x;
    }
} L;

const VkAllocationCallbacks* kAlloc = reinterpret_cast<const VkAllocationCallbacks*>(0x1234);

VkResult appCreateInstance(const char* engine, VkInstance* inst, bool withChain = true) {
    VkLayerInstanceLink nextLink{nullptr, markerGipa, nullptr};
    VkLayerInstanceLink ourLink{&nextLink, drvGipa, nullptr};
    VkLayerInstanceCreateInfo link{};
    link.sType = VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO;
    link.function = VK_LAYER_LINK_INFO;
    link.u.pLayerInfo = &ourLink;
    VkLayerInstanceCreateInfo dataCb{};  // same sType, other function: must be skipped
    dataCb.sType = VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO;
    dataCb.pNext = withChain ? &link : nullptr;
    dataCb.function = VK_LOADER_DATA_CALLBACK;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pEngineName = engine;
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pNext = &dataCb;
    ci.pApplicationInfo = &app;
    auto create = reinterpret_cast<PFN_vkCreateInstance>(L.gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    VkResult r = create(&ci, kAlloc, inst);
    if (withChain && r == VK_SUCCESS) CHECK(D.instanceLinkSeen == &nextLink);  // chain advanced once
    return r;
}

VkResult appCreateDevice(VkInstance inst, VkDevice* dev, const VkDeviceCreateInfo** ciOut = nullptr) {
    static VkLayerDeviceLink nextLink{nullptr, markerGipa, markerGdpa};
    static VkLayerDeviceLink ourLink;
    ourLink = {&nextLink, drvGipa, drvGdpa};
    static VkLayerDeviceCreateInfo link;
    link = {};
    link.sType = VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO;
    link.function = VK_LAYER_LINK_INFO;
    link.u.pLayerInfo = &ourLink;
    static const char* exts[] = {"VK_KHR_swapchain"};
    static float prio = 1.0f;
    static VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    q.queueCount = 1;
    q.pQueuePriorities = &prio;
    static VkDeviceCreateInfo ci;
    ci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    ci.pNext = &link;
    ci.queueCreateInfoCount = 1;
    ci.pQueueCreateInfos = &q;
    ci.enabledExtensionCount = 1;
    ci.ppEnabledExtensionNames = exts;
    if (ciOut) *ciOut = &ci;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    uint32_t n = 1;
    auto enumPd = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(L.gipa(inst, "vkEnumeratePhysicalDevices"));
    enumPd(inst, &n, &pd);
    auto create = reinterpret_cast<PFN_vkCreateDevice>(L.gipa(inst, "vkCreateDevice"));
    gAppDeviceTotal++;
    VkResult r = create(pd, &ci, kAlloc, dev);
    CHECK(D.deviceLinkSeen == &nextLink);
    CHECK(D.deviceCiSeen == &ci);  // the game's create info goes down unchanged
    CHECK(ci.enabledExtensionCount == 1 && ci.ppEnabledExtensionNames == exts && ci.queueCreateInfoCount == 1);
    CHECK(D.physSeen == pd);
    return r;
}

void destroy(VkInstance inst, VkDevice dev) {
    if (dev) reinterpret_cast<PFN_vkDestroyDevice>(L.gdpa(dev, "vkDestroyDevice"))(dev, kAlloc);
    if (inst) reinterpret_cast<PFN_vkDestroyInstance>(L.gipa(inst, "vkDestroyInstance"))(inst, kAlloc);
}

void setEnv(const char* afr, const char* disable, const char* hooks = "1") {
    if (afr) setenv("OPEN2GPU_AFR", afr, 1); else unsetenv("OPEN2GPU_AFR");
    if (disable) setenv("DISABLE_OPEN2GPU_AFR", disable, 1); else unsetenv("DISABLE_OPEN2GPU_AFR");
    if (hooks) setenv("OPEN2GPU_AFR_TEST_HOOKS", hooks, 1); else unsetenv("OPEN2GPU_AFR_TEST_HOOKS");
}

// ---- tests -------------------------------------------------------------------
void testExportsAndNegotiation() {
    gTest = "exports+negotiate";
    // Only the negotiate entry point and the counters are exported, so no game
    // symbol lookup can land in the layer by accident.
    CHECK(dlsym(L.lib, "vkNegotiateLoaderLayerInterfaceVersion") != nullptr);
    CHECK(dlsym(L.lib, "o2gAfrLayerCounters") != nullptr);
    CHECK(dlsym(L.lib, "o2gAfrLayerDeviceInfo") != nullptr);
    CHECK(dlsym(L.lib, "o2gAfrLayerDumpJson") != nullptr);
    CHECK(dlsym(L.lib, "o2gAfrLayerRouteHistory") != nullptr);
    CHECK(dlsym(L.lib, "o2gAfrLayerContentInfo") != nullptr);
    CHECK(dlsym(L.lib, "o2gAfrLayerFrameInfo") != nullptr);
    for (const char* s : {"vkGetInstanceProcAddr", "vkGetDeviceProcAddr", "vkCreateInstance", "vkCreateDevice",
                          "vkQueuePresentKHR", "o2g_afr_layer_env_wants_active"})
        CHECK(dlsym(L.lib, s) == nullptr);

    auto negotiate = reinterpret_cast<PFN_vkNegotiateLoaderLayerInterfaceVersion>(
        dlsym(L.lib, "vkNegotiateLoaderLayerInterfaceVersion"));
    VkNegotiateLayerInterface v{LAYER_NEGOTIATE_INTERFACE_STRUCT, nullptr, 1};
    CHECK(negotiate(&v) == VK_ERROR_INITIALIZATION_FAILED);  // version 1 not offered
    VkNegotiateLayerInterface bad{LAYER_NEGOTIATE_UNINTIALIZED, nullptr, 2};
    CHECK(negotiate(&bad) == VK_ERROR_INITIALIZATION_FAILED);
    CHECK(negotiate(nullptr) == VK_ERROR_INITIALIZATION_FAILED);
    VkNegotiateLayerInterface ok{LAYER_NEGOTIATE_INTERFACE_STRUCT, nullptr, 7};  // newer loader
    CHECK(negotiate(&ok) == VK_SUCCESS);
    CHECK(ok.loaderLayerInterfaceVersion == 2);
    CHECK(ok.pfnGetInstanceProcAddr && ok.pfnGetDeviceProcAddr && !ok.pfnGetPhysicalDeviceProcAddr);
    L.gipa = ok.pfnGetInstanceProcAddr;
    L.gdpa = ok.pfnGetDeviceProcAddr;
    CHECK(L.gipa(VK_NULL_HANDLE, "vkGetInstanceProcAddr") == FN(L.gipa));
    CHECK(L.gipa(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties") == nullptr);  // the loader's
}

// One instance + device, a present and a pass-through call; returns whether
// the present went through the layer's stub.
struct RunResult {
    bool presentIntercepted = false;
    O2gAfrLayerCounters during{}, after{};
};
RunResult runOnce(const char* engine) {
    RunResult rr;
    D.createInstance = D.destroyInstance = D.createDevice = D.destroyDevice = D.cmdDraw = 0;
    D.present = 0;
    D.createDeviceResult = VK_SUCCESS;
    D.presentResult = VK_SUBOPTIMAL_KHR;  // a result the stub must hand back unchanged
    VkInstance inst = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    CHECK(appCreateInstance(engine, &inst) == VK_SUCCESS);
    CHECK(appCreateDevice(inst, &dev) == VK_SUCCESS);
    CHECK(D.createInstance == 1 && D.createDevice == 1);  // exactly the game's calls, no extra device

    // pass-through: unknown names return the driver's own pointer. The GPU
    // list is the layer's own only with the gate on (it hides a twin GPU).
    bool gateOn = L.c().activeInstances > 0;
    CHECK((L.gipa(inst, "vkEnumeratePhysicalDevices") == FN(drvEnumPhys)) == !gateOn);
    CHECK(L.gdpa(dev, "vkCmdDraw") == FN(drvCmdDraw));
    CHECK(L.gipa(inst, "vkCmdDraw") == FN(drvCmdDraw));
    CHECK(L.gdpa(dev, "vkNotARealCommand") == nullptr);
    CHECK(L.gipa(inst, "vkQueuePresentKHR") == FN(drvPresent));  // only the device path intercepts
    // the layer's own entry points
    CHECK(L.gdpa(dev, "vkGetDeviceProcAddr") == FN(L.gdpa));
    CHECK(L.gdpa(dev, "vkDestroyDevice") != FN(drvDestroyDevice));

    auto present = reinterpret_cast<PFN_vkQueuePresentKHR>(L.gdpa(dev, "vkQueuePresentKHR"));
    rr.presentIntercepted = present != reinterpret_cast<PFN_vkQueuePresentKHR>(drvPresent);
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    VkQueue queue = reinterpret_cast<VkQueue>(&gQueueObj);
    CHECK(present(queue, &pi) == VK_SUBOPTIMAL_KHR);
    CHECK(D.present == 1 && D.presentQueueSeen == queue && D.presentInfoSeen == &pi);
    rr.during = L.c();

    destroy(inst, dev);
    CHECK(D.destroyDevice == 1 && D.destroyInstance == 1 && D.allocSeen == kAlloc);
    rr.after = L.c();
    CHECK(rr.after.liveInstances == 0 && rr.after.liveDevices == 0);
    CHECK(rr.after.activeInstances == 0 && rr.after.activeDevices == 0);
    return rr;
}

void testActive() {
    gTest = "active";
    setEnv("1", nullptr);
    O2gAfrLayerCounters before = L.c();
    RunResult r = runOnce("SomeEngine");
    CHECK(r.presentIntercepted);
    CHECK(r.during.activeInstances == 1 && r.during.activeDevices == 1);
    CHECK(r.during.presents == before.presents + 1);
    CHECK(r.after.devicesCreated == before.devicesCreated + 1);
}

void testOffCases() {
    struct Case {
        const char* name;
        const char* afr;
        const char* disable;
        const char* hooks;
        const char* engine;
    } cases[] = {
        {"off: OPEN2GPU_AFR unset", nullptr, nullptr, "1", "SomeEngine"},
        {"off: OPEN2GPU_AFR=0", "0", nullptr, "1", "SomeEngine"},
        {"off: DISABLE_OPEN2GPU_AFR=1", "1", "1", "1", "SomeEngine"},
        {"off: engine DXVK", "1", nullptr, "1", "DXVK"},
        {"off: engine vkd3d", "1", nullptr, "1", "vkd3d"},
        {"off: OPEN2GPU_AFR=1 without the test switch", "1", nullptr, nullptr, "SomeEngine"},
        {"off: test switch 0", "1", nullptr, "0", "SomeEngine"},
        {"off: engine DXVK without the test switch", "1", nullptr, nullptr, "DXVK"},
    };
    for (const Case& c : cases) {
        gTest = c.name;
        setEnv(c.afr, c.disable, c.hooks);
        O2gAfrLayerCounters before = L.c();
        RunResult r = runOnce(c.engine);
        CHECK(!r.presentIntercepted);  // the driver's own present, no layer code on the path
        CHECK(r.during.activeInstances == 0 && r.during.activeDevices == 0);
        CHECK(r.during.presents == before.presents);
    }
    gTest = "off: no engine name";
    setEnv("1", nullptr);
    RunResult r = runOnce(nullptr);
    CHECK(r.presentIntercepted);  // no engine name is an ordinary game
}

void testNoSwapchain() {
    gTest = "device without present";
    setEnv("1", nullptr);
    D.deviceHasSwapchain = false;
    VkInstance inst = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    CHECK(appCreateInstance("SomeEngine", &inst) == VK_SUCCESS);
    CHECK(appCreateDevice(inst, &dev) == VK_SUCCESS);
    CHECK(L.gdpa(dev, "vkQueuePresentKHR") == nullptr);  // never claim what the driver lacks
    destroy(inst, dev);
    D.deviceHasSwapchain = true;
}

void testErrors() {
    gTest = "errors pass through";
    setEnv("1", nullptr);
    D.createInstance = D.createDevice = 0;
    VkInstance inst = VK_NULL_HANDLE;
    CHECK(appCreateInstance("SomeEngine", &inst, /*withChain=*/false) == VK_ERROR_INITIALIZATION_FAILED);
    CHECK(D.createInstance == 0);
    CHECK(appCreateInstance("SomeEngine", &inst) == VK_SUCCESS);
    O2gAfrLayerCounters before = L.c();
    D.createDeviceResult = VK_ERROR_EXTENSION_NOT_PRESENT;
    VkDevice dev = VK_NULL_HANDLE;
    CHECK(appCreateDevice(inst, &dev) == VK_ERROR_EXTENSION_NOT_PRESENT);
    CHECK(D.createDevice == 1);  // one call down, no retry
    CHECK(L.c().liveDevices == before.liveDevices && L.c().devicesCreated == before.devicesCreated);
    D.createDeviceResult = VK_SUCCESS;
    destroy(inst, VK_NULL_HANDLE);
    CHECK(L.c().liveInstances == 0);
    // unknown handles: nothing to forward, no crash
    FakeObj stray{&gInstanceDispatch[1]};
    CHECK(L.gipa(reinterpret_cast<VkInstance>(&stray), "vkEnumeratePhysicalDevices") == nullptr);
    CHECK(L.gdpa(reinterpret_cast<VkDevice>(&stray), "vkCmdDraw") == nullptr);
}

void testThreads() {
    gTest = "presents from 4 threads";
    setEnv("1", nullptr);
    D.present = 0;
    VkInstance inst = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    CHECK(appCreateInstance("SomeEngine", &inst) == VK_SUCCESS);
    CHECK(appCreateDevice(inst, &dev) == VK_SUCCESS);
    auto present = reinterpret_cast<PFN_vkQueuePresentKHR>(L.gdpa(dev, "vkQueuePresentKHR"));
    uint64_t before = L.c().presents;
    std::vector<std::thread> ts;
    for (int t = 0; t < 4; ++t)
        ts.emplace_back([&] {
            VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
            for (int i = 0; i < 5000; ++i) present(reinterpret_cast<VkQueue>(&gQueueObj), &pi);
        });
    for (auto& t : ts) t.join();
    CHECK(D.present == 20000);
    CHECK(L.c().presents - before == 20000);
    destroy(inst, dev);
}

const char* const kHookNames[] = {
    "vkGetDeviceQueue", "vkGetDeviceQueue2", "vkQueueSubmit", "vkQueueSubmit2", "vkQueueSubmit2KHR",
    "vkCreateSwapchainKHR", "vkDestroySwapchainKHR", "vkGetSwapchainImagesKHR", "vkAcquireNextImageKHR",
    "vkAcquireNextImage2KHR", "vkQueuePresentKHR"};

// Without the full gate every hookable command is the driver's own pointer,
// and the layer asks the driver nothing beyond the game's own calls.
void testPassThroughTable() {
    for (const char* hooks : {(const char*)nullptr, "1"}) {
        for (const char* engine : {"SomeEngine", "DXVK"}) {
            bool on = hooks && std::strcmp(engine, "DXVK") != 0;
            gTest = std::string("dispatch table, hooks=") + (hooks ? hooks : "unset") + ", engine " + engine;
            setEnv("1", nullptr, hooks);
            D.physCount = 2;
            VkInstance inst = VK_NULL_HANDLE;
            VkDevice dev = VK_NULL_HANDLE;
            CHECK(appCreateInstance(engine, &inst) == VK_SUCCESS);
            int enumBefore = D.enumPhysCalls, propsBefore = D.propsCalls, extBefore = D.devExtCalls;
            CHECK(appCreateDevice(inst, &dev) == VK_SUCCESS);
            int extraEnum = D.enumPhysCalls - enumBefore - 1;  // the test's own enumerate is one
            if (on) {
                // the game's enumerate goes through the layer's list (2 enumerates, 2 property
                // reads), then the twin plan reads the list again (2 + 2) and the extensions (4)
                CHECK(extraEnum == 3 && D.propsCalls - propsBefore == 4 && D.devExtCalls - extBefore == 4);
            } else {
                CHECK(extraEnum == 0 && D.propsCalls == propsBefore && D.devExtCalls == extBefore);
            }
            for (const char* n : kHookNames) {
                PFN_vkVoidFunction drv = drvGdpa(dev, n), got = L.gdpa(dev, n);
                CHECK(drv != nullptr);
                if (on)
                    CHECK(got != nullptr && got != drv);
                else
                    CHECK(got == drv);
                CHECK(L.gipa(inst, n) == drv);  // device hooks only through vkGetDeviceProcAddr
            }
            O2gAfrDeviceInfo info = L.info(dev);
            CHECK(info.active == (on ? 1u : 0u));
            CHECK(info.gate == (on ? 0u : 3u + (std::strcmp(engine, "DXVK") == 0 ? 1u : 0u)));
            destroy(inst, dev);
            D.physCount = 1;
        }
    }
}

void testQueuesAndSubmits() {
    gTest = "queues and submits";
    setEnv("1", nullptr);
    D.physCount = 2;
    VkInstance inst = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    CHECK(appCreateInstance("SomeEngine", &inst) == VK_SUCCESS);
    CHECK(appCreateDevice(inst, &dev) == VK_SUCCESS);
#define DPROC(name) reinterpret_cast<PFN_##name>(L.gdpa(dev, #name))
    VkQueue q0 = VK_NULL_HANDLE, q1 = VK_NULL_HANDLE, q0b = VK_NULL_HANDLE;
    DPROC(vkGetDeviceQueue)(dev, 0, 0, &q0);
    DPROC(vkGetDeviceQueue)(dev, 1, 0, &q1);
    VkDeviceQueueInfo2 qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2};
    DPROC(vkGetDeviceQueue2)(dev, &qi, &q0b);
    CHECK(q0 == reinterpret_cast<VkQueue>(&gQueueObj) && q1 == reinterpret_cast<VkQueue>(&gQueueObj2) && q0b == q0);
    CHECK(D.getQueue == 2 && D.getQueue2 == 1);
    CHECK(L.info(dev).queuesSeen == 2);

    VkSubmitInfo si[2] = {{VK_STRUCTURE_TYPE_SUBMIT_INFO}, {VK_STRUCTURE_TYPE_SUBMIT_INFO}};
    VkSubmitInfo2 si2[1] = {{VK_STRUCTURE_TYPE_SUBMIT_INFO_2}};
    VkFence fence = reinterpret_cast<VkFence>(uintptr_t(0xF0F0));
    // frame 0: three submits, one of each kind
    CHECK(DPROC(vkQueueSubmit)(q0, 2, si, fence) == VK_SUCCESS);
    CHECK(D.submit == 1 && D.submitCountSeen == 2 && D.submitsSeen == si && D.fenceSeen == fence);
    CHECK(DPROC(vkQueueSubmit2)(q1, 1, si2, VK_NULL_HANDLE) == VK_SUCCESS);
    CHECK(D.submit2 == 1 && D.submitsSeen == si2 && D.fenceSeen == VK_NULL_HANDLE);
    CHECK(DPROC(vkQueueSubmit2KHR)(q0, 0, nullptr, fence) == VK_SUCCESS);  // fence-only
    CHECK(D.submit2khr == 1 && D.submitCountSeen == 0);
    O2gAfrDeviceInfo i = L.info(dev);
    CHECK(i.twinPlanned == 1 && i.twinCreated == 0);
    CHECK(i.frame == 0 && i.submits == 3 && i.submitBatches == 3 && i.submitsWouldGpu0 == 3 && i.submitsWouldGpu1 == 0);
    // present ends frame 0; frame 1 would go to GPU1, but is still sent to GPU0
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    DPROC(vkQueuePresentKHR)(q0, &pi);
    D.submitResult = VK_ERROR_DEVICE_LOST;  // driver errors come back unchanged
    CHECK(DPROC(vkQueueSubmit)(q0, 1, si, VK_NULL_HANDLE) == VK_ERROR_DEVICE_LOST);
    D.submitResult = VK_SUCCESS;
    i = L.info(dev);
    CHECK(i.frame == 1 && i.submitsWouldGpu1 == 1 && i.submitsForwarded == 4);
    CHECK(D.submit + D.submit2 + D.submit2khr == 4);  // every call reached the game's device
    // 100 frames of 2 submits
    for (int f = 0; f < 100; ++f) {
        DPROC(vkQueueSubmit)(q0, 1, si, VK_NULL_HANDLE);
        DPROC(vkQueueSubmit)(q1, 1, si, VK_NULL_HANDLE);
        DPROC(vkQueuePresentKHR)(q0, &pi);
    }
    i = L.info(dev);
    CHECK(i.frame == 101 && i.submits == 204);
    CHECK(i.submitsWouldGpu1 == 1 + 100 && i.submitsWouldGpu0 == 3 + 100);
    destroy(inst, dev);
    D.physCount = 1;
#undef DPROC
}

void testTwinRequest() {
    struct Case {
        const char* name;
        uint32_t gpus;
        bool extHost;
        bool planned;
        const char* note;
    } cases[] = {
        {"twin: one GPU", 1, true, false, "only one GPU"},
        {"twin: two GPUs", 2, true, true,
         "twin planned on GPU index 1; twin not created: real GPU, creation is limited to the test driver"},
        {"twin: no external_memory_host", 2, false, false, "twin GPU lacks VK_EXT_external_memory_host"},
    };
    for (const Case& c : cases) {
        gTest = c.name;
        setEnv("1", nullptr);
        D.physCount = c.gpus;
        D.hasExternalMemoryHost = c.extHost;
        int drvDevicesBefore = gDrvDeviceTotal;
        VkInstance inst = VK_NULL_HANDLE;
        VkDevice dev = VK_NULL_HANDLE;
        CHECK(appCreateInstance("SomeEngine", &inst) == VK_SUCCESS);
        CHECK(appCreateDevice(inst, &dev) == VK_SUCCESS);
        CHECK(gDrvDeviceTotal == drvDevicesBefore + 1);  // the twin is planned, never created
        O2gAfrDeviceInfo i = L.info(dev);
        CHECK(i.twinPlanned == (c.planned ? 1u : 0u) && i.twinCreated == 0);
        CHECK(i.physicalDeviceCount == c.gpus && i.gameGpuIndex == 0);
        CHECK(std::string(i.twinNote) == c.note);
        if (c.planned) CHECK(i.twinGpuIndex == 1 && i.twinRequestedExtensions == 2 && i.twinMissingExtensions == 0);
        if (!c.planned && std::strcmp(i.twinNote, "only one GPU") == 0) CHECK(i.twinGpuIndex == UINT32_MAX);
        destroy(inst, dev);
    }
    D.physCount = 1;
    D.hasExternalMemoryHost = true;
    gTest = "device info: unknown device";
    FakeObj stray{&gDeviceDispatch[2]};
    O2gAfrDeviceInfo x{};
    CHECK(L.deviceInfo(&stray, &x) == -1);
    CHECK(L.deviceInfo(nullptr, &x) == -1);
}

void testSwapchains() {
    gTest = "swapchain bookkeeping";
    setEnv("1", nullptr);
    VkInstance inst = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    CHECK(appCreateInstance("SomeEngine", &inst) == VK_SUCCESS);
    CHECK(appCreateDevice(inst, &dev) == VK_SUCCESS);
#define DPROC(name) reinterpret_cast<PFN_##name>(L.gdpa(dev, #name))
    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.imageExtent = {1920, 1080};
    ci.imageFormat = VK_FORMAT_B8G8R8A8_UNORM;
    ci.minImageCount = 3;
    VkSwapchainKHR sc = VK_NULL_HANDLE;
    CHECK(DPROC(vkCreateSwapchainKHR)(dev, &ci, kAlloc, &sc) == VK_SUCCESS && sc != VK_NULL_HANDLE);
    uint32_t n = 0;
    CHECK(DPROC(vkGetSwapchainImagesKHR)(dev, sc, &n, nullptr) == VK_SUCCESS && n == 3);
    VkImage imgs[3];
    n = 2;  // short array: VK_INCOMPLETE, not recorded
    CHECK(DPROC(vkGetSwapchainImagesKHR)(dev, sc, &n, imgs) == VK_INCOMPLETE);
    CHECK(L.info(dev).swapchainImages == 0);
    n = 3;
    CHECK(DPROC(vkGetSwapchainImagesKHR)(dev, sc, &n, imgs) == VK_SUCCESS);
    CHECK(L.info(dev).swapchainImages == 3 && L.info(dev).swapchainsLive == 1);

    VkQueue q = VK_NULL_HANDLE;
    DPROC(vkGetDeviceQueue)(dev, 0, 0, &q);
    for (int f = 0; f < 30; ++f) {
        uint32_t idx = 99;
        VkResult r;
        if (f % 2) {
            VkAcquireNextImageInfoKHR ai{VK_STRUCTURE_TYPE_ACQUIRE_NEXT_IMAGE_INFO_KHR};
            ai.swapchain = sc;
            r = DPROC(vkAcquireNextImage2KHR)(dev, &ai, &idx);
        } else {
            r = DPROC(vkAcquireNextImageKHR)(dev, sc, UINT64_MAX, VK_NULL_HANDLE, VK_NULL_HANDLE, &idx);
        }
        CHECK(r == VK_SUCCESS && idx < 3);
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.swapchainCount = 1;
        pi.pSwapchains = &sc;
        pi.pImageIndices = &idx;
        D.presentResult = (f == 7) ? VK_ERROR_OUT_OF_DATE_KHR : VK_SUCCESS;
        CHECK(DPROC(vkQueuePresentKHR)(q, &pi) == D.presentResult);
    }
    D.presentResult = VK_SUCCESS;
    O2gAfrDeviceInfo i = L.info(dev);
    CHECK(i.acquires == 30 && i.presentedImages == 30 && i.swapchainAnomalies == 0 && i.frame == 30);
    CHECK(D.acquire == 15 && D.acquire2 == 15);
    // a timeout or not-ready acquire hands out no image: not recorded
    for (VkResult res : {VK_TIMEOUT, VK_NOT_READY, VK_ERROR_OUT_OF_DATE_KHR}) {
        D.acquireResult = res;
        uint32_t idx = 0;
        CHECK(DPROC(vkAcquireNextImageKHR)(dev, sc, 0, VK_NULL_HANDLE, VK_NULL_HANDLE, &idx) == res);
    }
    D.acquireResult = VK_SUBOPTIMAL_KHR;  // suboptimal still hands out an image
    uint32_t idx = 0;
    CHECK(DPROC(vkAcquireNextImageKHR)(dev, sc, 0, VK_NULL_HANDLE, VK_NULL_HANDLE, &idx) == VK_SUBOPTIMAL_KHR);
    D.acquireResult = VK_SUCCESS;
    i = L.info(dev);
    CHECK(i.acquires == 31 && i.swapchainAnomalies == 0);
    // an odd sequence (present of an image never acquired) is counted, and still forwarded
    VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    uint32_t other = (idx + 1) % 3;
    pi.swapchainCount = 1;
    pi.pSwapchains = &sc;
    pi.pImageIndices = &other;
    int drvPresents = D.present;
    DPROC(vkQueuePresentKHR)(q, &pi);
    CHECK(D.present == drvPresents + 1 && L.info(dev).swapchainAnomalies == 1);
    DPROC(vkDestroySwapchainKHR)(dev, sc, kAlloc);
    CHECK(D.destroySwapchain == 1 && L.info(dev).swapchainsLive == 0 && L.info(dev).swapchainImages == 0);
    destroy(inst, dev);
#undef DPROC
}

// Hooks from several threads at once: submits on two queues, a frame loop
// (acquire + present), queue lookups and a second swapchain created and
// destroyed over and over. Counts must add up, nothing may be lost.
void testStress() {
    gTest = "stress: hooks from 5 threads";
    setEnv("1", nullptr);
    D.physCount = 2;
    D.submit = 0;
    D.acquire = 0;
    D.present = 0;
    D.nextImage = 0;
    VkInstance inst = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    CHECK(appCreateInstance("SomeEngine", &inst) == VK_SUCCESS);
    CHECK(appCreateDevice(inst, &dev) == VK_SUCCESS);
#define DPROC(name) reinterpret_cast<PFN_##name>(L.gdpa(dev, #name))
    VkQueue q0 = VK_NULL_HANDLE, q1 = VK_NULL_HANDLE;
    DPROC(vkGetDeviceQueue)(dev, 0, 0, &q0);
    DPROC(vkGetDeviceQueue)(dev, 1, 0, &q1);
    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.imageExtent = {64, 64};
    VkSwapchainKHR sc = VK_NULL_HANDLE;
    DPROC(vkCreateSwapchainKHR)(dev, &ci, nullptr, &sc);
    uint32_t n = 3;
    VkImage imgs[3];
    DPROC(vkGetSwapchainImagesKHR)(dev, sc, &n, imgs);

    constexpr int kSubmits = 20000, kFrames = 5000, kChurn = 2000;
    auto submit = DPROC(vkQueueSubmit);
    auto acquire = DPROC(vkAcquireNextImageKHR);
    auto present = DPROC(vkQueuePresentKHR);
    auto getQueue = DPROC(vkGetDeviceQueue);
    auto createSc = DPROC(vkCreateSwapchainKHR);
    auto destroySc = DPROC(vkDestroySwapchainKHR);
    auto images = DPROC(vkGetSwapchainImagesKHR);
    std::vector<std::thread> ts;
    for (VkQueue q : {q0, q1})
        ts.emplace_back([=] {
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            for (int i = 0; i < kSubmits; ++i) submit(q, 1, &si, VK_NULL_HANDLE);
        });
    ts.emplace_back([=] {
        for (int f = 0; f < kFrames; ++f) {
            uint32_t idx = 0;
            acquire(dev, sc, UINT64_MAX, VK_NULL_HANDLE, VK_NULL_HANDLE, &idx);
            VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
            pi.swapchainCount = 1;
            pi.pSwapchains = &sc;
            pi.pImageIndices = &idx;
            present(q0, &pi);
        }
    });
    ts.emplace_back([=] {
        for (int i = 0; i < kSubmits; ++i) {
            VkQueue q = VK_NULL_HANDLE;
            getQueue(dev, i & 1, 0, &q);
            (void)L.gdpa(dev, "vkQueueSubmit");
        }
    });
    ts.emplace_back([=] {
        for (int i = 0; i < kChurn; ++i) {
            VkSwapchainKHR other = VK_NULL_HANDLE;
            createSc(dev, &ci, nullptr, &other);
            uint32_t k = 3;
            VkImage im[3];
            images(dev, other, &k, im);
            destroySc(dev, other, nullptr);
        }
    });
    for (auto& t : ts) t.join();
    O2gAfrDeviceInfo i = L.info(dev);
    CHECK(i.submits == 2u * kSubmits && i.submitsForwarded == 2u * kSubmits);
    CHECK(i.submitsWouldGpu0 + i.submitsWouldGpu1 == i.submits);
    CHECK(i.frame == kFrames && i.acquires == kFrames && i.presentedImages == kFrames);
    CHECK(i.swapchainAnomalies == 0 && i.swapchainsLive == 1 && i.swapchainImages == 3);
    CHECK(i.queuesSeen == 2);
    CHECK(D.submit == 2 * kSubmits && D.acquire == kFrames);
    destroy(inst, dev);
    D.physCount = 1;
#undef DPROC
}

}  // namespace

int main() {
    L.lib = dlopen(O2G_LAYER_PATH, RTLD_NOW | RTLD_LOCAL);
    if (!L.lib) {
        std::fprintf(stderr, "dlopen failed: %s\n", dlerror());
        return 1;
    }
    L.counters = reinterpret_cast<PFN_o2gAfrLayerCounters>(dlsym(L.lib, "o2gAfrLayerCounters"));
    L.deviceInfo = reinterpret_cast<PFN_o2gAfrLayerDeviceInfo>(dlsym(L.lib, "o2gAfrLayerDeviceInfo"));
    if (!L.counters || !L.deviceInfo) return 1;

    testExportsAndNegotiation();
    if (!L.gipa) {
        std::fprintf(stderr, "negotiation failed, stopping\n");
        return 1;
    }
    testActive();
    testOffCases();
    testNoSwapchain();
    testErrors();
    testThreads();
    testPassThroughTable();
    testQueuesAndSubmits();
    testTwinRequest();
    testSwapchains();
    testStress();

    // Device creations by the driver over the whole run must equal the game's
    // calls: the layer never creates a device of its own.
    gTest = "no device of its own";
    CHECK(gDrvDeviceTotal == gAppDeviceTotal && gAppDeviceTotal > 0);
    std::printf("layer_unit: %d checks, %d failed\n", gChecks, gFailed);
    return gFailed ? 1 : 0;
}
