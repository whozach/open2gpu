// Open2GPU layer load test: the system Vulkan loader with only the fake driver
// (tests/fake_icd.cpp) and only this layer as an implicit layer. Proves the
// manifest gating (OPEN2GPU_AFR / DISABLE_OPEN2GPU_AFR), that the loader
// negotiates with the layer and routes vkQueuePresentKHR through it, and the
// DXVK pass-through, with no GPU driver in the process. The "routed" case runs
// the layer's submit routing through the real loader (its extra queue, the
// twin's command buffers and sync_fd hand-offs on the fake driver).
//
// Run it through tests/run_loader_test.sh, which starts it in a sandbox with
// no GPU device nodes and no system driver manifests. The test checks that
// itself and refuses (exit 77, "skipped") outside such a sandbox.
// SPDX-License-Identifier: MIT
#include "afr_layer.h"

#include <vulkan/vulkan.h>

#include <dirent.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#ifndef O2G_FAKE_ICD_JSON
#error "O2G_FAKE_ICD_JSON must name the fake driver manifest"
#endif
#ifndef O2G_LAYER_MANIFEST_DIR
#error "O2G_LAYER_MANIFEST_DIR must name the folder with the layer manifest"
#endif

namespace {

constexpr int kSkip = 77;

bool exists(const char* p) {
    struct stat st;
    return stat(p, &st) == 0;
}

// Names under a folder, "" if it is missing.
std::vector<std::string> list(const char* dir) {
    std::vector<std::string> out;
    if (DIR* d = opendir(dir)) {
        while (dirent* e = readdir(d))
            if (std::strcmp(e->d_name, ".") && std::strcmp(e->d_name, "..")) out.push_back(e->d_name);
        closedir(d);
    }
    return out;
}

// Safety first: no GPU device nodes and no system driver manifests visible.
std::string sandboxProblem() {
    for (const std::string& n : list("/dev"))
        if (n.rfind("nvidia", 0) == 0) return "/dev/" + n + " is visible";
    if (exists("/dev/dri")) return "/dev/dri is visible";
    for (const char* d : {"/usr/share/vulkan/icd.d", "/etc/vulkan/icd.d", "/usr/local/share/vulkan/icd.d"})
        if (!list(d).empty()) return std::string(d) + " is not empty";
    return "";
}

std::string mappedLine(const char* needle) {
    std::ifstream maps("/proc/self/maps");
    for (std::string l; std::getline(maps, l);)
        if (l.find(needle) != std::string::npos) return l;
    return "";
}

// Any open file descriptor on a GPU device node?
std::string gpuFd() {
    for (const std::string& n : list("/proc/self/fd")) {
        char buf[512];
        ssize_t k = readlink(("/proc/self/fd/" + n).c_str(), buf, sizeof buf - 1);
        if (k <= 0) continue;
        buf[k] = 0;
        if (!std::strncmp(buf, "/dev/nvidia", 11) || !std::strncmp(buf, "/dev/dri", 8)) return buf;
    }
    return "";
}

struct Case {
    const char* name;
    const char* afr;
    const char* disable;
    const char* hooks;  // OPEN2GPU_AFR_TEST_HOOKS
    const char* engine;
    const char* gpus;   // fake driver GPU count
    bool layerLoaded;
    bool layerActive;
    bool twinPlanned;
    bool loaderDisable = false;  // VK_LOADER_LAYERS_DISABLE=VK_LAYER_OPEN2GPU_afr instead of the allow list
    const char* vendor = nullptr;  // O2G_FAKE_ICD_VENDOR ("test" = the vendor ID that allows a twin)
    bool twinCreated = false;
    bool routed = false;  // the fake driver has what routing needs; the game uses semaphores, a fence, a command buffer
};
const Case kCases[] = {
    {"active", "1", nullptr, "1", "TestEngine", "1", true, true, false},
    {"active_two_gpus", "1", nullptr, "1", "TestEngine", "2", true, true, true},
    {"afr_only", "1", nullptr, nullptr, "TestEngine", "2", true, false, false},
    {"no_env", nullptr, nullptr, "1", "TestEngine", "2", false, false, false},
    {"disabled", "1", "1", "1", "TestEngine", "2", false, false, false},
    {"dxvk", "1", nullptr, "1", "DXVK", "2", true, false, false},
    {"vkd3d", "1", nullptr, "1", "vkd3d", "2", true, false, false},
    {"loader_disable", "1", nullptr, "1", "TestEngine", "2", false, false, false, true},
    {"twin_created", "1", nullptr, "1", "TestEngine", "2", true, true, true, false, "test", true},
    {"routed", "1", nullptr, "1", "TestEngine", "2", true, true, true, false, "test", true, true},
};

// Cases whose driver call log must equal no_env's byte for byte (same GPUs,
// the layer absent or pure pass-through).
const char* const kSameLogAsNoEnv[] = {"afr_only", "disabled", "dxvk", "vkd3d", "loader_disable"};

std::string logPath(const char* name) { return std::string("/tmp/o2g-icd-log-") + name + ".txt"; }

int fails = 0, checks = 0;
const char* gCase = "";
#define CHECK(cond)                                                                          \
    do {                                                                                     \
        ++checks;                                                                            \
        if (!(cond)) {                                                                       \
            ++fails;                                                                         \
            std::fprintf(stderr, "FAIL [%s] %s:%d: %s\n", gCase, __FILE__, __LINE__, #cond); \
        }                                                                                    \
    } while (0)

constexpr int kFrames = 4;

// One case, in a fresh process: the loader reads the environment per process.
int runCase(const Case& c) {
    gCase = c.name;
    void* vk = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!vk) {
        std::fprintf(stderr, "[%s] no Vulkan loader: %s\n", c.name, dlerror());
        return kSkip;
    }
    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(vk, "vkGetInstanceProcAddr"));
    auto createInstance = reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"));

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "o2g-layer-load-test";
    app.pEngineName = c.engine;
    app.apiVersion = VK_API_VERSION_1_3;
    const char* instExt[] = {"VK_KHR_surface", "VK_EXT_headless_surface"};
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 2;
    ici.ppEnabledExtensionNames = instExt;
    VkInstance inst = VK_NULL_HANDLE;
    VkResult r = createInstance(&ici, nullptr, &inst);
    CHECK(r == VK_SUCCESS);
    if (r != VK_SUCCESS) return 1;

#define IPROC(name) reinterpret_cast<PFN_##name>(gipa(inst, #name))
    uint32_t n = 0;
    IPROC(vkEnumeratePhysicalDevices)(inst, &n, nullptr);
    const uint32_t driverGpus = std::strcmp(c.gpus, "2") ? 1u : 2u;
    // with the gate on the layer shows one GPU of the same-model pair (the
    // other is kept for the twin); otherwise the game sees the driver's list
    const uint32_t shownGpus = c.layerActive ? 1u : driverGpus;
    CHECK(n == shownGpus);
    VkPhysicalDevice pds[2] = {};
    n = n > 2 ? 2 : n;
    IPROC(vkEnumeratePhysicalDevices)(inst, &n, pds);
    CHECK(n == shownGpus);
    uint32_t groups = 0;
    IPROC(vkEnumeratePhysicalDeviceGroups)(inst, &groups, nullptr);
    CHECK(groups == shownGpus);  // the fake driver puts each GPU in its own group
    VkPhysicalDeviceGroupProperties grp[2] = {};
    for (auto& g : grp) g.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES;
    groups = groups > 2 ? 2 : groups;
    CHECK(IPROC(vkEnumeratePhysicalDeviceGroups)(inst, &groups, grp) == VK_SUCCESS);
    CHECK(groups == shownGpus && grp[0].physicalDeviceCount == 1 && grp[0].physicalDevices[0] == pds[0]);
    VkPhysicalDevice pd = pds[0];
    std::vector<std::string> gpu0Ext;  // the device extensions the fake driver reports for GPU0
    {
        uint32_t ne = 0;
        IPROC(vkEnumerateDeviceExtensionProperties)(pd, nullptr, &ne, nullptr);
        std::vector<VkExtensionProperties> ep(ne);
        IPROC(vkEnumerateDeviceExtensionProperties)(pd, nullptr, &ne, ep.data());
        for (uint32_t i = 0; i < ne; ++i) gpu0Ext.emplace_back(ep[i].extensionName);
        CHECK(ne >= 2);
    }
    VkPhysicalDeviceProperties props{};
    IPROC(vkGetPhysicalDeviceProperties)(pd, &props);
    CHECK(std::strcmp(props.deviceName, "o2g fake driver") == 0);

    float prio = 1.0f;
    VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    q.queueCount = 1;
    q.pQueuePriorities = &prio;
    const char* devExt[] = {"VK_KHR_swapchain"};
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    f12.timelineSemaphore = VK_TRUE;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    if (c.routed) dci.pNext = &f12;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &q;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = devExt;
    VkDevice dev = VK_NULL_HANDLE;
    r = IPROC(vkCreateDevice)(pd, &dci, nullptr, &dev);
    CHECK(r == VK_SUCCESS);
    if (r != VK_SUCCESS) return 1;
    auto gdpa = IPROC(vkGetDeviceProcAddr);
#define DPROC(name) reinterpret_cast<PFN_##name>(gdpa(dev, #name))
    VkQueue queue = VK_NULL_HANDLE;
    DPROC(vkGetDeviceQueue)(dev, 0, 0, &queue);

    // A headless surface and a swapchain on the fake driver (no window, no GPU).
    VkHeadlessSurfaceCreateInfoEXT hci{VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT};
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    r = IPROC(vkCreateHeadlessSurfaceEXT)(inst, &hci, nullptr, &surface);
    if (r != VK_SUCCESS) std::fprintf(stderr, "[%s] vkCreateHeadlessSurfaceEXT: %d\n", c.name, r);
    CHECK(r == VK_SUCCESS);
    if (r != VK_SUCCESS) return 1;
    VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sci.surface = surface;
    sci.minImageCount = 3;
    sci.imageFormat = VK_FORMAT_B8G8R8A8_UNORM;
    sci.imageExtent = {640, 360};
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    sci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    VkSwapchainKHR sc = VK_NULL_HANDLE;
    r = DPROC(vkCreateSwapchainKHR)(dev, &sci, nullptr, &sc);
    if (r != VK_SUCCESS) std::fprintf(stderr, "[%s] vkCreateSwapchainKHR: %d\n", c.name, r);
    CHECK(r == VK_SUCCESS);
    if (r != VK_SUCCESS) return 1;
    uint32_t ni = 0;
    DPROC(vkGetSwapchainImagesKHR)(dev, sc, &ni, nullptr);
    VkImage images[3];
    ni = 3;
    CHECK(DPROC(vkGetSwapchainImagesKHR)(dev, sc, &ni, images) == VK_SUCCESS && ni == 3);

    // Which libraries the loader brought in.
    std::string layerMap = mappedLine("libVkLayer_open2gpu_afr.so");
    std::string icdMap = mappedLine("libo2g_fake_icd.so");
    CHECK(!icdMap.empty());
    CHECK(!layerMap.empty() == c.layerLoaded);
    for (const char* bad : {"nvidia", "libvulkan_lvp", "libvulkan_radeon", "libvulkan_virtio", "libVkLayer_MESA",
                            "MangoHud", "gamescope", "libcuda", "libGLX", "libEGL"}) {
        std::string l = mappedLine(bad);
        if (!l.empty()) std::fprintf(stderr, "[%s] unexpected library: %s\n", c.name, l.c_str());
        CHECK(l.empty());
    }

    PFN_o2gAfrLayerCounters counters = nullptr;
    PFN_o2gAfrLayerDeviceInfo deviceInfo = nullptr;
    PFN_o2gAfrLayerInstanceInfo instanceInfo = nullptr;
    if (!layerMap.empty()) {
        std::string path = layerMap.substr(layerMap.find('/'));
        void* h = dlopen(path.c_str(), RTLD_NOW | RTLD_NOLOAD);
        CHECK(h != nullptr);
        if (h) {
            counters = reinterpret_cast<PFN_o2gAfrLayerCounters>(dlsym(h, "o2gAfrLayerCounters"));
            deviceInfo = reinterpret_cast<PFN_o2gAfrLayerDeviceInfo>(dlsym(h, "o2gAfrLayerDeviceInfo"));
            instanceInfo = reinterpret_cast<PFN_o2gAfrLayerInstanceInfo>(dlsym(h, "o2gAfrLayerInstanceInfo"));
        }
        CHECK(counters != nullptr && deviceInfo != nullptr && instanceInfo != nullptr);
    }
    void* icd = dlopen(icdMap.substr(icdMap.find('/')).c_str(), RTLD_NOW | RTLD_NOLOAD);
    auto icdInt = [&](const char* sym) { return reinterpret_cast<int (*)()>(dlsym(icd, sym))(); };
    auto icdInt2 = [&](const char* sym, int a, int b) { return reinterpret_cast<int (*)(int, int)>(dlsym(icd, sym))(a, b); };
    O2gAfrLayerCounters before{}, after{};
    if (counters) counters(&before);

    // routed: a command buffer, a fence and two semaphores, as a game has them
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkSemaphore acq = VK_NULL_HANDLE, done = VK_NULL_HANDLE;
    if (c.routed) {
        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        CHECK(DPROC(vkCreateCommandPool)(dev, &pci, nullptr, &pool) == VK_SUCCESS);
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool = pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        CHECK(DPROC(vkAllocateCommandBuffers)(dev, &ai, &cb) == VK_SUCCESS);
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        CHECK(DPROC(vkCreateFence)(dev, &fci, nullptr, &fence) == VK_SUCCESS);
        VkSemaphoreCreateInfo sci2{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        CHECK(DPROC(vkCreateSemaphore)(dev, &sci2, nullptr, &acq) == VK_SUCCESS);
        CHECK(DPROC(vkCreateSemaphore)(dev, &sci2, nullptr, &done) == VK_SUCCESS);
    }

    // A few frames: acquire, submit, present.
    for (int f = 0; f < kFrames; ++f) {
        uint32_t idx = 99;
        if (c.routed) {
            CHECK(DPROC(vkWaitForFences)(dev, 1, &fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
            CHECK(DPROC(vkResetFences)(dev, 1, &fence) == VK_SUCCESS);
        }
        CHECK(DPROC(vkAcquireNextImageKHR)(dev, sc, UINT64_MAX, acq, VK_NULL_HANDLE, &idx) == VK_SUCCESS);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        if (c.routed) {
            VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            CHECK(DPROC(vkResetCommandBuffer)(cb, 0) == VK_SUCCESS);
            CHECK(DPROC(vkBeginCommandBuffer)(cb, &bi) == VK_SUCCESS);
            CHECK(DPROC(vkEndCommandBuffer)(cb) == VK_SUCCESS);
            si.waitSemaphoreCount = 1;
            si.pWaitSemaphores = &acq;
            si.pWaitDstStageMask = &stage;
            si.commandBufferCount = 1;
            si.pCommandBuffers = &cb;
            si.signalSemaphoreCount = 1;
            si.pSignalSemaphores = &done;
        }
        CHECK(DPROC(vkQueueSubmit)(queue, 1, &si, fence) == VK_SUCCESS);
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.swapchainCount = 1;
        pi.pSwapchains = &sc;
        pi.pImageIndices = &idx;
        if (c.routed) {
            pi.waitSemaphoreCount = 1;
            pi.pWaitSemaphores = &done;
        }
        CHECK(DPROC(vkQueuePresentKHR)(queue, &pi) == VK_SUBOPTIMAL_KHR);  // the driver's result, unchanged
    }
    if (c.routed) CHECK(DPROC(vkDeviceWaitIdle)(dev) == VK_SUCCESS);
    // every call reached the driver exactly once (routed: plus the layer's own submits)
    CHECK(icdInt("o2gFakeIcdPresents") == kFrames && icdInt("o2gFakeIcdAcquires") == kFrames);
    CHECK(c.routed ? icdInt("o2gFakeIcdSubmits") > kFrames : icdInt("o2gFakeIcdSubmits") == kFrames);

    O2gAfrDeviceInfo info{};
    if (counters) {
        counters(&after);
        CHECK(after.activeInstances == (c.layerActive ? 1u : 0u));
        CHECK(after.activeDevices == (c.layerActive ? 1u : 0u));
        CHECK(after.devicesCreated == 1);  // one vkCreateDevice went through the layer
        CHECK(after.presents - before.presents == (c.layerActive ? uint64_t(kFrames) : 0u));
        CHECK(deviceInfo(dev, &info) == 0);
        O2gAfrInstanceInfo ii{};
        CHECK(instanceInfo(inst, &ii) == 0);
        if (c.layerActive) {
            // what the game saw, recorded by the layer behind the real loader
            CHECK(ii.gate == 0 && ii.gpusBelow == driverGpus && ii.gpusShown == shownGpus);
            CHECK(ii.enumerateCalls >= 2 && ii.groupCalls == 2 && ii.groupsShown == shownGpus);
            if (ii.gpusShown != shownGpus) std::fprintf(stderr, "[%s] below %u shown %u\n", c.name, ii.gpusBelow, ii.gpusShown);
        } else {
            CHECK(ii.gate != 0 && ii.enumerateCalls == 0 && ii.groupCalls == 0);
        }
        CHECK(info.active == (c.layerActive ? 1u : 0u));
        CHECK(info.twinPlanned == (c.twinPlanned ? 1u : 0u));
        CHECK(info.twinCreated == (c.twinCreated ? 1u : 0u) && info.twinLive == (c.twinCreated ? 1u : 0u));
        // the twin's queue got its dispatch pointer through the real loader's callback
        CHECK(info.twinQueueReady == (c.twinCreated ? 1u : 0u));
        // VK_EXT_external_memory_host (and VK_KHR_external_semaphore_fd where the driver has it)
        CHECK(info.gameExtensionsAdded == (c.twinCreated ? (c.routed ? 2u : 1u) : 0u));
        if (c.twinCreated && !info.twinQueueReady) std::fprintf(stderr, "[%s] %s\n", c.name, info.twinNote);
        if (c.layerActive) {
            CHECK(info.physicalDeviceCount == driverGpus && info.gameGpuIndex == 0);
            CHECK(info.queuesSeen == 1 && info.frame == kFrames && info.submits == kFrames);
            CHECK(info.submitsForwarded == (c.routed ? kFrames / 2u : kFrames));  // to GPU0
            CHECK(info.routeState == (c.routed ? 1u : 0u));
            if (c.routed) {
                if (info.routeState != 1) std::fprintf(stderr, "[%s] route: %s\n", c.name, info.routeNote);
                // odd frames on the twin's queue (device 1), the game's signals on the order queue (device 0, index 1)
                CHECK(info.routedGpu1 == kFrames / 2u && info.routedGpu0 == kFrames / 2u && info.fallbacks == 0);
                // twin queue: the twin images' first layout, then per GPU1 frame its submit, the
                // layout for the copy, the link's copy-out and the layout back
                CHECK(icdInt2("o2gFakeIcdQueueSubmits", 1, 0) == 1 + 4 * (kFrames / 2) &&
                      icdInt2("o2gFakeIcdQueueSubmits", 0, 0) == kFrames / 2);
                // order queue: each frame's signals, plus per GPU1 frame the link's copy-in and the ready batch
                CHECK(icdInt2("o2gFakeIcdQueueSubmits", 0, 1) == kFrames + 2 * (kFrames / 2));
                // the link (core/link FrameLink): one copy out of GPU1 and one into GPU0 per crossing,
                // recorded only (the fake driver runs no commands), through a 3-slot host ring
                // imported on both devices (640x360 BGRA: 921600 bytes a slot)
                CHECK(icdInt("o2gFakeIcdCopiesOut") == kFrames / 2 && icdInt("o2gFakeIcdCopiesIn") == kFrames / 2);
                CHECK(icdInt("o2gFakeIcdBarriers2") > 0 && icdInt("o2gFakeIcdHostImports") == 2);
                CHECK(info.linkHostBytes == 3 * 921600u && info.linkCopies == kFrames / 2u);
                CHECK(icdInt("o2gFakeIcdLiveBuffers") == 2 && icdInt("o2gFakeIcdLiveMemory") == 3 + 2);
                CHECK(info.handoffs == kFrames / 2u && info.acquireWaitsMoved == kFrames / 2u && info.twinCmdBuffers == 1);
                CHECK(icdInt("o2gFakeIcdBadWaits") == 0);
                // the present path: GPU1's frames crossed to GPU0 before their present
                CHECK(info.crossings == kFrames / 2u && info.crossSkipped == 0 && info.twinImages == 3);
                CHECK(icdInt("o2gFakeIcdLiveImages") == 3);
            }
            CHECK(info.submitsWouldGpu1 == (c.twinPlanned ? kFrames / 2u : 0u));
            CHECK(info.swapchainsLive == 1 && info.swapchainImages == 3);
            CHECK(info.acquires == kFrames && info.presentedImages == kFrames && info.swapchainAnomalies == 0);
        } else {
            CHECK(info.submits == 0 && info.frame == 0 && info.swapchainsLive == 0);  // nothing hooked
        }
    }
    std::string fd = gpuFd();
    CHECK(fd.empty());

    if (c.routed) {
        DPROC(vkDestroySemaphore)(dev, acq, nullptr);
        DPROC(vkDestroySemaphore)(dev, done, nullptr);
        DPROC(vkDestroyFence)(dev, fence, nullptr);
        DPROC(vkDestroyCommandPool)(dev, pool, nullptr);
    }
    DPROC(vkDestroySwapchainKHR)(dev, sc, nullptr);
    IPROC(vkDestroySurfaceKHR)(inst, surface, nullptr);
    CHECK(icdInt("o2gFakeIcdLiveSwapchains") == 0 && icdInt("o2gFakeIcdLiveSurfaces") == 0);
    DPROC(vkDestroyDevice)(dev, nullptr);
    CHECK(icdInt("o2gFakeIcdLiveDevices") == 0);
    // the layer's semaphores and twin command buffers went with the device
    CHECK(icdInt("o2gFakeIcdLiveSemaphores") == 0 && icdInt("o2gFakeIcdLiveFences") == 0 &&
          icdInt("o2gFakeIcdLiveCommandBuffers") == 0 && icdInt("o2gFakeIcdLivePools") == 0 &&
          icdInt("o2gFakeIcdLiveImages") == 0 && icdInt("o2gFakeIcdLiveMemory") == 0 &&
          icdInt("o2gFakeIcdLiveBuffers") == 0 && icdInt("o2gFakeIcdLiveQueryPools") == 0);
    if (counters) {
        O2gAfrLayerCounters end{};
        counters(&end);
        CHECK(end.liveDevices == 0);
    }
    {
        std::string drvLog = reinterpret_cast<const char* (*)()>(dlsym(icd, "o2gFakeIcdCallLog"))();
        const std::string twinExt = c.routed ? "ext=[VK_KHR_swapchain,VK_EXT_external_memory_host,VK_KHR_external_semaphore_fd]"
                                             : "ext=[VK_KHR_swapchain,VK_EXT_external_memory_host]";
        bool twinCall = drvLog.find("CreateDevice P1 " + twinExt) != std::string::npos;
        CHECK(twinCall == c.twinCreated);
        // The game's device: the link's extension added only where the twin is
        // created, and every name is one the fake driver reports for GPU0.
        const std::string gameLine = c.twinCreated ? "CreateDevice P0 " + twinExt + "\n" : "CreateDevice P0 ext=[VK_KHR_swapchain]\n";
        CHECK(drvLog.find(gameLine) != std::string::npos);
        size_t at = drvLog.find("CreateDevice P0 ext=[");
        if (at != std::string::npos) {
            at += std::strlen("CreateDevice P0 ext=[");
            std::string list = drvLog.substr(at, drvLog.find(']', at) - at) + ",";
            for (size_t p = 0, q; (q = list.find(',', p)) != std::string::npos; p = q + 1) {
                std::string name = list.substr(p, q - p);
                bool reported = false;
                for (const std::string& e : gpu0Ext) reported |= e == name;
                CHECK(reported);
                if (!reported) std::fprintf(stderr, "[%s] %s not reported by the driver\n", c.name, name.c_str());
            }
        }
        CHECK((drvLog.find("CreateDevice P1") != std::string::npos) == c.twinCreated);  // no device on GPU1 otherwise
    }
    // The driver's call log, before vkDestroyInstance unloads the driver.
    if (FILE* f = std::fopen(logPath(c.name).c_str(), "w")) {
        std::fputs(reinterpret_cast<const char* (*)()>(dlsym(icd, "o2gFakeIcdCallLog"))(), f);
        std::fclose(f);
    }
    IPROC(vkDestroyInstance)(inst, nullptr);
#undef DPROC
#undef IPROC
    std::printf("[%s] layer %s, twin %s, routing %s, %d frames, %d checks, %d failed\n", c.name,
                layerMap.empty() ? "not loaded" : (info.active ? "loaded, hooks on" : "loaded, pass-through"),
                info.twinCreated ? "created (fake driver)" : info.twinPlanned ? "planned, not created" : "none",
                info.routeState == 1 ? "on" : "off", kFrames, checks, fails);
    return fails ? 1 : 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && !std::strcmp(argv[1], "--case")) {
        for (const Case& c : kCases)
            if (!std::strcmp(c.name, argv[2])) return runCase(c);
        return 2;
    }

    std::string problem = sandboxProblem();
    if (!problem.empty()) {
        std::fprintf(stderr, "not in the GPU-free sandbox (%s): refusing; run tests/run_loader_test.sh\n",
                     problem.c_str());
        return kSkip;
    }

    int failed = 0;
    for (const Case& c : kCases) {
        pid_t pid = fork();
        if (pid == 0) {
            // Only the fake driver and only this layer; the system's implicit
            // layers stay off, and nothing in the user's data folders is read.
            setenv("VK_DRIVER_FILES", O2G_FAKE_ICD_JSON, 1);
            setenv("VK_ADD_IMPLICIT_LAYER_PATH", O2G_LAYER_MANIFEST_DIR, 1);
            setenv("VK_LOADER_LAYERS_DISABLE", "~implicit~", 1);
            setenv("VK_LOADER_LAYERS_ALLOW", "VK_LAYER_OPEN2GPU_afr", 1);
            for (const char* v : {"VK_ICD_FILENAMES", "VK_ADD_DRIVER_FILES", "VK_INSTANCE_LAYERS", "VK_LAYER_PATH",
                                  "VK_ADD_LAYER_PATH", "VK_IMPLICIT_LAYER_PATH", "VK_LOADER_LAYERS_ENABLE",
                                  "XDG_DATA_DIRS", "XDG_CONFIG_DIRS", "XDG_DATA_HOME", "XDG_CONFIG_HOME",
                                  "OPEN2GPU_AFR", "DISABLE_OPEN2GPU_AFR", "OPEN2GPU_AFR_TEST_HOOKS"})
                unsetenv(v);
            setenv("XDG_DATA_DIRS", "/nonexistent", 1);
            setenv("XDG_CONFIG_DIRS", "/nonexistent", 1);
            setenv("O2G_FAKE_ICD_GPUS", c.gpus, 1);
            if (c.vendor) setenv("O2G_FAKE_ICD_VENDOR", c.vendor, 1); else unsetenv("O2G_FAKE_ICD_VENDOR");
            if (c.routed) setenv("O2G_FAKE_ICD_ROUTE", "1", 1); else unsetenv("O2G_FAKE_ICD_ROUTE");
            if (c.hooks) setenv("OPEN2GPU_AFR_TEST_HOOKS", c.hooks, 1);
            if (c.loaderDisable) {  // the loader's own switch for one layer by name
                setenv("VK_LOADER_LAYERS_DISABLE", "VK_LAYER_OPEN2GPU_afr", 1);
                unsetenv("VK_LOADER_LAYERS_ALLOW");
            }
            if (c.afr) setenv("OPEN2GPU_AFR", c.afr, 1);
            if (c.disable) setenv("DISABLE_OPEN2GPU_AFR", c.disable, 1);
            execl("/proc/self/exe", argv[0], "--case", c.name, (char*)nullptr);
            _exit(3);
        }
        int st = 0;
        waitpid(pid, &st, 0);
        int code = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
        if (code == kSkip) return kSkip;
        if (code != 0) {
            std::fprintf(stderr, "case %s failed (exit %d)\n", c.name, code);
            failed++;
        }
    }
    // Pass-through, byte for byte on the driver's call log.
    auto slurp = [](const std::string& p) {
        std::ifstream f(p);
        return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    };
    std::string ref = slurp(logPath("no_env"));
    int logLines = 0;
    for (char ch : ref) logLines += ch == '\n';
    if (ref.empty()) {
        std::fprintf(stderr, "no driver call log for no_env\n");
        failed++;
    }
    for (const char* name : kSameLogAsNoEnv) {
        std::string got = slurp(logPath(name));
        if (got != ref) {
            size_t i = 0;
            while (i < got.size() && i < ref.size() && got[i] == ref[i]) ++i;
            std::fprintf(stderr, "driver call log of %s differs from no_env at byte %zu\n", name, i);
            failed++;
        }
    }
    std::printf("driver call log: %zu cases equal to no_env byte for byte (%d calls)\n",
                sizeof kSameLogAsNoEnv / sizeof kSameLogAsNoEnv[0], logLines);
    std::string on = slurp(logPath("active_two_gpus"));
    if (on == ref) {
        std::fprintf(stderr, "driver call log with hooks on equals no_env: comparison not sensitive\n");
        failed++;
    }
    std::printf("loader_load_test: %zu cases, %d failed\n", sizeof kCases / sizeof kCases[0], failed);
    return failed ? 1 : 0;
}
