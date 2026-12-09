// Open2GPU layer: tests for the steps toward the AFR path, on a fake loader
// and a fake driver that log every call (tests/fake_env.h). No Vulkan loader,
// no GPU driver. SPDX-License-Identifier: MIT
#include "fake_env.h"
#include "routing.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <deque>
#include <map>
#include <set>
#include <string>

#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef O2G_LAYER_PATH
#error "O2G_LAYER_PATH must name the built layer library"
#endif

using fake::E;
using fake::L;

namespace {

int gChecks = 0, gFailed = 0;
std::string gTest;
#define CHECK(cond)                                                                                  \
    do {                                                                                             \
        ++gChecks;                                                                                   \
        if (!(cond)) {                                                                               \
            ++gFailed;                                                                               \
            std::fprintf(stderr, "FAIL [%s] %s:%d: %s\n", gTest.c_str(), __FILE__, __LINE__, #cond); \
        }                                                                                            \
    } while (0)

void setEnv(const char* afr, const char* hooks, const char* disable = nullptr) {
    if (afr) setenv("OPEN2GPU_AFR", afr, 1); else unsetenv("OPEN2GPU_AFR");
    if (hooks) setenv("OPEN2GPU_AFR_TEST_HOOKS", hooks, 1); else unsetenv("OPEN2GPU_AFR_TEST_HOOKS");
    if (disable) setenv("DISABLE_OPEN2GPU_AFR", disable, 1); else unsetenv("DISABLE_OPEN2GPU_AFR");
}

// What the game saw.
struct GameView {
    uint32_t gpus = 0, groups = 0, extensions = 0;
    std::vector<std::string> names;
    std::vector<int> gpuIndex;                // driver index of each GPU the game got
    std::vector<std::vector<int>> groupGpus;  // driver indices per device group
    VkResult createDevice = VK_ERROR_UNKNOWN;
    std::string driverLog;
};

using Inspect = std::function<void(VkInstance, VkDevice, VkQueue)>;

// What the fake loader offers and what the game puts in its device chain.
struct Options {
    bool deviceCallback = true;  // VK_LOADER_LAYER_CREATE_DEVICE_CALLBACK in the instance chain
    bool dataCallback = true;    // VK_LOADER_DATA_CALLBACK in the device chain
    bool unknownStruct = false;  // a struct the twin chain copy does not know
    std::vector<const char*> gameExt = {"VK_KHR_swapchain"};  // the game's device extensions
    bool timeline = true;        // the game enables timeline semaphores
    bool rich = false;           // frames with command buffers, semaphores and fences (else empty submits)
    bool submit2 = false;        // rich: the second submit of a frame uses vkQueueSubmit2
    bool unknownSubmitStruct = false;  // rich: frame 3's first submit carries a struct the layer does not plan
    unsigned seed = 1;           // the simulated GPUs' completion order
    int failSubmitOnQueue = -1, failSubmitSkip = 0, failImportAt = -1, failAllocOnDevice = -1;  // fake driver failures
    bool failSubmitOnce = false;     // only that one submit fails
    VkResult failSubmitResult = VK_ERROR_DEVICE_LOST;  // the failing submit's error
    bool stallTwinAfterFailedImport = false;  // GPU1 does not finish in the host wait after a failed import
    bool failAllocInGameOnly = false;  // only the game's own allocations (in the frame loop) fail
    int unknownStructFrame = 3;  // with unknownSubmitStruct
    bool rudeEnd = false;        // rich: no wait at the end, the game's objects are left; vkDestroyDevice right away
    int failImageOnDevice = -1;
    int recreateAt = -1;         // rich: the game recreates its swapchain before this frame
    VkExtent2D recreateExtent{800, 450};  // the size of a recreated swapchain
    int minimiseAt = -1;         // rich: two acquires return OUT_OF_DATE at this frame (the game recreates)
    int presentResultAt = -1;    // rich: this frame's present returns presentResult
    bool acquireViaTransfer = false;  // rich: the transfer queue waits the acquire and hands on a semaphore A waits
    bool slowPresents = false;   // presents run only when the game acquires or waits for the device
    bool leaveSwapchain = false; // the game destroys its device with its swapchain still there
    bool leaveInstance = false;  // the game ends without destroying anything (the process exits next)
    bool twinHangsAtEnd = false; // at the end, GPU1's queue no longer moves (host waits on it time out)
    VkResult presentResult = VK_ERROR_OUT_OF_DATE_KHR;
    bool noSync2 = false;              // the GPUs lack synchronization2
    int game13 = 0;                    // the game's chain: 1 Vulkan 1.3 features without synchronization2, 2 with,
                                       // 3 the synchronization2 struct on
    bool surfaceNoTransferDst = false; // the surface does not allow transfer-destination images
    int failHostImportOnDevice = -1;   // the link's host-memory import fails on this device
    bool presentViaTransfer = false;   // rich: the game presents from its transfer queue (another family)
    bool acquireInPresent = false;     // rich: no submit waits the acquire; the present does
    VkFormat swapFormat = VK_FORMAT_B8G8R8A8_UNORM;  // the game's swapchain format
    uint32_t d3d12FenceMask = 0;       // bit i: GPU i reports D3D12_FENCE semaphores (export and import)
};
Options gOpt;

// The rich game's frames: per frame slot (3) two command buffers, an acquire
// semaphore, a render-done semaphore and a fence; one timeline semaphore
// across frames. Submit A waits the acquire and signals the timeline (2f+1);
// submit B waits that value and signals render-done, the timeline (2f+2) and
// the fence; the present waits render-done. The game waits the slot's fence
// before it reuses the slot, and waits for the device at the end.
struct RichGame {
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cb[3][2] = {};
    VkSemaphore acquire[3] = {}, done[3] = {}, mid[3] = {}, xfer[3] = {}, timeline = VK_NULL_HANDLE;
    VkFence fence[3] = {};
    VkQueue transfer = VK_NULL_HANDLE;  // a second queue, other family: one empty submit per frame
    uint64_t afterQueueIdle = 0;  // the timeline's value right after vkQueueWaitIdle
    std::vector<VkResult> presentResults;
    std::vector<VkResult> submitErrors;  // a game submit's error: the game stops there, as a game does
    int recreations = 0;
    bool fencesAfterQueueIdle = false;
};
RichGame gRich;

void playRich(PFN_vkGetDeviceProcAddr gdpa, VkDevice dev, VkQueue queue, VkSwapchainKHR& sc, int frames) {
#define DPROC(n) reinterpret_cast<PFN_##n>(gdpa(dev, #n))
    RichGame& g = gRich;
    VkQueue transfer = g.transfer;
    g = {};
    g.transfer = transfer;
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = 0;
    DPROC(vkCreateCommandPool)(dev, &pci, nullptr, &g.pool);
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = g.pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 2;
    if (gOpt.failAllocInGameOnly) E.gameAllocated = true;  // the fake fails GPU1's allocations from here on
    for (auto& c : g.cb) {
        DPROC(vkAllocateCommandBuffers)(dev, &ai, c);
        for (VkCommandBuffer x : c) reinterpret_cast<fake::Obj*>(x)->key = fake::dev(dev)->obj.key;  // the trampoline
    }
    VkSemaphoreCreateInfo bci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    for (int i = 0; i < 3; ++i) {
        DPROC(vkCreateSemaphore)(dev, &bci, nullptr, &g.acquire[i]);
        DPROC(vkCreateSemaphore)(dev, &bci, nullptr, &g.done[i]);
        DPROC(vkCreateSemaphore)(dev, &bci, nullptr, &g.mid[i]);
        DPROC(vkCreateSemaphore)(dev, &bci, nullptr, &g.xfer[i]);
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        DPROC(vkCreateFence)(dev, &fci, nullptr, &g.fence[i]);
    }
    VkSemaphoreTypeCreateInfo tci{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    tci.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo tlci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &tci};
    DPROC(vkCreateSemaphore)(dev, &tlci, nullptr, &g.timeline);

    for (int f = 0; f < frames; ++f) {
        int k = f % 3;
        DPROC(vkWaitForFences)(dev, 1, &g.fence[k], VK_TRUE, UINT64_MAX);
        DPROC(vkResetFences)(dev, 1, &g.fence[k]);
        // a new swapchain, as a game does after a resize: wait, recreate from the old one, destroy it
        auto recreate = [&] {
            DPROC(vkDeviceWaitIdle)(dev);
            VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
            sci.imageExtent = gOpt.recreateExtent;
            sci.minImageCount = 3;
            sci.imageFormat = gOpt.swapFormat;
            sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
            sci.oldSwapchain = sc;
            VkSwapchainKHR fresh = VK_NULL_HANDLE;
            DPROC(vkCreateSwapchainKHR)(dev, &sci, nullptr, &fresh);
            DPROC(vkDestroySwapchainKHR)(dev, sc, nullptr);
            sc = fresh;
            g.recreations++;
        };
        if (f == gOpt.recreateAt) recreate();
        if (f == gOpt.minimiseAt) E.outOfDateAcquires = 2;
        uint32_t idx = 0;
        while (DPROC(vkAcquireNextImageKHR)(dev, sc, UINT64_MAX, g.acquire[k], VK_NULL_HANDLE, &idx) ==
               VK_ERROR_OUT_OF_DATE_KHR)
            recreate();  // minimised: the acquire semaphore was not signalled, so it is used again
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        for (VkCommandBuffer c : g.cb[k]) {
            DPROC(vkResetCommandBuffer)(c, 0);
            DPROC(vkBeginCommandBuffer)(c, &bi);
            DPROC(vkEndCommandBuffer)(c);
        }
        // A: wait the acquire, signal timeline 2f+1
        uint64_t va = 2 * f + 1, vb = 2 * f + 2, zero = 0;
        VkTimelineSemaphoreSubmitInfo tla{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
        tla.waitSemaphoreValueCount = gOpt.acquireInPresent ? 0 : 1;
        tla.pWaitSemaphoreValues = &zero;
        uint64_t sigA[2] = {va, 0};
        tla.signalSemaphoreValueCount = 2;
        tla.pSignalSemaphoreValues = sigA;
        VkProtectedSubmitInfo prot{VK_STRUCTURE_TYPE_PROTECTED_SUBMIT_INFO, nullptr, VK_FALSE};
        if (gOpt.unknownSubmitStruct && f == gOpt.unknownStructFrame) tla.pNext = &prot;
        VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo xs{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        if (gOpt.acquireViaTransfer) {  // the transfer queue takes the acquire, A waits its hand-on
            xs.waitSemaphoreCount = 1;
            xs.pWaitSemaphores = &g.acquire[k];
            xs.pWaitDstStageMask = &stage;
            xs.signalSemaphoreCount = 1;
            xs.pSignalSemaphores = &g.xfer[k];
            DPROC(vkQueueSubmit)(g.transfer, 1, &xs, VK_NULL_HANDLE);
        }
        VkSubmitInfo sa{VK_STRUCTURE_TYPE_SUBMIT_INFO, &tla};
        sa.waitSemaphoreCount = gOpt.acquireInPresent ? 0 : 1;
        sa.pWaitSemaphores = gOpt.acquireViaTransfer ? &g.xfer[k] : &g.acquire[k];
        sa.pWaitDstStageMask = &stage;
        sa.commandBufferCount = 1;
        sa.pCommandBuffers = &g.cb[k][0];
        VkSemaphore sigsA[2] = {g.timeline, g.mid[k]};  // A also signals a binary semaphore B waits
        sa.signalSemaphoreCount = 2;
        sa.pSignalSemaphores = sigsA;
        if (VkResult e = DPROC(vkQueueSubmit)(queue, 1, &sa, VK_NULL_HANDLE); e != VK_SUCCESS) {
            g.submitErrors.push_back(e);
            return;  // no waits: the device may be lost (the run ends as with rudeEnd)
        }
        // B: wait timeline 2f+1, signal render-done and timeline 2f+2, fence
        if (gOpt.submit2) {
            VkSemaphoreSubmitInfo w[2] = {{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}, {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}};
            w[0].semaphore = g.timeline;
            w[0].value = va;
            w[0].stageMask = VK_PIPELINE_STAGE_2_COPY_BIT;  // a stage above bit 31 (no vkQueueSubmit bit of its own)
            w[1].semaphore = g.mid[k];
            w[1].stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            VkSemaphoreSubmitInfo sg[2] = {{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}, {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO}};
            sg[0].semaphore = g.done[k];
            sg[1].semaphore = g.timeline;
            sg[1].value = vb;
            VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
            cbi.commandBuffer = g.cb[k][1];
            VkSubmitInfo2 s2{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
            s2.waitSemaphoreInfoCount = 2;
            s2.pWaitSemaphoreInfos = w;
            s2.commandBufferInfoCount = 1;
            s2.pCommandBufferInfos = &cbi;
            s2.signalSemaphoreInfoCount = 2;
            s2.pSignalSemaphoreInfos = sg;
            if (VkResult e = DPROC(vkQueueSubmit2)(queue, 1, &s2, g.fence[k]); e != VK_SUCCESS) {
                g.submitErrors.push_back(e);
                return;
            }
        } else {
            uint64_t sigv[2] = {0, vb}, waitv[2] = {va, 0};
            VkTimelineSemaphoreSubmitInfo tlb{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
            tlb.waitSemaphoreValueCount = 2;
            tlb.pWaitSemaphoreValues = waitv;
            tlb.signalSemaphoreValueCount = 2;
            tlb.pSignalSemaphoreValues = sigv;
            VkSemaphore sigs[2] = {g.done[k], g.timeline};
            VkPipelineStageFlags all[2] = {VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT};
            VkSemaphore waitsB[2] = {g.timeline, g.mid[k]};
            VkSubmitInfo sb{VK_STRUCTURE_TYPE_SUBMIT_INFO, &tlb};
            sb.waitSemaphoreCount = 2;
            sb.pWaitSemaphores = waitsB;
            sb.pWaitDstStageMask = all;
            sb.commandBufferCount = 1;
            sb.pCommandBuffers = &g.cb[k][1];
            sb.signalSemaphoreCount = 2;
            sb.pSignalSemaphores = sigs;
            if (VkResult e = DPROC(vkQueueSubmit)(queue, 1, &sb, g.fence[k]); e != VK_SUCCESS) {
                g.submitErrors.push_back(e);
                return;
            }
        }
        VkSubmitInfo empty{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        if (!gOpt.acquireViaTransfer) DPROC(vkQueueSubmit)(g.transfer, 1, &empty, VK_NULL_HANDLE);
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        VkSemaphore presentWaits[2] = {g.done[k], g.acquire[k]};
        pi.waitSemaphoreCount = gOpt.acquireInPresent ? 2 : 1;
        pi.pWaitSemaphores = presentWaits;
        pi.swapchainCount = 1;
        pi.pSwapchains = &sc;
        pi.pImageIndices = &idx;
        if (f == gOpt.presentResultAt) E.presentResult = gOpt.presentResult;
        g.presentResults.push_back(DPROC(vkQueuePresentKHR)(gOpt.presentViaTransfer ? g.transfer : queue, &pi));
        E.presentResult = VK_SUBOPTIMAL_KHR;
        if (g.presentResults.back() == VK_ERROR_OUT_OF_DATE_KHR) recreate();
    }
    if (gOpt.rudeEnd) return;
    DPROC(vkQueueWaitIdle)(queue);  // all of the queue's work, and so all its signals, done
    g.afterQueueIdle = E.sim.value(fake::hnd(g.timeline));
    g.fencesAfterQueueIdle = true;
    for (int i = 0; i < 3 && i < frames; ++i) g.fencesAfterQueueIdle &= E.sim.fenceSignaled(fake::hnd(g.fence[i]));
    DPROC(vkDeviceWaitIdle)(dev);
}

void destroyRich(PFN_vkGetDeviceProcAddr gdpa, VkDevice dev) {
    RichGame& g = gRich;
    for (int i = 0; i < 3; ++i) {
        DPROC(vkDestroySemaphore)(dev, g.acquire[i], nullptr);
        DPROC(vkDestroySemaphore)(dev, g.done[i], nullptr);
        DPROC(vkDestroySemaphore)(dev, g.mid[i], nullptr);
        DPROC(vkDestroySemaphore)(dev, g.xfer[i], nullptr);
        DPROC(vkDestroyFence)(dev, g.fence[i], nullptr);
    }
    DPROC(vkDestroySemaphore)(dev, g.timeline, nullptr);
    DPROC(vkDestroyCommandPool)(dev, g.pool, nullptr);
#undef DPROC
}

// A small game: instance, GPU list, device with a feature chain, a queue, a
// swapchain and a few frames, then teardown. With viaLayer the calls go
// through the layer and the fake loader's chain info; without, straight to
// the driver.
GameView play(bool viaLayer, const char* engine, int frames = 4, const Inspect& inspect = {}) {
    E.reset();
    E.failSubmitOnQueue = gOpt.failSubmitOnQueue;
    E.failSubmitSkip = gOpt.failSubmitSkip;
    E.failSubmitOnce = gOpt.failSubmitOnce;
    E.failSubmitResult = gOpt.failSubmitResult;
    E.failImportAt = gOpt.failImportAt;
    E.stallTwinAfterFailedImport = gOpt.stallTwinAfterFailedImport;
    E.failAllocOnDevice = gOpt.failAllocOnDevice;
    E.failAllocArmedByTest = gOpt.failAllocInGameOnly;
    E.failImageOnDevice = gOpt.failImageOnDevice;
    E.slowPresents = gOpt.slowPresents;
    E.noSync2 = gOpt.noSync2;
    E.surfaceNoTransferDst = gOpt.surfaceNoTransferDst;
    E.failHostImportOnDevice = gOpt.failHostImportOnDevice;
    E.d3d12FenceMask = gOpt.d3d12FenceMask;
    GameView v;
    PFN_vkGetInstanceProcAddr gipa = viaLayer ? L.gipa : fake::Gipa;

    // instance
    VkLayerInstanceLink link{nullptr, fake::Gipa, nullptr};
    VkLayerInstanceCreateInfo dataCb{VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO, nullptr, VK_LOADER_DATA_CALLBACK};
    dataCb.u.pfnSetInstanceLoaderData = fake::SetInstanceLoaderData;
    VkLayerInstanceCreateInfo devCb{VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO, &dataCb,
                                    VK_LOADER_LAYER_CREATE_DEVICE_CALLBACK};
    devCb.u.layerDevice.pfnLayerCreateDevice = fake::LayerCreateDevice;
    devCb.u.layerDevice.pfnLayerDestroyDevice = fake::LayerDestroyDevice;
    VkLayerInstanceCreateInfo linkInfo{VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO,
                                       gOpt.deviceCallback ? static_cast<const void*>(&devCb) : &dataCb,
                                       VK_LAYER_LINK_INFO};
    linkInfo.u.pLayerInfo = &link;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pEngineName = engine;
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    if (viaLayer) ici.pNext = &linkInfo;
    VkInstance inst = VK_NULL_HANDLE;
    reinterpret_cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"))(&ici, nullptr, &inst);
#define IPROC(n) reinterpret_cast<PFN_##n>(gipa(inst, #n))

    // GPUs
    IPROC(vkEnumeratePhysicalDevices)(inst, &v.gpus, nullptr);
    std::vector<VkPhysicalDevice> pds(v.gpus);
    IPROC(vkEnumeratePhysicalDevices)(inst, &v.gpus, pds.data());
    IPROC(vkEnumeratePhysicalDeviceGroups)(inst, &v.groups, nullptr);
    std::vector<VkPhysicalDeviceGroupProperties> groups(v.groups, {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES});
    IPROC(vkEnumeratePhysicalDeviceGroups)(inst, &v.groups, groups.data());
    for (VkPhysicalDevice p : pds) v.gpuIndex.push_back(fake::pdIndex(p));
    for (const auto& g : groups) {
        v.groupGpus.emplace_back();
        for (uint32_t i = 0; i < g.physicalDeviceCount; ++i) v.groupGpus.back().push_back(fake::pdIndex(g.physicalDevices[i]));
    }
    for (VkPhysicalDevice p : pds) {
        VkPhysicalDeviceProperties props{};
        IPROC(vkGetPhysicalDeviceProperties)(p, &props);
        v.names.emplace_back(props.deviceName);
    }
    IPROC(vkEnumerateDeviceExtensionProperties)(pds[0], nullptr, &v.extensions, nullptr);
    std::vector<VkExtensionProperties> exts(v.extensions);
    IPROC(vkEnumerateDeviceExtensionProperties)(pds[0], nullptr, &v.extensions, exts.data());

    // device, with a feature chain the twin has to copy
    VkPhysicalDeviceRobustness2FeaturesEXT robust{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    f12.timelineSemaphore = gOpt.timeline ? VK_TRUE : VK_FALSE;
    if (gOpt.unknownStruct) f12.pNext = &robust;
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, f12.pNext};
    f13.synchronization2 = gOpt.game13 == 2 ? VK_TRUE : VK_FALSE;
    VkPhysicalDeviceSynchronization2Features fs2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES, f12.pNext};
    fs2.synchronization2 = VK_TRUE;
    if (gOpt.game13 == 1 || gOpt.game13 == 2) f12.pNext = &f13;
    if (gOpt.game13 == 3) f12.pNext = &fs2;
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12};
    VkLayerDeviceLink belowLink{nullptr, fake::Gipa, fake::Gdpa};  // a layer below the tested one
    VkLayerDeviceLink dlink{&belowLink, fake::Gipa, fake::Gdpa};
    E.belowLink = &belowLink;
    VkLayerDeviceCreateInfo ddata{VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO, &f2, VK_LOADER_DATA_CALLBACK};
    ddata.u.pfnSetDeviceLoaderData = fake::SetDeviceLoaderData;
    VkLayerDeviceCreateInfo dlinkInfo{VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO,
                                      gOpt.dataCallback ? static_cast<const void*>(&ddata) : &f2, VK_LAYER_LINK_INFO};
    dlinkInfo.u.pLayerInfo = &dlink;
    float prio = 1.0f;
    VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    q.queueCount = 1;
    q.pQueuePriorities = &prio;
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.pNext = viaLayer ? static_cast<const void*>(&dlinkInfo) : &f2;
    VkDeviceQueueCreateInfo qs[2] = {q, q};
    qs[1].queueFamilyIndex = 1;  // rich: a transfer queue too, not routed
    dci.queueCreateInfoCount = gOpt.rich ? 2 : 1;
    dci.pQueueCreateInfos = qs;
    dci.enabledExtensionCount = static_cast<uint32_t>(gOpt.gameExt.size());
    dci.ppEnabledExtensionNames = gOpt.gameExt.data();
    VkDevice dev = VK_NULL_HANDLE;
    v.createDevice = IPROC(vkCreateDevice)(pds[0], &dci, nullptr, &dev);
    if (v.createDevice != VK_SUCCESS) {
        IPROC(vkDestroyInstance)(inst, nullptr);
        v.driverLog = E.joined();
        return v;
    }
    PFN_vkGetDeviceProcAddr gdpa = viaLayer ? IPROC(vkGetDeviceProcAddr) : fake::Gdpa;
#define DPROC(n) reinterpret_cast<PFN_##n>(gdpa(dev, #n))
    VkQueue queue = VK_NULL_HANDLE;
    DPROC(vkGetDeviceQueue)(dev, 0, 0, &queue);
    reinterpret_cast<fake::Obj*>(queue)->key = fake::dev(dev)->obj.key;  // what the loader trampoline does

    VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sci.imageExtent = {640, 360};
    sci.minImageCount = 3;
    sci.imageFormat = gOpt.swapFormat;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    VkSwapchainKHR sc = VK_NULL_HANDLE;
    DPROC(vkCreateSwapchainKHR)(dev, &sci, nullptr, &sc);
    uint32_t ni = 0;
    DPROC(vkGetSwapchainImagesKHR)(dev, sc, &ni, nullptr);
    std::vector<VkImage> imgs(ni);
    DPROC(vkGetSwapchainImagesKHR)(dev, sc, &ni, imgs.data());
    E.rng.seed(gOpt.seed);
    if (gOpt.rich) {
        DPROC(vkGetDeviceQueue)(dev, 1, 0, &gRich.transfer);
        reinterpret_cast<fake::Obj*>(gRich.transfer)->key = fake::dev(dev)->obj.key;
        playRich(gdpa, dev, queue, sc, frames);
        frames = 0;
    }
    for (int f = 0; f < frames; ++f) {
        uint32_t idx = 0;
        DPROC(vkAcquireNextImageKHR)(dev, sc, UINT64_MAX, VK_NULL_HANDLE, VK_NULL_HANDLE, &idx);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        DPROC(vkQueueSubmit)(queue, 1, &si, VK_NULL_HANDLE);
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.swapchainCount = 1;
        pi.pSwapchains = &sc;
        pi.pImageIndices = &idx;
        DPROC(vkQueuePresentKHR)(queue, &pi);
    }
    if (inspect) inspect(inst, dev, queue);
    if (gOpt.leaveInstance) {
        v.driverLog = E.joined();
        return v;
    }
    if (gOpt.rich && !gOpt.rudeEnd && gRich.submitErrors.empty()) destroyRich(gdpa, dev);
    if (gOpt.twinHangsAtEnd) E.hostWaitStall = {10};
    if (!gOpt.leaveSwapchain) DPROC(vkDestroySwapchainKHR)(dev, sc, nullptr);
    DPROC(vkDestroyDevice)(dev, nullptr);
    IPROC(vkDestroyInstance)(inst, nullptr);
#undef DPROC
#undef IPROC
    v.driverLog = E.joined();
    return v;
}

void showFirstDiff(const std::string& a, const std::string& b) {
    size_t i = 0;
    while (i < a.size() && i < b.size() && a[i] == b[i]) ++i;
    size_t ls = a.rfind('\n', i == 0 ? 0 : i - 1);
    ls = (ls == std::string::npos) ? 0 : ls + 1;
    std::fprintf(stderr, "  first difference at byte %zu:\n  without layer: %s\n  with layer:    %s\n", i,
                 a.substr(ls, a.find('\n', ls) - ls).c_str(), b.substr(ls, b.find('\n', ls) - ls).c_str());
}

// With the gate off the driver's call log is byte for byte the log of the
// same game without the layer, and the layer uses no loader callback.
void testPassThroughLog() {
    struct Case {
        const char* name;
        const char* afr;
        const char* hooks;
        const char* disable;
        const char* engine;
    } cases[] = {
        {"OPEN2GPU_AFR=1 only", "1", nullptr, nullptr, "Game"},
        {"test switch 0", "1", "0", nullptr, "Game"},
        {"OPEN2GPU_AFR=0", "0", "1", nullptr, "Game"},
        {"OPEN2GPU_AFR unset", nullptr, "1", nullptr, "Game"},
        {"DISABLE_OPEN2GPU_AFR=1", "1", "1", "1", "Game"},
        {"engine DXVK", "1", "1", nullptr, "DXVK"},
        {"engine vkd3d", "1", "1", nullptr, "vkd3d"},
    };
    for (int rich = 0; rich < 2; ++rich)
    for (const Case& c : cases) {
        gTest = std::string("pass-through log: ") + c.name + (rich ? " (rich game)" : "");
        gOpt = {};
        gOpt.rich = rich;
        gOpt.submit2 = rich && c.engine[0] == 'v';
        setEnv(nullptr, nullptr);
        GameView ref = play(false, c.engine, 7);
        auto refSubmits = E.submitLog;
        setEnv(c.afr, c.hooks, c.disable);
        O2gAfrInstanceInfo ii{};
        GameView got = play(true, c.engine, 7, [&](VkInstance i, VkDevice, VkQueue) { L.instanceInfo(i, &ii); });
        CHECK(E.submitLog == refSubmits && E.misuse.empty() && E.sim.violations().empty());
        CHECK(!ref.driverLog.empty());
        CHECK(ref.gpus == 2 && got.gpus == 2 && got.groups == 2);  // both GPUs, as without the layer
        CHECK(ii.gate != 0 && ii.enumerateCalls == 0 && ii.groupCalls == 0);
        CHECK(got.driverLog == ref.driverLog);
        if (got.driverLog != ref.driverLog) showFirstDiff(ref.driverLog, got.driverLog);
        CHECK(E.loaderLog.empty());
        CHECK(got.gpus == ref.gpus && got.groups == ref.groups && got.names == ref.names &&
              got.extensions == ref.extensions);
    }
    gOpt = {};
    // The comparison is sensitive: with the gate on the layer's own calls show up.
    gTest = "pass-through log: gate on differs";
    setEnv(nullptr, nullptr);
    GameView ref = play(false, "Game");
    setEnv("1", "1");
    GameView on = play(true, "Game");
    CHECK(on.driverLog != ref.driverLog);
}

std::vector<std::string> lines(const std::string& s) {
    std::vector<std::string> out;
    size_t a = 0;
    for (size_t b; (b = s.find('\n', a)) != std::string::npos; a = b + 1) out.push_back(s.substr(a, b - a));
    return out;
}
// Every line of `game` appears in `all`, in the same order.
bool isSubsequence(const std::vector<std::string>& game, const std::vector<std::string>& all) {
    size_t j = 0;
    for (const std::string& l : all)
        if (j < game.size() && l == game[j]) ++j;
    return j == game.size();
}
size_t indexOf(const std::vector<std::string>& v, const std::string& x) {
    for (size_t i = 0; i < v.size(); ++i)
        if (v[i] == x) return i;
    return SIZE_MAX;
}
bool contains(const std::string& hay, const std::string& needle) { return hay.find(needle) != std::string::npos; }

O2gAfrDeviceInfo infoOf(VkDevice d) {
    O2gAfrDeviceInfo i{};
    CHECK(L.deviceInfo(d, &i) == 0);
    return i;
}

// The route history (o2gAfrLayerRouteHistory), checked against the device's
// final route state: the last kept change ends in it, min/max hold every
// state passed through, no change without a kept entry while there is room.
O2gAfrRouteHistory histOf(VkDevice d, uint32_t finalState) {
    O2gAfrRouteHistory h{};
    auto fn = reinterpret_cast<PFN_o2gAfrLayerRouteHistory>(dlsym(L.lib, "o2gAfrLayerRouteHistory"));
    CHECK(fn != nullptr);
    if (!fn) return h;
    CHECK(fn(d, &h) == 0);
    CHECK(fn(nullptr, &h) == -1 && fn(d, nullptr) == -1);
    CHECK(h.current == finalState);
    CHECK(h.kept == (h.changes < 16 ? h.changes : 16));
    CHECK(h.min <= h.initial && h.initial <= h.max && h.min <= h.current && h.current <= h.max);
    uint32_t at = h.initial, lo = at, hi = at;
    uint64_t lastFrame = 0;
    for (uint32_t k = 0; k < h.kept; ++k) {
        CHECK(h.first[k].from == at && h.first[k].to != at && h.first[k].frame >= lastFrame);
        at = h.first[k].to;
        lastFrame = h.first[k].frame;
        lo = at < lo ? at : lo;
        hi = at > hi ? at : hi;
    }
    if (h.changes <= 16) CHECK(at == h.current && lo == h.min && hi == h.max);
    return h;
}
bool histIs(const O2gAfrRouteHistory& h, uint32_t initial, uint32_t mn, uint32_t mx, uint64_t changes) {
    bool ok = h.initial == initial && h.min == mn && h.max == mx && h.changes == changes;
    if (!ok)
        std::fprintf(stderr, "  route history: initial %u min %u max %u changes %llu (want %u %u %u %llu)\n", h.initial,
                     h.min, h.max, (unsigned long long)h.changes, initial, mn, mx, (unsigned long long)changes);
    return ok;
}
bool changeIs(const O2gAfrRouteHistory& h, uint32_t k, uint64_t frame, uint32_t from, uint32_t to) {
    bool ok = k < h.kept && h.first[k].frame == frame && h.first[k].from == from && h.first[k].to == to;
    if (!ok && k < h.kept)
        std::fprintf(stderr, "  route change %u: frame %llu %u -> %u (want frame %llu %u -> %u)\n", k,
                     (unsigned long long)h.first[k].frame, h.first[k].from, h.first[k].to, (unsigned long long)frame,
                     from, to);
    return ok;
}

const std::string kChain = std::to_string(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) + "," +
                           std::to_string(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES);

// Step 1: the twin device on the second GPU, through the loader's callbacks.
void testTwinCreated() {
    gTest = "twin: created on the test driver";
    gOpt = {};
    gOpt.timeline = false;  // the step 1 view: a twin, no routing (tested below)
    setEnv(nullptr, nullptr);
    E.vendor = fake::kTestVendor;
    GameView ref = play(false, "Game");
    setEnv("1", "1");
    O2gAfrDeviceInfo info{};
    O2gAfrRouteHistory hist{};
    std::vector<std::string> loaderDuring;
    bool twinQueueKeySet = false;
    GameView v = play(true, "Game", 4, [&](VkInstance, VkDevice d, VkQueue) {
        info = infoOf(d);
        hist = histOf(d, info.routeState);
        loaderDuring = E.loaderLog;
        twinQueueKeySet = E.devices.size() == 2 && E.devices[1]->queues[0].key == E.devices[1]->obj.key &&
                          E.devices[1]->obj.key != E.devices[0]->obj.key;
    });
    CHECK(v.createDevice == VK_SUCCESS);
    CHECK(info.twinPlanned == 1 && info.twinCreated == 1 && info.twinQueueReady == 1 && info.twinLive == 1);
    CHECK(info.twinGpuIndex == 1 && info.gameGpuIndex == 0);
    CHECK(contains(info.twinNote, "twin created on GPU index 1"));
    CHECK(info.routeState == 0 && contains(info.routeNote, "does not enable timeline semaphores"));
    CHECK(histIs(hist, 0, 0, 0, 0));  // off from the start (S2): never on
    CHECK(twinQueueKeySet);  // the loader's data callback set the twin queue's dispatch pointer
    CHECK(fake::LS.layerGipaPassed == L.gipa);  // the loader stops the chain at this layer
    auto log = lines(v.driverLog);
    // the twin: GPU1, the game's extensions plus the link's, the game's queues and feature chain
    const std::string twinCreate = "CreateDevice P1 ext=[VK_KHR_swapchain,VK_EXT_external_memory_host,"
                                   "VK_KHR_external_semaphore_fd] queues=[0:1] chain=[" + kChain + "] -> D1";
    CHECK(indexOf(log, twinCreate) != SIZE_MAX);
    CHECK(indexOf(log, "GetDeviceQueue D1 0 0 -> Q10") != SIZE_MAX);
    // the game's device, created first, has the same list (step 3) and is otherwise unchanged
    const std::string gameCreateLine = "CreateDevice P0 ext=[VK_KHR_swapchain,VK_EXT_external_memory_host,"
                                       "VK_KHR_external_semaphore_fd] queues=[0:1] chain=[" + kChain + "] -> D0";
    size_t gameCreate = indexOf(log, gameCreateLine);
    CHECK(gameCreate != SIZE_MAX && gameCreate < indexOf(log, twinCreate));
    // teardown: the twin before the game's device, through the loader's callback
    size_t twinDestroy = indexOf(log, "DestroyDevice D1"), gameDestroy = indexOf(log, "DestroyDevice D0");
    CHECK(twinDestroy != SIZE_MAX && gameDestroy != SIZE_MAX && twinDestroy < gameDestroy);
    std::vector<std::string> expectLoader = {"LayerCreateDevice P1", "SetDeviceLoaderData D1 obj10"};
    CHECK(loaderDuring == expectLoader);
    expectLoader.push_back("LayerDestroyDevice D1");
    CHECK(E.loaderLog == expectLoader);
    // every call of the game still reaches the driver, in the same order (its
    // vkCreateDevice with the link's extensions added)
    auto refLines = lines(ref.driverLog);
    size_t refCreate = indexOf(refLines, "CreateDevice P0 ext=[VK_KHR_swapchain] queues=[0:1] chain=[" + kChain + "] -> D0");
    CHECK(refCreate != SIZE_MAX);
    if (refCreate != SIZE_MAX) refLines[refCreate] = gameCreateLine;
    CHECK(isSubsequence(refLines, log));
    // nothing of the game's frames went to the twin
    for (const std::string& l : log)
        if (contains(l, "Q10") || contains(l, " D1 ")) CHECK(l == "GetDeviceQueue D1 0 0 -> Q10");
    gOpt = {};
}

void expectNoTwin(const char* name, const char* noteHas, const std::vector<std::string>& loaderExpect = {}) {
    gTest = std::string("twin: ") + name;
    setEnv("1", "1");
    O2gAfrDeviceInfo info{};
    GameView v = play(true, "Game", 4, [&](VkInstance, VkDevice d, VkQueue) { info = infoOf(d); });
    CHECK(v.createDevice == VK_SUCCESS);  // the game's device is never affected
    CHECK(info.twinCreated == 0 && info.twinLive == 0 && info.twinQueueReady == 0);
    CHECK(contains(info.twinNote, noteHas));
    if (!contains(info.twinNote, noteHas)) std::fprintf(stderr, "  note: %s\n", info.twinNote);
    CHECK(E.loaderLog == loaderExpect);
    for (const std::string& l : lines(v.driverLog))
        if (l.rfind("CreateDevice P1", 0) == 0) CHECK(contains(l, "-> r="));  // never a live twin
    CHECK(contains(v.driverLog, "QueuePresentKHR Q0"));  // the game ran its frames
}

// A folder with an OK file for the real-twin switches (real_twin_gate.h).
struct OkDir {
    std::string dir, ok;
    OkDir() {
        char tmpl[] = "/tmp/o2g-realtwin-XXXXXX";
        if (mkdtemp(tmpl)) dir = tmpl;
        ok = dir + "/ok";
        touch(ok);
    }
    ~OkDir() {
        unlink((dir + "/GPU_STOP").c_str());
        unlink((dir + "/GPU1_IN_VM").c_str());
        unlink((dir + "/GPU1_VM_ONLY").c_str());
        unlink((dir + "/stop").c_str());
        unlink(ok.c_str());
        rmdir(dir.c_str());
    }
    static void touch(const std::string& p) {
        if (FILE* f = std::fopen(p.c_str(), "w")) std::fclose(f);
    }
};
void setRealEnv(const char* okFile, const char* stopFile) {
    if (okFile) setenv("O2G_LAYER_REAL_OK_FILE", okFile, 1); else unsetenv("O2G_LAYER_REAL_OK_FILE");
    if (stopFile) setenv("O2G_LAYER_STOP_FILE", stopFile, 1); else unsetenv("O2G_LAYER_STOP_FILE");
}

void testTwinNotCreated() {
    gOpt = {};
    E.vendor = fake::kNvidiaVendor;
    expectNoTwin("real GPU vendor (locked)", "not created: real GPU, creation is limited to the test driver");
    {  // the run-time switches never unlock a default build
        OkDir okd;
        setRealEnv(okd.ok.c_str(), (okd.dir + "/stop").c_str());
        expectNoTwin("real GPU vendor (locked, OK file set)", "not created: real GPU, creation is limited to the test driver");
        setRealEnv(nullptr, nullptr);
    }
    E.vendor = fake::kTestVendor;

    gOpt = {};
    gOpt.deviceCallback = false;
    expectNoTwin("loader without the device callback", "not created: the loader offers no layer device callback");

    gOpt = {};
    gOpt.unknownStruct = true;
    expectNoTwin("unknown struct in the game's chain",
                 ("not created: struct sType " +
                  std::to_string(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT)).c_str());

    gOpt = {};
    E.failCreateOnPd = 1;
    expectNoTwin("CreateDevice on GPU1 fails", "twin creation failed (VkResult -3)", {"LayerCreateDevice P1"});
    E.failCreateOnPd = -1;

    // Without the loader's data callback the twin exists but its queue has no
    // dispatch pointer: reported, not hidden.
    gTest = "twin: loader without the data callback";
    gOpt = {};
    gOpt.dataCallback = false;
    setEnv("1", "1");
    O2gAfrDeviceInfo info{};
    GameView v = play(true, "Game", 4, [&](VkInstance, VkDevice d, VkQueue) { info = infoOf(d); });
    CHECK(v.createDevice == VK_SUCCESS && info.twinCreated == 1 && info.twinQueueReady == 0);
    CHECK(contains(info.twinNote, "queue dispatch not set: no loader data callback"));
    CHECK(contains(v.driverLog, "DestroyDevice D1"));  // still destroyed
    gOpt = {};

    E.ext[1] = {"VK_KHR_swapchain"};  // GPU1 lacks the link's extension: not planned at all
    expectNoTwin("GPU1 lacks VK_EXT_external_memory_host", "twin GPU lacks VK_EXT_external_memory_host");
    E.ext[1] = E.ext[0];

    E.gpus = 1;
    expectNoTwin("one GPU", "only one GPU");
    E.gpus = 2;
}

// Step 3: the link's extensions on the game's device.
// The extension names in a "CreateDevice P<i> ext=[...]" line of the driver log.
std::vector<std::string> createExt(const std::string& log, int pd) {
    std::string tag = "CreateDevice P" + std::to_string(pd) + " ext=[";
    std::vector<std::string> out;
    size_t a = log.find(tag);
    if (a == std::string::npos) return {"(none)"};
    a += tag.size();
    size_t b = log.find(']', a);
    std::string s = log.substr(a, b - a);
    for (size_t p = 0, q; p <= s.size(); p = q + 1) {
        q = s.find(',', p);
        if (q == std::string::npos) q = s.size();
        if (q > p) out.push_back(s.substr(p, q - p));
    }
    return out;
}
size_t countOf(const std::string& hay, const std::string& needle) {
    size_t n = 0;
    for (size_t p = hay.find(needle); p != std::string::npos; p = hay.find(needle, p + 1)) ++n;
    return n;
}
bool subsetOf(const std::vector<std::string>& a, const std::vector<std::string>& b) {
    for (auto& x : a)
        if (std::find(b.begin(), b.end(), x) == b.end()) return false;
    return true;
}

void testLinkExtensions() {
    using V = std::vector<std::string>;
    const std::string memHost = "VK_EXT_external_memory_host", semFd = "VK_KHR_external_semaphore_fd";
    auto run = [](O2gAfrDeviceInfo& info) {
        setEnv("1", "1");
        return play(true, "Game", 2, [&](VkInstance, VkDevice d, VkQueue) { info = infoOf(d); });
    };
    O2gAfrDeviceInfo info{};

    gTest = "link extensions: both GPUs have both";
    gOpt = {};
    GameView v = run(info);
    V game = createExt(v.driverLog, 0), twin = createExt(v.driverLog, 1);
    CHECK(v.createDevice == VK_SUCCESS);
    CHECK((game == V{"VK_KHR_swapchain", memHost, semFd}));
    CHECK(subsetOf(game, E.ext[0]));      // only names the game's GPU reports
    CHECK(twin == game);                  // the twin gets the same list
    CHECK(info.gameExtensionsAdded == 2 && info.twinCreated == 1);
    CHECK(contains(info.twinNote, "game device +2 link extensions"));
    CHECK(countOf(v.driverLog, "CreateDevice P0") == 1);
    setEnv(nullptr, nullptr);
    CHECK(v.extensions == play(false, "Game").extensions);  // the game's view of the extension list is unchanged

    gTest = "link extensions: no semaphore fd on GPU0";
    E.ext[0] = {"VK_KHR_swapchain", memHost, "VK_KHR_timeline_semaphore"};
    v = run(info);
    game = createExt(v.driverLog, 0);
    CHECK((game == V{"VK_KHR_swapchain", memHost}) && subsetOf(game, E.ext[0]));
    CHECK(createExt(v.driverLog, 1) == game && info.gameExtensionsAdded == 1 && info.twinCreated == 1);
    E.ext[0] = E.ext[1];

    gTest = "link extensions: the game enables one itself";
    gOpt.gameExt = {"VK_KHR_swapchain", "VK_EXT_external_memory_host"};
    v = run(info);
    game = createExt(v.driverLog, 0);
    CHECK((game == V{"VK_KHR_swapchain", memHost, semFd}));  // no duplicate, the game's order first
    CHECK(createExt(v.driverLog, 1) == game && info.gameExtensionsAdded == 1);

    gTest = "link extensions: the game enables all";
    gOpt.gameExt = {"VK_KHR_swapchain", "VK_KHR_external_semaphore_fd", "VK_EXT_external_memory_host"};
    v = run(info);
    CHECK((createExt(v.driverLog, 0) == V{"VK_KHR_swapchain", semFd, memHost}));
    CHECK(info.gameExtensionsAdded == 0 && info.twinCreated == 1);
    CHECK(contains(info.twinNote, "the game enables the link's extensions itself"));
    gOpt = {};

    gTest = "link extensions: game GPU lacks external_memory_host";
    E.ext[0] = {"VK_KHR_swapchain", semFd};
    v = run(info);
    CHECK((createExt(v.driverLog, 0) == V{"VK_KHR_swapchain"}) && info.gameExtensionsAdded == 0);
    CHECK(info.twinPlanned == 0 && contains(info.twinNote, "game GPU lacks " + memHost));
    E.ext[0] = E.ext[1];

    gTest = "link extensions: driver lists one and refuses it";
    E.refuseExt[0] = memHost;
    v = run(info);
    CHECK(v.createDevice == VK_SUCCESS);  // the game still gets its device, as it asked for it
    CHECK(countOf(v.driverLog, "CreateDevice P0") == 2);
    CHECK(contains(v.driverLog, "CreateDevice P0 unsupported " + memHost));
    CHECK(contains(v.driverLog, "CreateDevice P0 ext=[VK_KHR_swapchain] queues=[0:1] chain=[" + kChain + "] -> D0"));
    CHECK(info.gameExtensionsAdded == 0 && info.twinCreated == 0);
    CHECK(contains(info.twinNote, "link extensions refused (VkResult -7)"));
    CHECK(contains(info.twinNote, "twin not created: the game's device lacks the link's extensions"));
    CHECK(!contains(v.driverLog, "CreateDevice P1"));
    E.refuseExt[0].clear();

    gTest = "link extensions: other create errors are not retried";
    E.failCreateOnPd = 0;
    v = run(info);
    CHECK(v.createDevice == VK_ERROR_INITIALIZATION_FAILED && countOf(v.driverLog, "CreateDevice P0") == 1);
    E.failCreateOnPd = -1;

    gTest = "link extensions: real GPU (locked)";
    E.vendor = fake::kNvidiaVendor;
    v = run(info);
    CHECK((createExt(v.driverLog, 0) == V{"VK_KHR_swapchain"}) && info.gameExtensionsAdded == 0);
    CHECK(info.twinPlanned == 1 && info.twinCreated == 0);
    E.vendor = fake::kTestVendor;

    gTest = "link extensions: different models";
    E.deviceID[1] = 0x2c18;
    v = run(info);
    CHECK((createExt(v.driverLog, 0) == V{"VK_KHR_swapchain"}) && info.gameExtensionsAdded == 0);
    E.deviceID[1] = E.deviceID[0];
}

// Step 2: the game sees one GPU of a same-model pair; the layer keeps the
// other for the twin.
O2gAfrInstanceInfo instInfoOf(VkInstance i) {
    O2gAfrInstanceInfo o{};
    CHECK(L.instanceInfo(i, &o) == 0);
    return o;
}

void testHideGpu1() {
    gOpt = {};
    gTest = "hide GPU1: same model twice";
    setEnv("1", "1");
    O2gAfrInstanceInfo ii{};
    O2gAfrDeviceInfo di{};
    GameView v = play(true, "Game", 4, [&](VkInstance i, VkDevice d, VkQueue) {
        ii = instInfoOf(i);
        di = infoOf(d);
    });
    CHECK(v.createDevice == VK_SUCCESS);
    CHECK(v.gpus == 1 && v.gpuIndex == std::vector<int>{0});
    CHECK(v.names == std::vector<std::string>{"fake GPU 0"});
    CHECK(v.groups == 1 && v.groupGpus == std::vector<std::vector<int>>{{0}});
    CHECK(ii.gate == 0 && ii.gpusBelow == 2 && ii.gpusShown == 1 && ii.groupsBelow == 2 && ii.groupsShown == 1);
    CHECK(ii.enumerateCalls == 2 && ii.groupCalls == 2);  // the game's two calls each
    // the twin still finds GPU1 below the layer
    CHECK(di.physicalDeviceCount == 2 && di.twinCreated == 1 && di.twinGpuIndex == 1);
    CHECK(contains(v.driverLog, "CreateDevice P1 "));

    gTest = "hide GPU1: different models are both shown";
    E.deviceID[1] = 0x2c18;
    v = play(true, "Game", 4, [&](VkInstance i, VkDevice d, VkQueue) {
        ii = instInfoOf(i);
        di = infoOf(d);
    });
    CHECK(v.gpus == 2 && (v.gpuIndex == std::vector<int>{0, 1}) && v.groups == 2);
    CHECK(ii.gpusBelow == 2 && ii.gpusShown == 2 && ii.groupsShown == 2);
    CHECK(di.twinPlanned == 0 && di.twinCreated == 0);
    E.deviceID[1] = E.deviceID[0];

    gTest = "hide GPU1: one GPU";
    E.gpus = 1;
    v = play(true, "Game", 4, [&](VkInstance i, VkDevice, VkQueue) { ii = instInfoOf(i); });
    CHECK(v.gpus == 1 && v.groups == 1 && ii.gpusBelow == 1 && ii.gpusShown == 1);
    E.gpus = 2;

    gTest = "hide GPU1: a real GPU pair is hidden too";
    E.vendor = fake::kNvidiaVendor;  // the list is the same whatever the vendor; only the twin is locked
    v = play(true, "Game", 4, [&](VkInstance i, VkDevice d, VkQueue) {
        ii = instInfoOf(i);
        di = infoOf(d);
    });
    CHECK(v.gpus == 1 && ii.gpusShown == 1 && di.twinCreated == 0);
    E.vendor = fake::kTestVendor;
}

// Count and VK_INCOMPLETE rules of the hooked enumerations, and the caller's
// sType/pNext left alone.
void testHideGpu1Counts() {
    gOpt = {};
    setEnv("1", "1");
    for (uint32_t model1 : {0x2c05u, 0x2c18u}) {
        E.deviceID[1] = model1;
        uint32_t shown = model1 == E.deviceID[0] ? 1 : 2;
        gTest = std::string("enumerate counts, ") + (shown == 1 ? "same model" : "different models");
        play(true, "Game", 1, [&](VkInstance inst, VkDevice, VkQueue) {
            auto enumPd = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(L.gipa(inst, "vkEnumeratePhysicalDevices"));
            auto enumGr = reinterpret_cast<PFN_vkEnumeratePhysicalDeviceGroups>(
                L.gipa(inst, "vkEnumeratePhysicalDeviceGroups"));
            auto enumGrKhr = reinterpret_cast<PFN_vkEnumeratePhysicalDeviceGroupsKHR>(
                L.gipa(inst, "vkEnumeratePhysicalDeviceGroupsKHR"));
            CHECK(reinterpret_cast<PFN_vkVoidFunction>(enumPd) != fake::Gipa(inst, "vkEnumeratePhysicalDevices"));
            uint32_t n = 99;
            CHECK(enumPd(inst, &n, nullptr) == VK_SUCCESS && n == shown);
            VkPhysicalDevice pd[3] = {};
            n = 0;
            CHECK(enumPd(inst, &n, pd) == VK_INCOMPLETE && n == 0);
            n = 1;
            CHECK(enumPd(inst, &n, pd) == (shown > 1 ? VK_INCOMPLETE : VK_SUCCESS) && n == 1 &&
                  fake::pdIndex(pd[0]) == 0);
            n = 3;
            CHECK(enumPd(inst, &n, pd) == VK_SUCCESS && n == shown && pd[2] == VK_NULL_HANDLE);
            for (auto fn : {enumGr, enumGrKhr}) {
                n = 99;
                CHECK(fn(inst, &n, nullptr) == VK_SUCCESS && n == shown);
                int marker = 0;
                VkPhysicalDeviceGroupProperties g[3];
                for (auto& x : g) {
                    x = {};
                    x.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES;
                    x.pNext = &marker;
                }
                n = 1;
                CHECK(fn(inst, &n, g) == (shown > 1 ? VK_INCOMPLETE : VK_SUCCESS) && n == 1);
                CHECK(g[0].pNext == &marker && g[0].physicalDeviceCount == 1 &&
                      fake::pdIndex(g[0].physicalDevices[0]) == 0);
                n = 3;
                CHECK(fn(inst, &n, g) == VK_SUCCESS && n == shown && g[2].physicalDeviceCount == 0);
                CHECK(g[shown - 1].pNext == &marker && g[shown - 1].sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES);
            }
        });
    }
    E.deviceID[1] = E.deviceID[0];
}

// Step 4: submit routing. The rich game on the simulated GPUs: odd frames'
// command buffers run on the twin's queue, every semaphore and fence the game
// sees is signalled in app order (strict), and the fake driver sees no misuse.
struct RouteRun {
    bool routeHooks = false, driverHooks = false;  // the routing-only commands: all the layer's / all the driver's
    std::string lastTeardown;                      // the layer's record of the device teardown
    std::vector<VkResult> presentResults;
    std::vector<VkResult> submitErrors;  // a game submit's error: the game stops there, as a game does
    int recreations = 0;
    GameView v;
    O2gAfrDeviceInfo info{};
    O2gAfrRouteHistory hist{};
    std::string json, jsonAfter;  // o2gAfrLayerDumpJson with the live device, and after its teardown
    std::vector<sim::Event> ev;
    std::vector<std::string> misuse, violations, submits;
    std::vector<std::string> copies;        // the fake driver's record of submitted command buffers with commands
    std::set<int> copyOutCbs, copyInCbs;    // the link's: copy-out on GPU1's queue, copy-in on the order queue
    std::vector<int> gameCb[3], twinCb[3];  // per slot: the game's CB ids and their twins
    uint64_t timelineH = 0, doneH[3] = {}, fenceH[3] = {};
    int semCreated = 0, semDestroyed = 0;
};

std::vector<int> cbIds(const std::string& line) {
    std::vector<int> out;
    for (size_t p = line.find("CB"); p != std::string::npos; p = line.find("CB", p + 2)) out.push_back(std::atoi(line.c_str() + p + 2));
    return out;
}

RouteRun runRoute(int frames, const char* engine = "Game") {
    RouteRun r;
    gOpt.rich = true;
    setEnv("1", "1");
    auto dump = reinterpret_cast<PFN_o2gAfrLayerDumpJson>(dlsym(L.lib, "o2gAfrLayerDumpJson"));
    auto dumpAll = [&](void* inst, void* dev) {
        std::string out;
        if (!dump) return out;
        out.resize(dump(inst, dev, nullptr, 0));
        CHECK(dump(inst, dev, out.data(), out.size() + 1) == out.size());  // std::string keeps room for the NUL
        return out;
    };
    r.v = play(true, engine, frames, [&](VkInstance inst, VkDevice d, VkQueue) {
        r.info = infoOf(d);
        r.hist = histOf(d, r.info.routeState);
        r.json = dumpAll(inst, d);
        r.routeHooks = r.driverHooks = true;
        for (const char* n : {"vkQueueWaitIdle", "vkDeviceWaitIdle", "vkCreateCommandPool", "vkDestroyCommandPool",
                              "vkResetCommandPool", "vkAllocateCommandBuffers", "vkFreeCommandBuffers",
                              "vkBeginCommandBuffer", "vkEndCommandBuffer", "vkResetCommandBuffer"}) {
            PFN_vkVoidFunction got = L.gdpa(d, n), drv = fake::Gdpa(d, n);
            r.routeHooks &= got != nullptr && got != drv;
            r.driverHooks &= got == drv;
        }
        r.ev = E.sim.events();
        r.timelineH = fake::hnd(gRich.timeline);
        for (int k = 0; k < 3; ++k) {
            r.doneH[k] = fake::hnd(gRich.done[k]);
            r.fenceH[k] = fake::hnd(gRich.fence[k]);
            for (VkCommandBuffer c : gRich.cb[k]) r.gameCb[k].push_back(fake::cbid(c));
        }
    });
    r.misuse = E.misuse;
    r.violations = E.sim.violations();
    O2gAfrLayerCounters lc{};
    L.counters(&lc);
    r.lastTeardown = lc.lastTeardown;
    r.jsonAfter = dumpAll(nullptr, nullptr);
    r.presentResults = gRich.presentResults;
    r.submitErrors = gRich.submitErrors;
    r.recreations = gRich.recreations;
    r.submits = E.submitLog;
    r.copies = E.copyLog;
    for (const std::string& l : r.copies) {
        int cb = std::atoi(l.c_str() + l.find(" CB") + 3);
        if (l.rfind("Q10 ", 0) == 0 && contains(l, "copyImageToBuffer")) r.copyOutCbs.insert(cb);
        if (l.rfind("Q100 ", 0) == 0 && contains(l, "copyBufferToImage")) r.copyInCbs.insert(cb);
    }
    // twins: each game allocation (D0, the frame slot's command buffers) is followed by its twin
    // allocation (D1). The link's own command buffers come one per call on both GPUs, and without a
    // semaphore of their own between them (host relay) a GPU0 one can stand right before a GPU1 one:
    // so the D0 line must hold a slot's command buffers.
    int slotBefore = -1;
    for (const std::string& l : lines(r.v.driverLog)) {
        if (l.rfind("AllocateCommandBuffers D1 -> ", 0) == 0 && slotBefore >= 0) r.twinCb[slotBefore] = cbIds(l);
        slotBefore = -1;
        if (l.rfind("AllocateCommandBuffers D0 -> ", 0) == 0)
            for (int k = 0; k < 3; ++k)
                if (!r.gameCb[k].empty() && cbIds(l) == r.gameCb[k]) slotBefore = k;
        if (l.rfind("CreateSemaphore", 0) == 0) r.semCreated++;
        if (l.rfind("DestroySemaphore", 0) == 0) r.semDestroyed++;
    }
    return r;
}

// Strict order and completeness, from the simulated GPUs' event list.
void checkStrict(const RouteRun& r, int frames, int expectTwinFrames, int expectCrossed = -1) {
    if (expectCrossed < 0) expectCrossed = expectTwinFrames;
    // run times per CB tag (one CB is reused every 3 frames; the game waits for the slot's fence first)
    std::map<int, std::deque<uint64_t>> runs;
    for (const sim::Event& e : r.ev)
        if (e.kind == sim::Event::Run && e.tag >= 0) runs[e.tag].push_back(e.time);
    std::vector<uint64_t> doneAt(2 * frames + 1, 0);  // batch n = 2f+j: when it ran
    std::vector<int> gpu1Frames;                       // frames whose last batch ran on GPU1
    int onTwin = 0;
    bool allRan = true;
    for (int f = 0; f < frames; ++f) {
        int k = f % 3;
        for (int j = 0; j < 2; ++j) {
            int g = r.gameCb[k].size() > size_t(j) ? r.gameCb[k][j] : -1;
            int t = r.twinCb[k].size() > size_t(j) ? r.twinCb[k][j] : -1;
            auto& rg = runs[g];
            auto& rt = runs[t];
            bool twin = !rt.empty() && (rg.empty() || rt.front() < rg.front());
            auto& q = twin ? rt : rg;
            if (q.empty()) {
                allRan = false;
                continue;
            }
            doneAt[2 * f + j + 1] = q.front();
            q.pop_front();
            if (twin && j == 0) onTwin++;
            if (twin && j == 1) gpu1Frames.push_back(f);
        }
    }
    CHECK(allRan);
    CHECK(onTwin == expectTwinFrames);
    if (onTwin != expectTwinFrames) std::fprintf(stderr, "  frames on the twin: %d, expected %d\n", onTwin, expectTwinFrames);
    // prefix max: everything up to batch n done
    std::vector<uint64_t> upTo(doneAt.size(), 0);
    for (size_t n = 1; n < doneAt.size(); ++n) upTo[n] = std::max(upTo[n - 1], doneAt[n]);
    int bad = 0, seen = 0;
    std::map<uint64_t, int> binaryCount;
    uint64_t lastTimeline = 0;
    for (const sim::Event& e : r.ev) {
        uint64_t n = 0;  // the batch whose signal this is (2f+1 or 2f+2)
        if (e.kind == sim::Event::Signal && e.obj == r.timelineH) {
            n = e.value;
            if (e.value <= lastTimeline) bad++;
            lastTimeline = e.value;
        }
        for (int k = 0; k < 3; ++k) {
            if ((e.kind == sim::Event::Signal && e.obj == r.doneH[k]) || (e.kind == sim::Event::Fence && e.obj == r.fenceH[k])) {
                int nth = binaryCount[e.obj]++;
                if (e.kind == sim::Event::Fence && nth == 0) {}  // created signalled: not an event
                n = 2 * (k + 3 * nth) + 2;
            }
        }
        if (!n || n >= upTo.size()) continue;
        seen++;
        if (!(upTo[n] && upTo[n] <= e.time)) bad++;  // a batch logs its run, then its own signals, at one time
    }
    // waits honoured: B of frame f ran once A's timeline value was signalled
    std::map<uint64_t, uint64_t> tlAt;
    for (const sim::Event& e : r.ev)
        if (e.kind == sim::Event::Signal && e.obj == r.timelineH) tlAt[e.value] = e.time;
    int early = 0;
    for (int f = 0; f < frames; ++f)
        if (!tlAt.count(2 * f + 1) || doneAt[2 * f + 2] <= tlAt[2 * f + 1]) early++;
    CHECK(early == 0);
    if (early) std::fprintf(stderr, "  %d batches ran before the value they wait\n", early);
    CHECK(gRich.afterQueueIdle == uint64_t(2 * frames) && gRich.fencesAfterQueueIdle);
    // presents: frame f's present runs after all work of frames <= f; a GPU1
    // frame's present also after the link moved its image: GPU1's copy-out
    // (twin queue), then GPU0's copy-in (order queue), in present order
    std::vector<uint64_t> presentAt, copyOut, copyIn;
    for (const sim::Event& e : r.ev) {
        if (e.kind == sim::Event::Run && e.queue == fake::kPresentQueue) presentAt.push_back(e.time);
        if (e.kind == sim::Event::Run && e.queue == 10 && r.copyOutCbs.count(e.tag)) copyOut.push_back(e.time);
        if (e.kind == sim::Event::Run && e.queue == 100 && r.copyInCbs.count(e.tag)) copyIn.push_back(e.time);
    }
    CHECK(copyIn.size() == copyOut.size());
    int earlyPresent = 0;
    for (int f = 0; f < frames && size_t(f) < presentAt.size(); ++f)
        if (presentAt[f] <= upTo[2 * f + 2]) earlyPresent++;
    CHECK(presentAt.size() == size_t(frames) && earlyPresent == 0);
    CHECK(copyOut.size() == size_t(expectCrossed));
    if (copyOut.size() != size_t(expectCrossed))
        std::fprintf(stderr, "  link copy-outs: %zu, expected %d\n", copyOut.size(), expectCrossed);
    int badCross = 0;
    for (size_t n = 0; n < copyOut.size() && n < gpu1Frames.size(); ++n) {
        int f = gpu1Frames[n];
        if (copyOut[n] <= doneAt[2 * f + 2] || n >= copyIn.size() || copyIn[n] <= copyOut[n] || size_t(f) >= presentAt.size() ||
            presentAt[f] <= copyIn[n])
            badCross++;
    }
    CHECK(badCross == 0);
    if (earlyPresent || badCross) std::fprintf(stderr, "  %d presents before their frame, %d crossings out of order\n", earlyPresent, badCross);
    CHECK(bad == 0);
    CHECK(seen == 4 * frames);  // timeline x2, render-done, fence per frame
    CHECK(lastTimeline == uint64_t(2 * frames));
    if (bad || seen != 4 * frames) std::fprintf(stderr, "  strict: %d out of order, %d signals seen\n", bad, seen);
}

void checkClean(const RouteRun& r) {
    CHECK(r.v.createDevice == VK_SUCCESS);
    CHECK(r.misuse.empty());
    for (auto& m : r.misuse) std::fprintf(stderr, "  misuse: %s\n", m.c_str());
    CHECK(r.violations.empty());
    for (size_t i = 0; i < r.violations.size() && i < 5; ++i) std::fprintf(stderr, "  violation: %s\n", r.violations[i].c_str());
    CHECK(r.semCreated == r.semDestroyed);  // the layer's semaphores go with the device
}

void checkSignals(const RouteRun& r, int frames);

void testRouting() {
    const int frames = 12;
    for (int submit2 = 0; submit2 < 2; ++submit2)
        for (unsigned seed = 1; seed <= 12; ++seed) {
            gTest = std::string("routing: on, seed ") + std::to_string(seed) + (submit2 ? ", vkQueueSubmit2" : "");
            gOpt = {};
            gOpt.seed = seed;
            gOpt.submit2 = submit2;
            RouteRun r = runRoute(frames);
            checkClean(r);
            CHECK(r.info.routeState == 1 && std::string(r.info.routeNote) == "on");
            CHECK(histIs(r.hist, 1, 1, 1, 0) && r.hist.kept == 0);  // on for the whole run
            if (std::string(r.info.routeNote) != "on") std::fprintf(stderr, "  note: %s (state %u)\n", r.info.routeNote, r.info.routeState);
            CHECK(r.routeHooks);
            CHECK(r.info.routedGpu1 == 2 * (frames / 2) && r.info.routedGpu0 == 2 * (frames - frames / 2));
            CHECK(r.info.submitsWouldGpu1 == r.info.routedGpu1 + frames / 2);  // the decision, plus the transfer queue's
            CHECK(r.info.bridges == frames / 2);                  // B waits the timeline: one bridge per GPU1 frame
            CHECK(r.info.acquireWaitsMoved == frames / 2);        // A's acquire wait stays on GPU0
            CHECK(r.info.handoffs == 3 * (frames / 2));           // per GPU1 frame: 2 back to GPU0, 1 bridge
            CHECK(r.info.fallbacks == 0 && r.info.otherQueueSubmits == uint64_t(frames) && r.info.twinCmdBuffers == 6);
            CHECK(std::count_if(r.submits.begin(), r.submits.end(), [](const std::string& l) { return l.rfind("Q1 ", 0) == 0; }) == frames);
            checkStrict(r, frames, frames / 2);
            CHECK(contains(r.v.driverLog, "GetDeviceQueue D0 0 1 -> Q100"));  // the order queue
            CHECK(contains(r.v.driverLog, "CreateDevice P0 ext=[VK_KHR_swapchain,VK_EXT_external_memory_host,"
                                          "VK_KHR_external_semaphore_fd] queues=[0:2,1:1]"));
            // the game's acquire semaphores are never waited on GPU1
            for (const std::string& l : r.submits)
                if (l.rfind("Q10 ", 0) == 0)
                    for (VkSemaphore a : gRich.acquire) CHECK(!contains(l, fake::semName(fake::hnd(a)) + ","));
            // teardown before the twin goes, the twin before the game's device
            auto log = lines(r.v.driverLog);
            size_t lastSem = 0;
            for (size_t i = 0; i < log.size(); ++i)
                if (log[i].rfind("DestroySemaphore D1", 0) == 0) lastSem = i;
            CHECK(lastSem && lastSem < indexOf(log, "DestroyDevice D1") && indexOf(log, "DestroyDevice D1") < indexOf(log, "DestroyDevice D0"));
        }

    // routing stays off: the game's submissions reach the driver as they are
    struct Off {
        const char* name;
        const char* note;
        std::function<void()> set, unset;
    } offs[] = {
        {"no timeline semaphores", "does not enable timeline semaphores", [] { gOpt.timeline = false; }, [] {}},
        {"no spare queue", "no spare queue in family 0", [] { E.familyCount[0] = 1; }, [] { E.familyCount[0] = 2; }},
        {"no semaphore fd on GPU1", "VK_KHR_external_semaphore_fd is not on both GPUs",
         [] { E.ext[1] = {"VK_KHR_swapchain", "VK_EXT_external_memory_host", "VK_KHR_timeline_semaphore"}; },
         [] { E.ext[1] = E.ext[0]; }},
    };
    for (Off& o : offs) {
        gTest = std::string("routing: off, ") + o.name;
        gOpt = {};
        o.set();
        gOpt.rich = true;
        setEnv(nullptr, nullptr);
        play(false, "Game", frames);
        auto refSubmits = E.submitLog;
        RouteRun r = runRoute(frames);
        checkClean(r);
        CHECK(r.info.routeState == 0 && contains(r.info.routeNote, o.note));
        CHECK(histIs(r.hist, 0, 0, 0, 0));
        CHECK(r.driverHooks);  // no routing: the driver's own command buffer and wait commands
        if (!contains(r.info.routeNote, o.note)) std::fprintf(stderr, "  note: %s\n", r.info.routeNote);
        CHECK(r.submits == refSubmits);  // byte for byte
        CHECK(r.info.routedGpu0 == 0 && r.info.routedGpu1 == 0 && r.info.twinCmdBuffers == 0);
        checkStrict(r, frames, 0);
        o.unset();
    }

    for (unsigned seed = 1; seed <= 8; ++seed) {
        const std::string sd = ", seed " + std::to_string(seed);
        gTest = "routing: a submit struct the plan does not know turns routing off" + sd;
        gOpt = {};
        gOpt.seed = seed;
        gOpt.unknownSubmitStruct = true;
        gOpt.unknownStructFrame = 4;  // frame 3 ran on GPU1 just before
        RouteRun r = runRoute(frames);
        CHECK(r.misuse.size() == 1 && contains(r.misuse[0], "submit pNext sType " + std::to_string(VK_STRUCTURE_TYPE_PROTECTED_SUBMIT_INFO)));
        CHECK(r.violations.empty() && r.semCreated == r.semDestroyed);
        for (size_t i = 0; i < r.violations.size() && i < 3; ++i) std::fprintf(stderr, "  violation: %s\n", r.violations[i].c_str());
        CHECK(r.info.routeState == 0 && contains(r.info.routeNote, "off: submit struct sType"));
        CHECK(r.info.routedGpu1 == 4 && r.info.routedGpu0 == 4);  // frames 0-3 routed, then pass-through
        CHECK(histIs(r.hist, 1, 0, 1, 1) && changeIs(r.hist, 0, 4, 1, 0));  // on, then off in frame 4
        checkStrict(r, frames, 2);
        // the call that turned it off and every later one went down unchanged
        CHECK(std::count_if(r.submits.begin(), r.submits.end(), [](const std::string& l) { return l.rfind("Q0 ", 0) == 0; }) >= 2 * (frames - 4));

        gTest = "routing: the twin's first submit fails -> GPU0 only" + sd;
        gOpt = {};
        gOpt.seed = seed;
        gOpt.failSubmitOnQueue = 10;
        gOpt.failSubmitSkip = 1;  // the link's layout set-up at swapchain creation goes first
        r = runRoute(frames);
        checkClean(r);
        CHECK(r.info.routeState == 2 && contains(r.info.routeNote, "twin's submit failed"));
        CHECK(histIs(r.hist, 1, 1, 2, 1) && changeIs(r.hist, 0, 1, 1, 2));  // GPU0 only from frame 1 (the first GPU1 frame)
        checkStrict(r, frames, 0);

        gTest = "routing: the twin's submit with a bridge fails -> replayed on the order queue" + sd;
        gOpt = {};
        gOpt.seed = seed;
        gOpt.failSubmitOnQueue = 10;
        gOpt.failSubmitSkip = 2;  // layout set-up; frame 1: A runs on GPU1, B (which waits A's semaphores) fails
        r = runRoute(frames);
        checkClean(r);
        CHECK(r.info.routeState == 2 && r.info.bridges == 1);
        CHECK(r.info.crossings == 0 && r.info.crossSkipped == 1);  // frame 1 is shown as GPU0 has it
        checkStrict(r, frames, 1, 0);

        gTest = "routing: a hand-off to GPU1 fails -> GPU0 only" + sd;
        gOpt = {};
        gOpt.seed = seed;
        gOpt.failImportAt = 1;  // frame 1: 0 = A back to GPU0, 1 = B's bridge to GPU1
        r = runRoute(frames);
        checkClean(r);
        CHECK(r.info.routeState == 2 && contains(r.info.routeNote, "hand-off to GPU1 failed"));
        CHECK(r.info.crossings == 0 && r.info.crossSkipped == 1);
        checkStrict(r, frames, 1, 0);  // frame 1's A already ran on GPU1

        gTest = "routing: a hand-off to GPU0 fails -> the host waits once" + sd;
        gOpt = {};
        gOpt.seed = seed;
        gOpt.failImportAt = 0;
        r = runRoute(frames);
        checkClean(r);
        CHECK(r.info.routeState == 1 && contains(r.info.routeNote, "the host waited"));
        CHECK(histIs(r.hist, 1, 1, 1, 0));  // a host wait is no change of state
        checkStrict(r, frames, frames / 2);

        gTest = "routing: a hand-off to GPU0 fails and GPU1 does not finish -> GPU0 only, the frame on GPU0" + sd;
        gOpt = {};
        gOpt.seed = seed;
        gOpt.failImportAt = 0;
        gOpt.stallTwinAfterFailedImport = true;
        r = runRoute(frames);
        checkClean(r);
        CHECK(r.info.routeState == 2 && contains(r.info.routeNote, "GPU1 did not finish"));
        CHECK(r.submitErrors.empty());
        checkSignals(r, frames);

        gTest = "routing: the game destroys its device without waiting" + sd;
        gOpt = {};
        gOpt.seed = seed;
        gOpt.rudeEnd = true;
        r = runRoute(frames);
        CHECK(r.misuse.empty() && r.violations.empty());  // the layer waited for its own work before destroying it
        for (auto& m : r.misuse) std::fprintf(stderr, "  misuse: %s\n", m.c_str());
        CHECK(r.info.routeState == 1);
    }

    gTest = "routing: no twin command buffers -> GPU1 frames stay on GPU0";
    gOpt = {};
    gOpt.failAllocOnDevice = 1;
    gOpt.failAllocInGameOnly = true;  // the link's own (with the swapchain) work
    RouteRun r = runRoute(frames);
    checkClean(r);
    CHECK(r.info.routeState == 1 && r.info.twinCmdBuffers == 0);
    CHECK(r.info.fallbacks == 2 * (frames / 2) && r.info.routedGpu1 == 0 && r.info.routedGpu0 == 2 * frames);
    checkStrict(r, frames, 0);

    gTest = "routing: no command buffers on GPU1 at all -> the link is not made, GPU0 only, nothing left";
    gOpt = {};
    gOpt.failAllocOnDevice = 1;
    r = runRoute(frames);
    checkClean(r);  // incl. every semaphore the half-made link had made
    CHECK(r.info.routeState == 2 && contains(r.info.routeNote, "the link for a swapchain could not be made"));
    CHECK(r.info.routedGpu1 == 0 && r.info.routedGpu0 == 2 * frames && r.info.linkHostBytes == 0);
    gOpt = {};
}

// Step 5: the present path. GPU1's frames reach GPU0 over the (loopback) link
// and are presented from GPU0 only.
size_t countLines(const std::string& log, const std::string& prefix) {
    size_t n = 0;
    for (const std::string& l : lines(log)) n += l.rfind(prefix, 0) == 0;
    return n;
}
size_t firstLine(const std::string& log, const std::string& prefix) {
    auto ls = lines(log);
    for (size_t i = 0; i < ls.size(); ++i)
        if (ls[i].rfind(prefix, 0) == 0) return i;
    return SIZE_MAX;
}
size_t lastLine(const std::string& log, const std::string& prefix) {
    auto ls = lines(log);
    for (size_t i = ls.size(); i-- > 0;)
        if (ls[i].rfind(prefix, 0) == 0) return i;
    return SIZE_MAX;
}

// The link's recorded commands, as the fake driver saw them submitted. GPU1
// (Q10): the twin image into the copy's layout, the copy-out into the host
// ring, the image back into the layout the game presents from. GPU0 (order
// queue, Q100): the copy-in from the ring into the presented swapchain image,
// which ends in the present layout. Slots go round 0, 1, 2.
void checkCopies(const RouteRun& r, int crossed, uint64_t bpp = 4) {
    const std::string toSrc = std::to_string(VK_IMAGE_LAYOUT_PRESENT_SRC_KHR) + "->" +
                              std::to_string(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    const std::string back = std::to_string(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) + "->" +
                             std::to_string(VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    const std::string present = "->" + std::to_string(VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    std::vector<std::string> outs, ins, pre, post, init;
    for (const std::string& l : r.copies) {
        if (l.rfind("Q10 ", 0) == 0 && contains(l, "copyImageToBuffer")) outs.push_back(l);
        if (l.rfind("Q100 ", 0) == 0 && contains(l, "copyBufferToImage")) ins.push_back(l);
        if (l.rfind("Q10 ", 0) == 0 && contains(l, "barrier twin") && contains(l, toSrc)) pre.push_back(l);
        if (l.rfind("Q10 ", 0) == 0 && contains(l, "barrier twin") && contains(l, back)) post.push_back(l);
        if (l.rfind("Q10 ", 0) == 0 && contains(l, ":0" + present)) init.push_back(l);
    }
    CHECK(outs.size() == size_t(crossed) && ins.size() == size_t(crossed) && pre.size() == size_t(crossed) &&
          post.size() == size_t(crossed) && init.size() >= 1);
    if (outs.size() != size_t(crossed) || ins.size() != size_t(crossed))
        std::fprintf(stderr, "  copies: %zu out, %zu in, %zu pre, %zu post (expected %d)\n", outs.size(), ins.size(),
                     pre.size(), post.size(), crossed);
    const uint64_t slot = (640 * 360 * bpp + 4095) / 4096 * 4096;  // slots start on the host import alignment
    int bad = 0;
    for (size_t n = 0; n < outs.size() && n < ins.size(); ++n) {
        const std::string off = "off=" + std::to_string((n % 3) * slot);
        const std::string src = "layout=" + std::to_string(VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        if (!contains(outs[n], "copyImageToBuffer twin") || !contains(outs[n], src) || !contains(outs[n], off + " 640x360"))
            bad++;
        if (!contains(ins[n], "buffer " + off + " -> swap") ||
            !contains(ins[n], "layout=" + std::to_string(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) + " 640x360") ||
            !contains(ins[n], std::to_string(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) + present))
            bad++;
    }
    CHECK(bad == 0);
    if (bad) {
        for (auto& l : outs) std::fprintf(stderr, "  %s\n", l.c_str());
        for (auto& l : ins) std::fprintf(stderr, "  %s\n", l.c_str());
    }
    // the copy-in lands in the swapchain image of the frame's present
    int wrongImage = 0;
    std::vector<std::string> presents;
    for (const std::string& l : lines(r.v.driverLog))
        if (l.rfind("QueuePresentKHR", 0) == 0) presents.push_back(l);
    for (size_t n = 0; n < ins.size(); ++n) {
        size_t sw = ins[n].find("-> swap");
        std::string idx = sw == std::string::npos ? "?" : ins[n].substr(sw + 7, 1);
        bool found = false;
        for (const std::string& p : presents) found |= contains(p, ":" + idx);
        wrongImage += !found;
    }
    CHECK(wrongImage == 0);
}


// o2gAfrLayerDumpJson says what o2gAfrLayerDeviceInfo / o2gAfrLayerCounters say.
bool jsonHas(const std::string& j, const std::string& section, const std::string& key, const std::string& val) {
    size_t at = j.find("\"" + section + "\":{");
    if (at == std::string::npos) return false;
    size_t end = j.find('}', at);
    return j.substr(at, end - at).find("\"" + key + "\":" + val) != std::string::npos;
}
void checkJsonDump(const RouteRun& r) {
    const std::string& j = r.json;
    CHECK(j.rfind("{\"format\":\"o2g-afr-layer-dump\",\"version\":1,", 0) == 0 && j.back() == '}');
    const O2gAfrDeviceInfo& i = r.info;
    const std::pair<const char*, uint64_t> fields[] = {
        {"routeState", i.routeState}, {"frame", i.frame},           {"submits", i.submits},
        {"routedGpu0", i.routedGpu0}, {"routedGpu1", i.routedGpu1}, {"handoffs", i.handoffs},
        {"crossings", i.crossings},   {"crossSkipped", i.crossSkipped}, {"fallbacks", i.fallbacks},
        {"linkCopies", i.linkCopies}, {"linkHostBytes", i.linkHostBytes}, {"twinCreated", i.twinCreated},
        {"twinImages", i.twinImages}, {"presentedImages", i.presentedImages}};
    for (auto& [k, v] : fields) {
        bool ok = jsonHas(j, "device", k, std::to_string(v) + ",") || jsonHas(j, "device", k, std::to_string(v) + "}");
        if (!ok) std::fprintf(stderr, "  json dump: device.%s is not %llu\n", k, (unsigned long long)v);
        CHECK(ok);
    }
    CHECK(jsonHas(j, "device", "routeStateName", "\"on\"") && jsonHas(j, "device", "gateName", "\"on\""));
    // the route history closes the device section (on for the whole run: no changes)
    CHECK(j.find("\"routeStateInitial\":1,\"routeStateMin\":1,\"routeStateMax\":1,\"routeStateChanges\":0,"
                 "\"routeChangesDropped\":0,\"routeChanges\":[],\"content\":{\"enabled\":0,") != std::string::npos);
    // then the content slice: off without its switch (OPEN2GPU_AFR_CONTENT=1)
    CHECK(j.find("\"note\":\"off: no OPEN2GPU_AFR_CONTENT=1\"},\"frames\":{\"framesGpu1\":") != std::string::npos);
    // per-frame routing closes it: one submit per frame here, so nothing moved, held or split;
    // without the content switch nothing is broadcast or tracked
    CHECK(j.find("\"framesMoved\":0,\"framesSplit\":0,\"submitsHeld\":0,\"cmdBuffersCaughtUp\":0,\"broadcasts\":0,"
                 "\"warmupBroadcasts\":0,\"staleGpu1\":0,\"staleGpu0\":0,\"imagesTracked\":0,\"imagesKept\":0,"
                 "\"buffersTracked\":0,\"buffersKept\":0}}") !=
          std::string::npos);
    CHECK(jsonHas(j, "instance", "gate", "0,") && jsonHas(j, "instance", "gpusShown", "1,"));
    CHECK(jsonHas(j, "counters", "liveDevices", "1,"));
    // after the teardown: no device or instance asked for, the teardown record is there
    CHECK(r.jsonAfter.find("\"instance\":null,\"device\":null,\"build\":{\"commit\":\"") != std::string::npos);
    // the source commit the layer was built from closes every dump (src/source_commit.h)
    const size_t bc = j.rfind(",\"build\":{\"commit\":\"");
    CHECK(bc != std::string::npos && j.size() > bc + 23 && j.compare(j.size() - 3, 3, "\"}}") == 0 &&
          j.substr(bc) == r.jsonAfter.substr(r.jsonAfter.rfind(",\"build\":{\"commit\":\"")));
    CHECK(jsonHas(r.jsonAfter, "counters", "liveDevices", "0,"));
    CHECK(jsonHas(r.jsonAfter, "counters", "lastTeardown", "\"" + r.lastTeardown + "\""));
}

#ifdef O2G_STEPS_WIN32_HANDOFF
// The layer built with the Windows hand-off (O2G_LAYER_HANDOFF_FORCE_WIN32, the
// stub of src/sem_handoff.h) on the fake driver: the twin is made, routing
// stays off with the stub's reason, and the game's submissions reach the
// driver as they are, as with no layer.
void testWin32Handoff() {
    const int frames = 12;
    for (unsigned seed = 1; seed <= 4; ++seed) {
        gTest = "win32 hand-off stub: routing off, seed " + std::to_string(seed);
        gOpt = {};
        gOpt.seed = seed;
        gOpt.rich = true;
        setEnv(nullptr, nullptr);
        play(false, "Game", frames);
        auto refSubmits = E.submitLog;
        RouteRun r = runRoute(frames);
        checkClean(r);
        CHECK(r.info.routeState == 0 && contains(r.info.routeNote, "off: no GPU-side hand-off between two GPUs on Windows"));
        if (r.info.routeState != 0) std::fprintf(stderr, "  note: %s (state %u)\n", r.info.routeNote, r.info.routeState);
        CHECK(histIs(r.hist, 0, 0, 0, 0));
        CHECK(r.driverHooks);
        CHECK(r.submits == refSubmits);  // byte for byte
        CHECK(r.info.routedGpu0 == 0 && r.info.routedGpu1 == 0 && r.info.twinCmdBuffers == 0 && r.info.handoffs == 0);
        checkStrict(r, frames, 0);
        // the twin exists; the fake driver has no VK_KHR_external_semaphore_win32, so the twin does not ask for it
        // and the game's device gets no order queue
        CHECK(contains(r.v.driverLog, "CreateDevice P1 ext=[VK_KHR_swapchain,VK_EXT_external_memory_host]"));
        CHECK(!contains(r.v.driverLog, "external_semaphore_fd]") && !contains(r.v.driverLog, "GetDeviceQueue D0 0 1 -> Q100"));
        CHECK(!contains(r.v.driverLog, "GetSemaphoreFdKHR") && !contains(r.v.driverLog, "ImportSemaphoreFdKHR"));
        // the gated D3D12_FENCE query runs (the fake driver reports none) and nothing is imported
        CHECK(jsonHas(r.json, "handoff", "backend", "\"win32-stub\""));
        CHECK(jsonHas(r.json, "handoff", "relay", "0,"));
        CHECK(jsonHas(r.json, "handoff", "d3d12Fence", "\"not reported by either GPU: no D3D12 fence step\""));
        CHECK(contains(r.v.driverLog, "GetPhysicalDeviceExternalSemaphoreProperties P0 D3D12_FENCE") &&
              contains(r.v.driverLog, "GetPhysicalDeviceExternalSemaphoreProperties P1 D3D12_FENCE"));
    }
}
#endif  // O2G_STEPS_WIN32_HANDOFF

#ifdef O2G_STEPS_HOST_RELAY
// The layer built with the host-relay hand-off (O2G_LAYER_HOST_RELAY; its relay
// runs in the calling thread, O2G_LAYER_HOST_RELAY_MANUAL) on the fake driver:
// routing and the present path as with sync_fd, strict order kept, no
// semaphore crosses between the GPUs, and every hand-off (the plan's and the
// link's) is posted to the relay and relayed, none forced.
void testHostRelay() {
    const int frames = 12;
    for (int submit2 = 0; submit2 < 2; ++submit2)
        for (unsigned seed = 1; seed <= 6; ++seed) {
            gTest = std::string("host relay: on, seed ") + std::to_string(seed) + (submit2 ? ", vkQueueSubmit2" : "");
            gOpt = {};
            gOpt.seed = seed;
            gOpt.submit2 = submit2;
            RouteRun r = runRoute(frames);
            checkClean(r);
            CHECK(r.info.routeState == 1 && std::string(r.info.routeNote) == "on");
            if (std::string(r.info.routeNote) != "on") std::fprintf(stderr, "  note: %s (state %u)\n", r.info.routeNote, r.info.routeState);
            CHECK(histIs(r.hist, 1, 1, 1, 0) && r.hist.kept == 0);
            CHECK(r.routeHooks);
            CHECK(r.info.routedGpu1 == 2 * (frames / 2) && r.info.routedGpu0 == 2 * (frames - frames / 2));
            CHECK(r.info.bridges == frames / 2);
            CHECK(r.info.handoffs == 3 * (frames / 2));  // per GPU1 frame: 2 back to GPU0, 1 bridge
            CHECK(r.info.fallbacks == 0 && r.info.linkCopies == uint64_t(frames / 2));
            checkStrict(r, frames, frames / 2);
            // nothing crosses as a semaphore: no export, no import, no semaphore extension asked for
            CHECK(!contains(r.v.driverLog, "GetSemaphoreFdKHR") && !contains(r.v.driverLog, "ImportSemaphoreFdKHR"));
            CHECK(contains(r.v.driverLog, "CreateDevice P0 ext=[VK_KHR_swapchain,VK_EXT_external_memory_host] queues=[0:2,1:1]"));
            CHECK(!contains(r.v.driverLog, "external_semaphore_fd"));
            // the relay: the plan's hand-offs plus one per link copy, all relayed while the game ran
            const std::string want = std::to_string(r.info.handoffs + r.info.linkCopies) + ",";
            CHECK(jsonHas(r.json, "handoff", "backend", "\"host-relay\""));
            CHECK(jsonHas(r.json, "handoff", "relay", "1,"));
            CHECK(jsonHas(r.json, "handoff", "relayPosted", want));
            CHECK(jsonHas(r.json, "handoff", "relayRelayed", want));
            CHECK(jsonHas(r.json, "handoff", "relayForced", "0,") && jsonHas(r.json, "handoff", "relayPending", "0,"));
            CHECK(jsonHas(r.json, "handoff", "relaySignalErrors", "0,") && jsonHas(r.json, "handoff", "relayPostFailed", "0,"));
            CHECK(jsonHas(r.json, "handoff", "relayLastError", "\"\""));
            CHECK(jsonHas(r.json, "handoff", "d3d12Fence", "\"not reported by either GPU: no D3D12 fence step\""));
            if (!jsonHas(r.json, "handoff", "relayRelayed", want)) std::fprintf(stderr, "  json: %s\n", r.json.c_str());
        }

    // the gated D3D12_FENCE query: what each GPU reports; never an import
    const std::pair<uint32_t, const char*> masks[] = {
        {0, "not reported by either GPU: no D3D12 fence step"},
        {1, "not reported by GPU1: no D3D12 fence step"},
        {2, "not reported by GPU0: no D3D12 fence step"},
        {3, "reported by both GPUs; an import across them is not tried (no Windows run)"}};
    for (auto& [mask, text] : masks) {
        gTest = "host relay: D3D12_FENCE query, mask " + std::to_string(mask);
        gOpt = {};
        gOpt.seed = 1;
        gOpt.d3d12FenceMask = mask;
        RouteRun r = runRoute(4);
        checkClean(r);
        CHECK(r.info.routeState == 1);  // the relay stays the hand-off either way
        CHECK(jsonHas(r.json, "handoff", "d3d12Fence", std::string("\"") + text + "\""));
        CHECK(!contains(r.v.driverLog, "Win32Handle"));
    }
}
#endif  // O2G_STEPS_HOST_RELAY

void testPresentPath() {
    const int frames = 12;
    const std::string kTeardown = "drain link, presenter, link objects, quiet (none), KeepAlive (none), routing, twin";
    for (int submit2 = 0; submit2 < 2; ++submit2)
        for (unsigned seed = 1; seed <= 8; ++seed) {
            gTest = "present: GPU1 frames cross, seed " + std::to_string(seed) + (submit2 ? ", vkQueueSubmit2" : "");
            gOpt = {};
            gOpt.seed = seed;
            gOpt.submit2 = submit2;
            RouteRun r = runRoute(frames);
            checkClean(r);
            checkStrict(r, frames, frames / 2);
            CHECK(r.info.routeState == 1 && r.info.crossings == frames / 2 && r.info.crossSkipped == 0);
            CHECK(r.info.twinImages == 3);
            // the twin's stand-ins: the swapchain's size, in device memory, gone after teardown
            CHECK(countLines(r.v.driverLog, "CreateImage D1 640x360") == 3 && countLines(r.v.driverLog, "CreateImage D0") == 0);
            CHECK(countLines(r.v.driverLog, "AllocateMemory D1 type=1") == 3);
            // the link: one pinned host ring, imported into both GPUs (3 slots of 640x360x4, page aligned)
            CHECK(countLines(r.v.driverLog, "AllocateMemory D1 type=2 host") == 1 &&
                  countLines(r.v.driverLog, "AllocateMemory D0 type=2 host") == 1);
            CHECK(countLines(r.v.driverLog, "CreateBuffer D1 size=2764800 external=1") == 1 &&
                  countLines(r.v.driverLog, "CreateBuffer D0 size=2764800 external=1") == 1);
            CHECK(r.info.linkHostBytes == 3 * 921600 && r.info.linkCopies == uint64_t(frames / 2));
            CHECK(countLines(r.v.driverLog, "DestroyImage D1") == 3 && countLines(r.v.driverLog, "FreeMemory D1") == 4 &&
                  countLines(r.v.driverLog, "FreeMemory D0") == 1);
            CHECK(E.images.empty() && E.memory.empty() && E.buffers.empty());
            checkCopies(r, frames / 2);
            // presented from GPU0 only: the game's queue and swapchain; no swapchain on GPU1
            CHECK(countLines(r.v.driverLog, "QueuePresentKHR Q0 ") == size_t(frames) &&
                  countLines(r.v.driverLog, "QueuePresentKHR") == size_t(frames));
            CHECK(countLines(r.v.driverLog, "CreateSwapchainKHR D1") == 0);
            // the driver's present result comes back unchanged
            CHECK(r.presentResults.size() == size_t(frames));
            for (VkResult pr : r.presentResults) CHECK(pr == VK_SUBOPTIMAL_KHR);
            // core/link/teardown.h's order, then routing, then the twin
            CHECK(r.lastTeardown == kTeardown);
            if (r.lastTeardown != kTeardown) std::fprintf(stderr, "  teardown: %s\n", r.lastTeardown.c_str());
            checkJsonDump(r);
        }

    for (unsigned seed = 1; seed <= 4; ++seed) {
        const std::string sd = ", seed " + std::to_string(seed);
        gTest = "present: swapchain recreated" + sd;
        gOpt = {};
        gOpt.seed = seed;
        gOpt.recreateAt = 5;
        RouteRun r = runRoute(frames);
        checkClean(r);
        checkStrict(r, frames, frames / 2);
        CHECK(r.recreations == 1 && r.info.crossings == frames / 2 && r.info.crossSkipped == 0 && r.info.twinImages == 3);
        CHECK(r.info.linkReuses == 0);  // a new size: new stand-ins and a new link
        CHECK(countLines(r.v.driverLog, "CreateImage D1 640x360") == 3 && countLines(r.v.driverLog, "CreateImage D1 800x450") == 3);
        CHECK(countLines(r.v.driverLog, "DestroyImage D1") == 6 && E.images.empty() && E.memory.empty());
        // the old swapchain's stand-ins go after the driver retired it
        CHECK(firstLine(r.v.driverLog, "DestroySwapchainKHR D0 S1") < firstLine(r.v.driverLog, "DestroyImage D1"));

        gTest = "present: minimised (acquire out of date twice)" + sd;
        gOpt = {};
        gOpt.seed = seed;
        gOpt.minimiseAt = 4;
        r = runRoute(frames);
        checkClean(r);
        checkStrict(r, frames, frames / 2);
        CHECK(r.recreations == 2 && r.info.crossings == frames / 2 && r.info.crossSkipped == 0);
        // 640x360 -> 800x450 makes new stand-ins; the second recreation (same size) keeps them and the link
        CHECK(r.info.linkReuses == 1 && r.info.twinImages == 3);
        CHECK(countLines(r.v.driverLog, "CreateImage D1") == 6 && countLines(r.v.driverLog, "DestroyImage D1") == 6);
        CHECK(countLines(r.v.driverLog, "AllocateMemory D1 type=2 host") == 2 &&
              countLines(r.v.driverLog, "AllocateMemory D0 type=2 host") == 2);
        CHECK(E.images.empty() && E.memory.empty() && E.buffers.empty());

        gTest = "present: swapchain recreated at the same size keeps the link" + sd;
        gOpt = {};
        gOpt.seed = seed;
        gOpt.recreateAt = 5;
        gOpt.recreateExtent = {640, 360};
        r = runRoute(frames);
        checkClean(r);
        checkStrict(r, frames, frames / 2);
        CHECK(r.recreations == 1 && r.info.crossings == frames / 2 && r.info.crossSkipped == 0);
        CHECK(r.info.linkReuses == 1 && r.info.twinImages == 3 && r.info.linkHostBytes == 3 * 921600);
        CHECK(r.info.linkCopies == uint64_t(frames / 2));
        // no new stand-ins, no new pinned host import on either GPU in the middle of the run
        CHECK(countLines(r.v.driverLog, "CreateImage D1") == 3 && countLines(r.v.driverLog, "DestroyImage D1") == 3);
        CHECK(countLines(r.v.driverLog, "AllocateMemory D1 type=2 host") == 1 &&
              countLines(r.v.driverLog, "AllocateMemory D0 type=2 host") == 1);
        CHECK(countLines(r.v.driverLog, "CreateSwapchainKHR") == 2);
        CHECK(E.images.empty() && E.memory.empty() && E.buffers.empty());
        // the stand-ins go once, after the last swapchain was retired
        CHECK(lastLine(r.v.driverLog, "DestroySwapchainKHR") < firstLine(r.v.driverLog, "DestroyImage D1"));
        checkJsonDump(r);

        gTest = "present: out of date on a GPU1 frame's present" + sd;
        gOpt = {};
        gOpt.seed = seed;
        gOpt.presentResultAt = 3;
        r = runRoute(frames);
        checkClean(r);
        checkStrict(r, frames, frames / 2);
        CHECK(r.presentResults.size() == size_t(frames) && r.presentResults[3] == VK_ERROR_OUT_OF_DATE_KHR);
        CHECK(r.recreations == 1 && r.info.crossings == frames / 2);

        gTest = "present: device lost on a GPU1 frame's present" + sd;
        gOpt = {};
        gOpt.seed = seed;
        gOpt.presentResultAt = 5;
        gOpt.presentResult = VK_ERROR_DEVICE_LOST;
        r = runRoute(frames);
        checkClean(r);
        CHECK(r.presentResults.size() == size_t(frames) && r.presentResults[5] == VK_ERROR_DEVICE_LOST);  // as the driver said

        gTest = "present: the link fails (GPU1 lost) -> GPU0 only" + sd;
        gOpt = {};
        gOpt.seed = seed;
        gOpt.failSubmitOnQueue = 10;
        gOpt.failSubmitSkip = 3;  // layout set-up; frame 1: A and B run on GPU1, the image's layout for the copy fails
        r = runRoute(frames);
        checkClean(r);
        CHECK(r.info.routeState == 2 && contains(r.info.routeNote, "the link failed"));
        CHECK(r.info.crossings == 0 && r.info.crossSkipped == 1);
        checkStrict(r, frames, 1, 0);
        CHECK(r.lastTeardown == kTeardown);

        gTest = "present: FrameLink's copy-out submit fails -> GPU0 only" + sd;
        gOpt = {};
        gOpt.seed = seed;
        gOpt.failSubmitOnQueue = 10;
        gOpt.failSubmitSkip = 4;  // ... the layout batch went, FrameLink's own submit fails (it throws)
        r = runRoute(frames);
        CHECK(r.misuse.empty() && r.violations.empty());
        for (auto& m : r.misuse) std::fprintf(stderr, "  misuse: %s\n", m.c_str());
        CHECK(r.info.routeState == 2 && contains(r.info.routeNote, "the link failed"));
        CHECK(r.info.crossings == 0 && r.info.crossSkipped == 1 && r.info.linkCopies == 0);
        checkStrict(r, frames, 1, 0);

        // (GPU1 is lost from then on: the next frame's first submit there fails too)
        gTest = "present: the twin image's layout after the copy fails -> that frame still crosses" + sd;
        gOpt = {};
        gOpt.seed = seed;
        gOpt.failSubmitOnQueue = 10;
        gOpt.failSubmitSkip = 5;
        r = runRoute(frames);
        checkClean(r);
        CHECK(r.info.routeState == 2 && r.info.crossings == 1 && r.info.linkCopies == 1);
        checkStrict(r, frames, 1, 1);
        CHECK(r.lastTeardown == kTeardown);
    }

    for (unsigned seed = 1; seed <= 4; ++seed) {
        gTest = "present: the acquire is waited on another queue, seed " + std::to_string(seed);
        gOpt = {};
        gOpt.seed = seed;
        gOpt.acquireViaTransfer = true;
        RouteRun r = runRoute(frames);
        checkClean(r);
        checkStrict(r, frames, frames / 2);
        CHECK(r.info.crossings == frames / 2 && r.info.acquireWaitsMoved == 0 && r.info.otherQueueSubmits == uint64_t(frames));
    }

    for (unsigned seed = 1; seed <= 4; ++seed) {
        const std::string sd = ", seed " + std::to_string(seed);
        // presents lag behind: each image's ready semaphore is signalled again only once that image came back
        gTest = "present: slow presentation engine" + sd;
        gOpt = {};
        gOpt.seed = seed;
        gOpt.slowPresents = true;
        RouteRun r = runRoute(frames);
        checkClean(r);
        checkStrict(r, frames, frames / 2);
        CHECK(r.info.crossings == frames / 2);

        // the game ends without waiting and leaves its swapchain: the layer drains the link and the
        // presenter before it destroys their objects; the present semaphores stay
        gTest = "present: device destroyed with the swapchain and presents still there" + sd;
        gOpt = {};
        gOpt.seed = seed;
        gOpt.rudeEnd = gOpt.leaveSwapchain = true;
        r = runRoute(frames);
        CHECK(r.misuse.empty() && r.violations.empty());
        for (auto& m : r.misuse) std::fprintf(stderr, "  misuse: %s\n", m.c_str());
        CHECK(r.lastTeardown == kTeardown && E.images.empty() && E.memory.empty() && E.buffers.empty());
        // left: the game's own semaphores (as in a rude end that destroys its swapchain) and the 3
        // present semaphores a queued present may wait
        gOpt.leaveSwapchain = false;
        RouteRun rude = runRoute(frames);
        CHECK(rude.misuse.empty() && r.semCreated - r.semDestroyed == rude.semCreated - rude.semDestroyed + 3);
        if (r.lastTeardown != kTeardown) std::fprintf(stderr, "  teardown: %s\n", r.lastTeardown.c_str());

        // ... and GPU1 hangs: nothing the GPUs may still use is destroyed (rule 2)
        gTest = "present: device destroyed while GPU1 hangs" + sd;
        gOpt = {};
        gOpt.seed = seed;
        gOpt.rudeEnd = gOpt.leaveSwapchain = gOpt.twinHangsAtEnd = true;
        r = runRoute(frames);
        CHECK(r.misuse.empty() && r.violations.empty());
        for (auto& m : r.misuse) std::fprintf(stderr, "  misuse: %s\n", m.c_str());
        const std::string abandoned = "drain link (failed), presenter (abandoned), link objects (abandoned), "
                                      "quiet (none), KeepAlive (none), routing, twin";
        CHECK(r.lastTeardown == abandoned);
        if (r.lastTeardown != abandoned) std::fprintf(stderr, "  teardown: %s\n", r.lastTeardown.c_str());
        // left in place: the stand-ins, the link's ring imports and buffers on both GPUs
        CHECK(r.semCreated > r.semDestroyed && E.images.size() == 3 && E.memory.size() == 5 && E.buffers.size() == 2);
    }

    gTest = "present: no stand-in images on GPU1 -> GPU0 only";
    gOpt = {};
    gOpt.failImageOnDevice = 1;
    RouteRun r = runRoute(frames);
    checkClean(r);
    CHECK(r.info.routeState == 2 && contains(r.info.routeNote, "images for a swapchain could not be made"));
    CHECK(r.info.routedGpu1 == 0 && r.info.crossings == 0 && r.info.twinImages == 0 && E.images.empty());
    checkStrict(r, frames, 0);

    // synchronization2 (the link records it on both GPUs)
    auto chainOf = [](const std::string& log, const char* pd) {
        for (const std::string& l : lines(log))
            if (l.rfind(std::string("CreateDevice ") + pd + " ", 0) == 0) {
                const size_t a = l.find("chain=[");
                return l.substr(a, l.find(']', a) - a + 1);
            }
        return std::string();
    };
    auto count = [](const std::string& hay, const std::string& n) {
        size_t c = 0;
        for (size_t at = hay.find(n); at != std::string::npos; at = hay.find(n, at + 1)) ++c;
        return c;
    };
    const std::string kSync2 = std::to_string(int(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES));
    const std::string k13 = std::to_string(int(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES));

    gTest = "present: the layer turns synchronization2 on for the link, on both devices";
    gOpt = {};
    r = runRoute(frames);
    checkClean(r);
    CHECK(r.info.routeState == 1 && r.info.crossings == frames / 2);
    CHECK(count(chainOf(r.v.driverLog, "P0"), kSync2) == 1 && count(chainOf(r.v.driverLog, "P1"), kSync2) == 1);

    gTest = "present: the game turns synchronization2 on itself -> not added again";
    for (int g13 : {2, 3}) {
        gOpt = {};
        gOpt.game13 = g13;
        r = runRoute(frames);
        checkClean(r);
        CHECK(r.info.routeState == 1 && r.info.crossings == frames / 2);
        CHECK(count(chainOf(r.v.driverLog, "P0"), kSync2) == (g13 == 3 ? 1u : 0u));
        CHECK(count(chainOf(r.v.driverLog, "P0"), k13) == (g13 == 2 ? 1u : 0u));
        CHECK(chainOf(r.v.driverLog, "P0") == chainOf(r.v.driverLog, "P1"));  // the twin has the game's features
    }

    gTest = "present: the game's Vulkan 1.3 features leave synchronization2 off -> routing off, its chain unchanged";
    gOpt = {};
    gOpt.game13 = 1;
    r = runRoute(frames);
    checkClean(r);
    CHECK(r.info.routeState == 0 && contains(r.info.routeNote, "leave synchronization2 off"));
    CHECK(r.info.routedGpu1 == 0 && r.info.crossings == 0 && count(r.v.driverLog, kSync2) == 0);
    CHECK(count(chainOf(r.v.driverLog, "P0"), k13) == 1);

    gTest = "present: GPUs without synchronization2 -> routing off, nothing added";
    gOpt = {};
    gOpt.noSync2 = true;
    r = runRoute(frames);
    checkClean(r);
    CHECK(r.info.routeState == 0 && contains(r.info.routeNote, "needs Vulkan 1.3 with synchronization2"));
    CHECK(r.info.routedGpu1 == 0 && r.info.crossings == 0 && count(r.v.driverLog, kSync2) == 0);
    checkStrict(r, frames, 0);

    gTest = "present: the surface does not allow copies into its images -> GPU0 only";
    gOpt = {};
    gOpt.surfaceNoTransferDst = true;
    r = runRoute(frames);
    checkClean(r);
    CHECK(r.info.routeState == 2 && contains(r.info.routeNote, "cannot take the link's copy"));
    CHECK(r.info.routedGpu1 == 0 && r.info.crossings == 0 && r.info.linkHostBytes == 0);
    CHECK(countLines(r.v.driverLog, "CreateSwapchainKHR D0 640x360 usage=0x10 ") == 1);  // the game's usage, unchanged
    checkStrict(r, frames, 0);

    gTest = "present: by default the swapchain's images also take transfer copies";
    gOpt = {};
    r = runRoute(frames);
    CHECK(countLines(r.v.driverLog, "CreateSwapchainKHR D0 640x360 usage=0x12 ") == 1);

    for (int dv = 0; dv < 2; ++dv) {
        gTest = "present: the link's host memory import fails on D" + std::to_string(dv) + " -> GPU0 only, nothing left";
        gOpt = {};
        gOpt.failHostImportOnDevice = dv;
        r = runRoute(frames);
        checkClean(r);
        CHECK(r.info.routeState == 2 && contains(r.info.routeNote, "the link for a swapchain could not be made"));
        CHECK(r.info.routedGpu1 == 0 && r.info.crossings == 0 && r.info.linkHostBytes == 0);
        CHECK(E.memory.empty() && E.buffers.empty() && E.images.empty());
        checkStrict(r, frames, 0);
    }

    for (unsigned seed = 1; seed <= 4; ++seed) {
        gTest = "present: from the game's transfer queue (another family) -> not crossed, seed " + std::to_string(seed);
        gOpt = {};
        gOpt.seed = seed;
        gOpt.presentViaTransfer = true;
        r = runRoute(frames);
        checkClean(r);
        CHECK(r.info.routeState == 1 && contains(r.info.routeNote, "another queue family"));
        CHECK(r.info.crossings == 0 && r.info.crossSkipped == frames / 2 && r.info.linkCopies == 0);
        CHECK(countLines(r.v.driverLog, "QueuePresentKHR") == size_t(frames));
    }

    for (unsigned seed = 1; seed <= 8; ++seed) {
        gTest = "present: no submit waits the acquire, the present does -> the copy-in still after it, seed " +
                std::to_string(seed);
        gOpt = {};
        gOpt.seed = seed;
        gOpt.acquireInPresent = true;
        r = runRoute(frames);
        checkClean(r);  // incl. the fake's check: every copy into a swapchain image waits (through semaphores) its acquire
        checkStrict(r, frames, frames / 2);
        CHECK(r.info.routeState == 1 && r.info.crossings == frames / 2 && r.info.crossSkipped == 0);
        CHECK(r.info.acquireWaitsMoved == 0);

        gTest = "present: no submit waits the acquire, FrameLink's copy-out fails -> GPU0 only, no wait lost, seed " +
                std::to_string(seed);
        gOpt.failSubmitOnQueue = 10;
        gOpt.failSubmitSkip = 4;
        r = runRoute(frames);
        CHECK(r.misuse.empty() && r.violations.empty());
        for (auto& m : r.misuse) std::fprintf(stderr, "  misuse: %s\n", m.c_str());
        for (auto& m : r.violations) std::fprintf(stderr, "  violation: %s\n", m.c_str());
        CHECK(r.info.routeState == 2 && contains(r.info.routeNote, "the link failed") && r.info.crossings == 0);
        CHECK(r.presentResults.size() == size_t(frames));
    }
    // The gate's own submit failing (the sixth on the order queue: frame 0's and frame 1's relays
    // come first). The acquires go back to the game's present, which waits them itself.
    gTest = "present: no submit waits the acquire, the gate's submit fails -> GPU0 only, nothing lost";
    gOpt = {};
    gOpt.acquireInPresent = true;
    gOpt.failSubmitOnQueue = 100;
    gOpt.failSubmitSkip = 5;
    gOpt.failSubmitOnce = true;
    gOpt.failSubmitResult = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    r = runRoute(frames);
    CHECK(contains(r.info.routeNote, "the wait for an acquire on the order queue failed") && r.info.routeState == 2);
    CHECK(r.misuse.empty() && r.violations.empty() && r.info.crossings == 0);
    for (auto& m : r.misuse) std::fprintf(stderr, "  misuse: %s\n", m.c_str());
    CHECK(r.presentResults.size() == size_t(frames));

    gTest = "present: no submit waits the acquire, the gate's submit loses the device -> routing lost";
    gOpt.failSubmitResult = VK_ERROR_DEVICE_LOST;
    r = runRoute(frames);
    CHECK(r.info.routeState == 3 && contains(r.info.routeNote, "lost: the wait for an acquire"));
    CHECK(histIs(r.hist, 1, 1, 3, 1) && r.hist.kept == 1 && r.hist.first[0].to == 3);
    {
        // lost: nothing more goes on the layer's order queue
        const std::string log = r.v.driverLog;
        size_t at = 0;
        for (int i = 0; i < 6 && at != std::string::npos; ++i) at = log.find("QueueSubmit Q100", i ? at + 1 : 0);
        CHECK(at != std::string::npos && log.find("QueueSubmit Q100", at + 1) == std::string::npos &&
              log.find("QueueSubmit2 Q100", at + 1) == std::string::npos);
    }
    CHECK(r.misuse.empty() && r.violations.empty() && r.presentResults.size() == size_t(frames));

    gTest = "present: DXVK and vkd3d stay off with the gate's variables set";
    for (const char* engine : {"DXVK", "vkd3d"}) {
        gOpt = {};
        r = runRoute(frames, engine);
        CHECK(r.v.createDevice == VK_SUCCESS && r.misuse.empty() && r.violations.empty());
        CHECK(r.info.active == 0 && r.info.routeState == 0 && r.info.crossings == 0);
        CHECK(countLines(r.v.driverLog, "CreateImage") == 0 && countLines(r.v.driverLog, "CreateDevice P1") == 0);
    }
    gOpt = {};
}

// Every game signal made once, in app order: timeline values 1..2F in increasing
// order, each render-done semaphore once per frame of its slot, one fence per frame.
void checkSignals(const RouteRun& r, int frames) {
    std::vector<uint64_t> tl;
    std::map<uint64_t, int> done, fences;
    for (const sim::Event& e : r.ev) {
        if (e.kind == sim::Event::Signal && e.obj == r.timelineH) tl.push_back(e.value);
        for (int k = 0; k < 3; ++k) {
            if (e.kind == sim::Event::Signal && e.obj == r.doneH[k]) done[k]++;
            if (e.kind == sim::Event::Fence && e.obj == r.fenceH[k]) fences[k]++;
        }
    }
    for (int k = 0; k < 3; ++k) CHECK(fences[k] == (frames - k + 2) / 3);
    bool inOrder = tl.size() == size_t(2 * frames);
    for (size_t i = 0; inOrder && i < tl.size(); ++i) inOrder = tl[i] == i + 1;
    CHECK(inOrder);
    if (!inOrder) std::fprintf(stderr, "  timeline: %zu signals\n", tl.size());
    for (int k = 0; k < 3; ++k) CHECK(done[k] == (frames - k + 2) / 3);
    CHECK(r.presentResults.size() == size_t(frames));
}

// docs/p5-vulkan-layer.md, open items: one submit on GPU0 (the game's queue or the
// order queue) fails once, at every position of the first 12, with either error, in
// 8 completion orders, with the acquire waited by a submit or only by the present.
void testFailedGpu0Submit() {
    const int frames = 12;
    int runs = 0, lostRuns = 0, oomRuns = 0;
    for (int queue : {0, 100})
        for (VkResult err : {VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_OUT_OF_HOST_MEMORY, VK_ERROR_DEVICE_LOST})
            for (int aip = 0; aip < 2; ++aip)
                for (int skip = 0; skip < 12; ++skip)
                    for (unsigned seed = 1; seed <= 8; ++seed) {
                        gTest = "failed GPU0 submit: Q" + std::to_string(queue) + " submit " + std::to_string(skip) +
                                " fails with " + std::to_string(err) + (aip ? ", acquire in the present" : "") +
                                ", seed " + std::to_string(seed);
                        gOpt = {};
                        gOpt.seed = seed;
                        gOpt.acquireInPresent = aip;
                        gOpt.failSubmitOnQueue = queue;
                        gOpt.failSubmitSkip = skip;
                        gOpt.failSubmitOnce = true;
                        gOpt.failSubmitResult = err;
                        RouteRun r = runRoute(frames);
                        runs++;
                        // nothing misused or left waiting, whatever happened
                        CHECK(r.v.createDevice == VK_SUCCESS && r.misuse.empty() && r.violations.empty());
                        for (size_t i = 0; i < r.misuse.size() && i < 3; ++i) std::fprintf(stderr, "  misuse: %s\n", r.misuse[i].c_str());
                        for (size_t i = 0; i < r.violations.size() && i < 3; ++i) std::fprintf(stderr, "  violation: %s\n", r.violations[i].c_str());
                        if (err == VK_ERROR_DEVICE_LOST) {
                            // routing is lost; a game submit that failed gets the driver's error unchanged
                            CHECK(r.info.routeState == 3 && contains(r.info.routeNote, "lost: "));
                            CHECK(r.submitErrors.empty() || (r.submitErrors.size() == 1 && r.submitErrors[0] == err));
                            lostRuns++;
                        } else {
                            // out of memory: GPU0 only, the game never sees the error, every signal made in order
                            CHECK(r.info.routeState == 2 && contains(r.info.routeNote, "GPU0 only"));
                            CHECK(r.submitErrors.empty());
                            CHECK(r.semCreated == r.semDestroyed);
                            checkSignals(r, frames);
                            oomRuns++;
                        }
                        if (gFailed > 40) return;
                    }
    // the last game-lane submit of the run fails: no later batch signals a higher value of the
    // layer's GPU0 timeline, so teardown must wait only for the values submitted batches signal
    gTest = "failed GPU0 submit: the run's last game-queue submit runs out of memory";
    gOpt = {};
    gOpt.failSubmitOnQueue = 0;
    gOpt.failSubmitSkip = 11;  // 11 frames: frames 0, 2, .., 10 on GPU0, two submits each
    gOpt.failSubmitOnce = true;
    gOpt.failSubmitResult = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    {
        RouteRun r = runRoute(11);
        CHECK(r.misuse.empty() && r.violations.empty() && r.info.routeState == 2);
        CHECK(r.semCreated == r.semDestroyed && contains(r.lastTeardown, "routing") && !contains(r.info.routeNote, "not drained"));
        checkSignals(r, 11);
    }

    gTest = "failed GPU0 submit: all positions ran";
    CHECK(runs == 2 * 3 * 2 * 12 * 8 && lostRuns == runs / 3 && oomRuns == 2 * runs / 3);

    // the two out-of-memory paths that complete a plan part-way, seen in the driver's log
    gTest = "failed GPU0 submit: a GPU0 frame's relays fail -> they go on the game queue after the order lane";
    gOpt = {};
    gOpt.failSubmitOnQueue = 100;
    gOpt.failSubmitSkip = 0;  // frame 0 (GPU0): game lane on Q0, then its relays on Q100: the first Q100 submit
    gOpt.failSubmitOnce = true;
    gOpt.failSubmitResult = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    RouteRun r = runRoute(frames);
    CHECK(r.misuse.empty() && r.violations.empty() && r.info.routeState == 2);
    {
        // after the failed Q100 submit: the order queue went idle, then the relays went on Q0
        const std::string log = r.v.driverLog;
        const size_t failAt = log.find("QueueSubmit Q100");
        const size_t idle = log.find("QueueWaitIdle Q100", failAt);
        const size_t relay = log.find("QueueSubmit Q0", failAt);
        CHECK(failAt != std::string::npos && idle != std::string::npos && relay != std::string::npos && idle < relay);
    }
    checkSignals(r, frames);

    gTest = "failed GPU0 submit: a GPU1 frame's relays fail -> the frame runs again on GPU0's order queue";
    gOpt = {};
    gOpt.failSubmitOnQueue = 100;
    gOpt.failSubmitSkip = 2;  // frame 1 (GPU1): its first order submit after the twin's
    gOpt.failSubmitOnce = true;
    gOpt.failSubmitResult = VK_ERROR_OUT_OF_HOST_MEMORY;
    r = runRoute(frames);
    CHECK(r.misuse.empty() && r.violations.empty() && r.info.routeState == 2);
    CHECK(r.info.routedGpu1 == 1 && r.info.crossings == 0);
    checkSignals(r, frames);
    gOpt = {};
}
}  // namespace

// Swapchain formats: the link copies every uncompressed single-plane colour
// format with a 1, 2, 4, 8, 16 or 32-byte texel; the ring slots are sized for
// it. Others (block-compressed, depth/stencil, multi-planar, 3/6/12/24-byte
// texels) keep the frames on GPU0, with nothing made on GPU1.
void testFormats() {
    const int frames = 8;
    struct Crossing { VkFormat f; uint64_t bpp; };
    const Crossing crossing[] = {
        {VK_FORMAT_R16G16B16A16_SFLOAT, 8}, {VK_FORMAT_R16G16B16A16_UNORM, 8}, {VK_FORMAT_R16G16B16A16_SNORM, 8},
        {VK_FORMAT_R32G32_SFLOAT, 8},       {VK_FORMAT_R32G32_UINT, 8},        {VK_FORMAT_R64_UINT, 8},
        {VK_FORMAT_B8G8R8A8_SRGB, 4},       {VK_FORMAT_A2B10G10R10_UNORM_PACK32, 4},
        {VK_FORMAT_B10G11R11_UFLOAT_PACK32, 4}, {VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, 4},
        {VK_FORMAT_R5G6B5_UNORM_PACK16, 2}, {VK_FORMAT_A4R4G4B4_UNORM_PACK16, 2}, {VK_FORMAT_R16_SFLOAT, 2},
        {VK_FORMAT_R8_UNORM, 1},            {VK_FORMAT_R32G32B32A32_SFLOAT, 16}, {VK_FORMAT_R64G64B64A64_SFLOAT, 32},
    };
    for (const Crossing& c : crossing)
        for (unsigned seed = 1; seed <= 2; ++seed) {
            gTest = "format " + std::to_string(c.f) + " (" + std::to_string(c.bpp) + " bytes): GPU1 frames cross, seed " +
                    std::to_string(seed);
            gOpt = {};
            gOpt.seed = seed;
            gOpt.swapFormat = c.f;
            RouteRun r = runRoute(frames);
            checkClean(r);
            checkStrict(r, frames, frames / 2);
            CHECK(r.info.routeState == 1 && r.info.crossings == frames / 2 && r.info.crossSkipped == 0);
            if (r.info.routeState != 1) std::fprintf(stderr, "  note: %s\n", r.info.routeNote);
            CHECK(countLines(r.v.driverLog, "CreateImage D1 640x360 format=" + std::to_string(c.f) + " ") == 3);
            const uint64_t stride = (640 * 360 * c.bpp + 4095) / 4096 * 4096;
            CHECK(r.info.linkHostBytes == 3 * stride && r.info.linkCopies == uint64_t(frames / 2));
            CHECK(countLines(r.v.driverLog, "CreateBuffer D1 size=" + std::to_string(3 * stride) + " external=1") == 1 &&
                  countLines(r.v.driverLog, "CreateBuffer D0 size=" + std::to_string(3 * stride) + " external=1") == 1);
            checkCopies(r, frames / 2, c.bpp);
            CHECK(E.images.empty() && E.memory.empty() && E.buffers.empty());
        }

    const VkFormat stay[] = {
        VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_BC7_SRGB_BLOCK, VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK,
        VK_FORMAT_ASTC_4x4_UNORM_BLOCK, VK_FORMAT_D32_SFLOAT, VK_FORMAT_D24_UNORM_S8_UINT,
        VK_FORMAT_G8_B8R8_2PLANE_420_UNORM, VK_FORMAT_G8B8G8R8_422_UNORM, VK_FORMAT_R8G8B8_UNORM,
        VK_FORMAT_B8G8R8_SRGB, VK_FORMAT_R16G16B16_SFLOAT, VK_FORMAT_R32G32B32_SFLOAT, VK_FORMAT_R64G64B64_UINT,
        VK_FORMAT_UNDEFINED, VkFormat(0x7FFF0001),
    };
    for (VkFormat f : stay) {
        gTest = "format " + std::to_string(f) + ": not copied by the link -> GPU0 only, nothing made on GPU1";
        gOpt = {};
        gOpt.swapFormat = f;
        RouteRun r = runRoute(frames);
        checkClean(r);
        checkStrict(r, frames, 0);
        CHECK(r.info.routeState == 2 &&
              contains(r.info.routeNote, "the link does not copy swapchain format " + std::to_string(f)));
        if (r.info.routeState != 2) std::fprintf(stderr, "  note: %s\n", r.info.routeNote);
        CHECK(r.info.crossings == 0 && r.info.routedGpu1 == 0 && r.info.routedGpu0 == 2 * frames);
        CHECK(r.info.twinImages == 0 && r.info.linkHostBytes == 0);
        CHECK(countLines(r.v.driverLog, "CreateImage D1") == 0 && countLines(r.v.driverLog, "CreateBuffer") == 0 &&
              countLines(r.v.driverLog, "AllocateMemory D1 type=2 host") == 0);
        CHECK(countLines(r.v.driverLog, "QueuePresentKHR Q0 ") == size_t(frames));
    }
    gOpt = {};
}

// The layer built with O2G_LAYER_ALLOW_REAL_TWIN (test-only library): a real
// GPU's twin needs the OK file, no GPU_STOP, GPU1_IN_VM or GPU1_VM_ONLY next
// to it and no stop file; the test driver needs none of them.
[[maybe_unused]] void testRealTwinGate() {
    gOpt = {};
    gOpt.timeline = false;
    OkDir okd;
    E.vendor = fake::kNvidiaVendor;
    setRealEnv(nullptr, nullptr);
    expectNoTwin("real build, no OK file", "not created: real GPU and O2G_LAYER_REAL_OK_FILE is not set");
    setRealEnv("", nullptr);
    expectNoTwin("real build, empty OK file", "O2G_LAYER_REAL_OK_FILE is not set");
    setRealEnv("ok", nullptr);
    expectNoTwin("real build, relative OK file", "O2G_LAYER_REAL_OK_FILE is not an absolute path");
    setRealEnv((okd.dir + "/missing").c_str(), nullptr);
    expectNoTwin("real build, missing OK file", "O2G_LAYER_REAL_OK_FILE names no file");
    setRealEnv(okd.dir.c_str(), nullptr);
    expectNoTwin("real build, OK file is a folder", "O2G_LAYER_REAL_OK_FILE names no file");
    OkDir::touch(okd.dir + "/GPU_STOP");
    setRealEnv(okd.ok.c_str(), nullptr);
    expectNoTwin("real build, GPU_STOP next to the OK file", "GPU_STOP exists next to the OK file");
    unlink((okd.dir + "/GPU_STOP").c_str());
    OkDir::touch(okd.dir + "/GPU1_IN_VM");
    expectNoTwin("real build, GPU1_IN_VM next to the OK file", "GPU1_IN_VM exists next to the OK file");
    unlink((okd.dir + "/GPU1_IN_VM").c_str());
    OkDir::touch(okd.dir + "/GPU1_VM_ONLY");
    expectNoTwin("real build, GPU1_VM_ONLY next to the OK file", "GPU1_VM_ONLY exists next to the OK file");
    unlink((okd.dir + "/GPU1_VM_ONLY").c_str());
    OkDir::touch(okd.dir + "/stop");
    setRealEnv(okd.ok.c_str(), (okd.dir + "/stop").c_str());
    expectNoTwin("real build, stop file exists", "the stop file (O2G_LAYER_STOP_FILE) exists");
    unlink((okd.dir + "/stop").c_str());

    // every switch right: the twin is made on the real-vendor fake GPU (the
    // present path stays limited to the test driver)
    gTest = "twin: real build, OK file, no stop flag";
    setRealEnv(okd.ok.c_str(), (okd.dir + "/stop").c_str());
    setEnv("1", "1");
    O2gAfrDeviceInfo info{};
    GameView v = play(true, "Game", 4, [&](VkInstance, VkDevice d, VkQueue) { info = infoOf(d); });
    CHECK(v.createDevice == VK_SUCCESS && info.twinCreated == 1 && info.twinLive == 1);
    CHECK(contains(info.twinNote, "twin created on GPU index 1"));
    if (!contains(info.twinNote, "twin created")) std::fprintf(stderr, "  note: %s\n", info.twinNote);
    CHECK(contains(v.driverLog, "QueuePresentKHR Q0"));
    // checked again at the next vkCreateDevice: GPU_STOP appears, no twin
    OkDir::touch(okd.dir + "/GPU_STOP");
    expectNoTwin("real build, GPU_STOP after a run", "GPU_STOP exists next to the OK file");
    unlink((okd.dir + "/GPU_STOP").c_str());
    // the same for GPU1_IN_VM: the second GPU handed to a virtual machine
    OkDir::touch(okd.dir + "/GPU1_IN_VM");
    expectNoTwin("real build, GPU1_IN_VM after a run", "GPU1_IN_VM exists next to the OK file");
    unlink((okd.dir + "/GPU1_IN_VM").c_str());
    OkDir::touch(okd.dir + "/GPU1_VM_ONLY");
    expectNoTwin("real build, GPU1_VM_ONLY after a run", "GPU1_VM_ONLY exists next to the OK file");
    unlink((okd.dir + "/GPU1_VM_ONLY").c_str());

    // the unlock: once a marker is removed the next vkCreateDevice makes the
    // twin again (nothing remembered); both markers: the first one is named,
    // and the twin waits for the second to go too
    for (const char* m : {"GPU1_IN_VM", "GPU1_VM_ONLY"}) {
        OkDir::touch(okd.dir + "/" + m);
        expectNoTwin((std::string("real build, ") + m + " before the unlock").c_str(),
                     (std::string(m) + " exists next to the OK file").c_str());
        unlink((okd.dir + "/" + m).c_str());
        gTest = std::string("twin: real build, ") + m + " removed";
        setEnv("1", "1");
        info = {};
        v = play(true, "Game", 4, [&](VkInstance, VkDevice d, VkQueue) { info = infoOf(d); });
        CHECK(v.createDevice == VK_SUCCESS && info.twinCreated == 1 && info.twinLive == 1);
        CHECK(contains(info.twinNote, "twin created on GPU index 1"));
    }
    OkDir::touch(okd.dir + "/GPU1_IN_VM");
    OkDir::touch(okd.dir + "/GPU1_VM_ONLY");
    expectNoTwin("real build, both markers", "GPU1_IN_VM exists next to the OK file");
    unlink((okd.dir + "/GPU1_IN_VM").c_str());
    expectNoTwin("real build, GPU1_VM_ONLY left", "GPU1_VM_ONLY exists next to the OK file");
    unlink((okd.dir + "/GPU1_VM_ONLY").c_str());
    gTest = "twin: real build, both markers removed";
    setEnv("1", "1");
    info = {};
    v = play(true, "Game", 4, [&](VkInstance, VkDevice d, VkQueue) { info = infoOf(d); });
    CHECK(info.twinCreated == 1 && info.twinLive == 1);

    // the test driver: no switch needed
    E.vendor = fake::kTestVendor;
    setRealEnv(nullptr, nullptr);
    gTest = "twin: real build, test driver";
    setEnv("1", "1");
    info = {};
    v = play(true, "Game", 4, [&](VkInstance, VkDevice d, VkQueue) { info = infoOf(d); });
    CHECK(info.twinCreated == 1);
    setEnv(nullptr, nullptr);
    gOpt = {};
}

// ---- the "O2G:" lines (OPEN2GPU_LOG; src/log_line.h) ----------------------------
// Runs first: the end line's counts are process-wide since the layer was
// loaded, so this test sees them from zero, as a game would.
std::string readFile(const std::string& path) {
    std::string out;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return out;
    char buf[4096];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) out.append(buf, n);
    std::fclose(f);
    return out;
}
bool exists(const std::string& path) { return access(path.c_str(), F_OK) == 0; }

// The "O2G: <kind>" lines of a text.
std::vector<std::string> o2gLines(const std::string& text, const char* kind = nullptr) {
    std::vector<std::string> out;
    for (const std::string& l : lines(text))
        if (l.rfind("O2G: ", 0) == 0 && (!kind || l.rfind(std::string("O2G: ") + kind + " ", 0) == 0)) out.push_back(l);
    return out;
}
// The value of key=... in a line (quoted values keep their quotes); "?" when missing.
std::string field(const std::string& line, const std::string& key) {
    const std::string k = " " + key + "=";
    size_t a = line.find(k);
    if (a == std::string::npos) return "?";
    a += k.size();
    size_t b = a;
    if (b < line.size() && line[b] == '"') {
        for (++b; b < line.size() && line[b] != '"'; ++b)
            if (line[b] == '\\') ++b;
        return line.substr(a, b + 1 - a);
    }
    while (b < line.size() && line[b] != ' ') ++b;
    return line.substr(a, b - a);
}
// A "1.234" millisecond field in microseconds; UINT64_MAX when missing or "na".
uint64_t micros(const std::string& line, const std::string& key) {
    const std::string v = field(line, key);
    const size_t dot = v.find('.');
    if (dot == std::string::npos || v.size() != dot + 4) return UINT64_MAX;
    return std::stoull(v.substr(0, dot)) * 1000 + std::stoull(v.substr(dot + 1));
}
uint64_t num(const std::string& line, const std::string& key) {
    const std::string v = field(line, key);
    if (v.empty() || v.find_first_not_of("0123456789") != std::string::npos) return UINT64_MAX;
    return std::stoull(v);
}

// Runs `fn` with stderr going to a file; returns what was written there.
std::string captureStderr(const std::function<void()>& fn, const std::string& path) {
    std::fflush(stderr);
    const int saved = dup(2);
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f || saved < 0) return "?";
    dup2(fileno(f), 2);
    fn();
    std::fflush(stderr);
    dup2(saved, 2);
    close(saved);
    std::fclose(f);
    return readFile(path);
}

void testLogLines() {
    char dirTemplate[] = "/tmp/o2g-layer-log-XXXXXX";
    const char* dir = mkdtemp(dirTemplate);
    CHECK(dir != nullptr);
    if (!dir) return;
    const std::string d = dir;
    const char* const kCounts[] = {"layer_objects", "own_devices", "own_semaphores", "own_pools", "own_cmdbufs",
                                   "own_images", "own_memory", "own_links", "ext_added", "queues_added",
                                   "features_added", "not_forwarded"};
    auto setLog = [](const char* level, const std::string& file) {
        if (level) setenv("OPEN2GPU_LOG", level, 1); else unsetenv("OPEN2GPU_LOG");
        if (!file.empty()) setenv("OPEN2GPU_LOG_FILE", file.c_str(), 1); else unsetenv("OPEN2GPU_LOG_FILE");
    };
    gOpt = {};
    setEnv(nullptr, nullptr);
    unsetenv("OPEN2GPU_LOG");
    GameView ref = play(false, "Game", 7);

    // Off: OPEN2GPU_LOG unset, 0, or anything but 1/2: nothing written anywhere,
    // the file is not even created, the driver sees what it sees without the layer.
    for (const char* level : {(const char*)nullptr, "0", "", "yes", "11"}) {
        gTest = std::string("log off: OPEN2GPU_LOG=") + (level ? level : "unset");
        const std::string file = d + "/off.log";
        setEnv("1", nullptr);
        setLog(level, file);
        GameView v;
        const std::string err = captureStderr([&] { v = play(true, "Game", 7); }, d + "/off.err");
        CHECK(err.empty());
        CHECK(!exists(file));
        CHECK(v.driverLog == ref.driverLog);
    }

    // Lines, gate off (OPEN2GPU_AFR=1 alone, the real-title pass-through run).
    gTest = "log=1, gate off";
    const std::string file1 = d + "/one.log";
    setEnv("1", nullptr);
    setLog("1", file1);
    GameView v1;
    PFN_vkVoidFunction presentGot = nullptr, presentDrv = nullptr, submitGot = nullptr, submitDrv = nullptr;
    const std::string err1 = captureStderr([&] {
        v1 = play(true, "Game", 7, [&](VkInstance, VkDevice dev, VkQueue) {
            presentGot = L.gdpa(dev, "vkQueuePresentKHR");
            presentDrv = fake::Gdpa(dev, "vkQueuePresentKHR");
            submitGot = L.gdpa(dev, "vkQueueSubmit");
            submitDrv = fake::Gdpa(dev, "vkQueueSubmit");
        });
    }, d + "/one.err");
    const std::string out1 = readFile(file1);
    CHECK(out1 == err1);  // the same lines on stderr and in the file
    CHECK(o2gLines(out1).size() == 3 && lines(out1).size() == 3);
    CHECK(presentGot == presentDrv && submitGot == submitDrv);  // no hook added
    {
        auto st = o2gLines(out1, "start"), dv = o2gLines(out1, "device"), en = o2gLines(out1, "end");
        CHECK(st.size() == 1 && dv.size() == 1 && en.size() == 1);
        if (st.size() == 1 && dv.size() == 1 && en.size() == 1) {
            CHECK(field(st[0], "inst") == "1" && field(dv[0], "inst") == "1" && field(en[0], "inst") == "1");
            CHECK(field(st[0], "gate") == "\"off: no OPEN2GPU_AFR_TEST_HOOKS=1\"");
            CHECK(field(st[0], "engine") == "\"Game\"" && field(st[0], "app") == "none");
            CHECK(field(st[0], "api") == "1.3.0" && field(st[0], "engine_version") == "0.0.0");
            CHECK(field(st[0], "hooks") == "none" && field(st[0], "log") == "1" && field(st[0], "log_file") == "opened");
            CHECK(field(st[0], "result") == "VK_SUCCESS" && field(st[0], "layer_interface") == "2");
            CHECK(field(st[0], "commit") != "?" && !field(st[0], "commit").empty());
            CHECK(num(st[0], "pid") == static_cast<uint64_t>(getpid()));
            CHECK(field(dv[0], "gpu") == "\"fake GPU 0\"" && field(dv[0], "type") == "discrete");
            CHECK(field(dv[0], "gpus") == "2" && field(dv[0], "index") == "0" && field(dv[0], "result") == "VK_SUCCESS");
            CHECK(field(dv[0], "ext_requested") == "1" && field(dv[0], "ext_added") == "0");
            CHECK(field(dv[0], "queues_added") == "0" && field(dv[0], "features_added") == "0");
            CHECK(field(dv[0], "vendor") == "0x1ffff");
            CHECK(field(en[0], "reason") == "destroy" && field(en[0], "scope") == "process");
            for (const char* k : kCounts) {
                CHECK(num(en[0], k) == 0);
                if (num(en[0], k) != 0) std::fprintf(stderr, "  %s: %s\n", k, field(en[0], k).c_str());
            }
            CHECK(field(en[0], "presents") == "na" && field(en[0], "swapchains") == "na");
            CHECK(field(en[0], "gaps") == "0" && field(en[0], "gap_median_ms") == "na");
            CHECK(field(en[0], "not_ok") == "0" && field(en[0], "not_ok_first") == "none");
            CHECK(field(en[0], "devices") == "6");  // process-wide: the 5 runs above went through the layer too
        }
    }
    // the driver sees the game's calls plus, at vkCreateDevice, one GPU list
    // (count, then list) and one property read for the device line
    {
        auto a = lines(ref.driverLog), b = lines(v1.driverLog);
        CHECK(isSubsequence(a, b) && b.size() == a.size() + 3);
        std::multiset<std::string> extra(b.begin(), b.end());
        for (const std::string& l : a) extra.erase(extra.find(l));
        for (const std::string& l : extra)
            CHECK(l.rfind("EnumeratePhysicalDevices ", 0) == 0 || l == "GetPhysicalDeviceProperties P0");
        CHECK(E.submitLog.size() > 0);
    }

    // Presents timed (OPEN2GPU_LOG=2), gate off: one hook on present, nothing else;
    // the engine name with a quote and a newline comes out escaped.
    gTest = "log=2, gate off";
    const std::string file2 = d + "/two.log";
    setLog("2", file2);
    const char* oddEngine = "Game \"2\"\n";
    GameView refOdd;
    {
        setEnv(nullptr, nullptr);
        refOdd = play(false, oddEngine, 7);
        setEnv("1", nullptr);
    }
    auto refSubmits = E.submitLog;
    GameView v2;
    captureStderr([&] {
        v2 = play(true, oddEngine, 7, [&](VkInstance, VkDevice dev, VkQueue) {
            presentGot = L.gdpa(dev, "vkQueuePresentKHR");
            presentDrv = fake::Gdpa(dev, "vkQueuePresentKHR");
            submitGot = L.gdpa(dev, "vkQueueSubmit");
            submitDrv = fake::Gdpa(dev, "vkQueueSubmit");
        });
    }, d + "/two.err");
    CHECK(presentGot != presentDrv && submitGot == submitDrv);
    CHECK(E.submitLog == refSubmits);
    const std::string out2 = readFile(file2);
    auto st2 = o2gLines(out2, "start"), en2 = o2gLines(out2, "end");
    CHECK(st2.size() == 1 && en2.size() == 1);
    if (st2.size() == 1 && en2.size() == 1) {
        CHECK(field(st2[0], "inst") == "2" && field(st2[0], "hooks") == "present" && field(st2[0], "log") == "2");
        CHECK(field(st2[0], "engine") == "\"Game \\\"2\\\"\\x0a\"");
        CHECK(field(en2[0], "presents") == "7" && field(en2[0], "presents_timed") == "7");
        CHECK(field(en2[0], "gaps") == "6" && field(en2[0], "gap_median_ms") != "na" && field(en2[0], "gap_p99_ms") != "na");
        CHECK(field(en2[0], "present_first_ms") != "na" && field(en2[0], "present_last_ms") != "na");
        CHECK(micros(en2[0], "present_first_ms") <= micros(en2[0], "present_last_ms"));
        CHECK(micros(en2[0], "gap_median_ms") <= micros(en2[0], "gap_p99_ms") &&
              micros(en2[0], "gap_p99_ms") <= micros(en2[0], "gap_max_ms") && micros(en2[0], "gap_max_ms") != UINT64_MAX);
        CHECK(field(en2[0], "not_ok") == "7");  // the fake driver's present answers VK_SUBOPTIMAL_KHR
        CHECK(field(en2[0], "not_ok_first") == "VK_SUBOPTIMAL_KHR,VK_SUBOPTIMAL_KHR,VK_SUBOPTIMAL_KHR");
        for (const char* k : kCounts) CHECK(num(en2[0], k) == 0);
        CHECK(field(en2[0], "swapchains") == "na");
    }

    // Gate on with routing (test driver): the layer's own objects and changes show up.
    gTest = "log=1, routing on";
    const std::string file3 = d + "/three.log";
    setLog("1", file3);
    gOpt = {};
    RouteRun rr;
    captureStderr([&] { rr = runRoute(8); }, d + "/three.err");
    CHECK(rr.info.routeState == 1);
    const std::string out3 = readFile(file3);
    auto st3 = o2gLines(out3, "start"), dv3 = o2gLines(out3, "device"), en3 = o2gLines(out3, "end");
    CHECK(st3.size() == 1 && dv3.size() == 1 && en3.size() == 1);
    if (st3.size() == 1 && dv3.size() == 1 && en3.size() == 1 && en2.size() == 1) {
        CHECK(field(st3[0], "gate") == "\"on\"" && field(st3[0], "hooks") == "full");
        CHECK(field(dv3[0], "ext_added") == "2" && field(dv3[0], "queues_added") == "1");
        CHECK(num(en3[0], "own_devices") == 1 && num(en3[0], "own_semaphores") > 0 && num(en3[0], "own_links") == 1);
        CHECK(num(en3[0], "own_pools") > 0 && num(en3[0], "own_cmdbufs") > 0 && num(en3[0], "own_images") == 3);
        CHECK(num(en3[0], "layer_objects") == num(en3[0], "own_devices") + num(en3[0], "own_semaphores") +
                                                  num(en3[0], "own_pools") + num(en3[0], "own_cmdbufs") +
                                                  num(en3[0], "own_images") + num(en3[0], "own_memory") +
                                                  num(en3[0], "own_links"));
        CHECK(num(en3[0], "ext_added") == 2 && num(en3[0], "queues_added") == 1);
        CHECK(num(en3[0], "swapchains") == 1 && num(en3[0], "presents") == 7 + 8);
        CHECK(num(en3[0], "presents_timed") == 7 + 8);
        CHECK(field(en3[0], "present_first_ms") != "na" && micros(en3[0], "gap_p99_ms") <= micros(en3[0], "gap_max_ms"));
        CHECK(num(en3[0], "not_forwarded") == 0);
    }

    // A game that exits without vkDestroyInstance: the end line comes when the
    // layer is unloaded at exit (a child process, so this one keeps its layer).
    gTest = "log=1, exit without destroy";
    const std::string file4 = d + "/four.log";
    setLog("1", file4);
    setEnv("1", nullptr);
    std::fflush(nullptr);
    pid_t child = fork();
    if (child == 0) {
        const int null = open("/dev/null", O_WRONLY);
        if (null >= 0) dup2(null, 2);
        gOpt = {};
        gOpt.leaveInstance = true;
        play(true, "Game", 3);
        std::exit(0);  // runs the library destructors, as a game's normal exit does
    }
    int status = 0;
    CHECK(child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status));  // (a leak checker may set the code)
    const std::string out4 = readFile(file4);
    auto en4 = o2gLines(out4, "end");
    CHECK(o2gLines(out4, "start").size() == 1 && o2gLines(out4, "device").size() == 1 && en4.size() == 1);
    if (en4.size() == 1) CHECK(field(en4[0], "reason") == "unload" && field(en4[0], "live_instances") == "1");

    setLog(nullptr, "");
    setEnv(nullptr, nullptr);
    gOpt = {};
    if (std::getenv("O2G_LOG_TEST_KEEP")) {  // for a look at the lines
        std::printf("log test files kept in %s\n", dir);
        return;
    }
    for (const char* f : {"off.log", "off.err", "one.log", "one.err", "two.log", "two.err", "three.log", "three.err",
                          "four.log"})
        unlink((d + "/" + f).c_str());
    rmdir(dir);
}

// Per frame: which GPU ran each of the frame's two batches (A, B) and whether its present
// crossed (a link copy-out after the frame's work and before its present), from the simulated
// GPUs' event list.
struct FrameOwner {
    int gpuA = -1, gpuB = -1;
    bool crossed = false;
};
std::vector<FrameOwner> frameOwners(const RouteRun& r, int frames) {
    std::map<int, std::deque<uint64_t>> runs;
    std::vector<uint64_t> presentAt, copyOut;
    for (const sim::Event& e : r.ev) {
        if (e.kind != sim::Event::Run) continue;
        if (e.tag >= 0) runs[e.tag].push_back(e.time);
        if (e.queue == fake::kPresentQueue) presentAt.push_back(e.time);
        if (e.queue == 10 && r.copyOutCbs.count(e.tag)) copyOut.push_back(e.time);
    }
    std::vector<FrameOwner> out(static_cast<size_t>(frames));
    std::vector<uint64_t> doneB(static_cast<size_t>(frames), 0);
    for (int f = 0; f < frames; ++f) {
        const int k = f % 3;
        for (int j = 0; j < 2; ++j) {
            int g = r.gameCb[k].size() > size_t(j) ? r.gameCb[k][j] : -1;
            int t = r.twinCb[k].size() > size_t(j) ? r.twinCb[k][j] : -1;
            auto& rg = runs[g];
            auto& rt = runs[t];
            bool twin = !rt.empty() && (rg.empty() || rt.front() < rg.front());
            auto& q = twin ? rt : rg;
            if (q.empty()) continue;  // stays -1: the batch never ran
            (j ? out[f].gpuB : out[f].gpuA) = twin ? 1 : 0;
            if (j) doneB[f] = q.front();
            q.pop_front();
        }
    }
    for (int f = 0; f < frames && size_t(f) < presentAt.size(); ++f) {
        const uint64_t after = std::max(doneB[f], f ? presentAt[f - 1] : 0);
        for (uint64_t t : copyOut) out[f].crossed |= t > after && t < presentAt[f];
    }
    return out;
}

size_t queueSubmits(const RouteRun& r, const char* prefix) {
    return size_t(std::count_if(r.submits.begin(), r.submits.end(),
                                [&](const std::string& l) { return l.rfind(prefix, 0) == 0; }));
}

// The frame owner through a whole run, and the device going GPU0-only part way: every frame's
// batches run on the frame's owner (frame N on GPU N % 2: the layer's RoutingTable, the core's
// FrameRouter with 1:1); exactly GPU1's frames cross; after a fall back to GPU0 only every later
// frame (odd ones too) runs and presents on GPU0, nothing more is submitted or made on GPU1 (not
// at a new swapchain either), the AFR rule's decisions go on being counted, and the game sees
// every submit and present succeed.
void testFrameOwners() {
    const int frames = 12;
    auto ownersAre = [&](const std::vector<FrameOwner>& o, const std::function<int(int)>& gpuOf,
                         const std::function<bool(int)>& crossedAt) {
        int bad = 0;
        for (int f = 0; f < frames && size_t(f) < o.size(); ++f)
            if (o[f].gpuA != gpuOf(f) || o[f].gpuB != gpuOf(f) || o[f].crossed != crossedAt(f)) {
                if (bad++ < 4)
                    std::fprintf(stderr, "  frame %d: A on GPU%d, B on GPU%d, crossed %d (expected GPU%d, %d)\n", f,
                                 o[f].gpuA, o[f].gpuB, int(o[f].crossed), gpuOf(f), int(crossedAt(f)));
            }
        CHECK(o.size() == size_t(frames) && bad == 0);
    };
    auto allSuccess = [](const RouteRun& r) {
        bool ok = r.presentResults.size() == size_t(frames) && r.submitErrors.empty();
        for (VkResult pr : r.presentResults) ok &= pr == VK_SUBOPTIMAL_KHR;  // the fake driver's own result
        return ok;
    };

    // GPU1's submits per GPU1 frame on its queue (Q10): A, B and the link's; the link's layout
    // set-up at swapchain creation goes first
    gTest = "frame owners: submits on GPU1 per GPU1 frame";
    gOpt = {};
    RouteRun base = runRoute(frames);
    checkClean(base);
    const size_t q10 = queueSubmits(base, "Q10 ");
    CHECK(q10 > 1 && (q10 - 1) % (frames / 2) == 0);
    const int perGpu1Frame = int((q10 - 1) / (frames / 2));
    CHECK(perGpu1Frame >= 3);  // A, B, at least one of the link's

    for (int submit2 = 0; submit2 < 2; ++submit2)
        for (unsigned seed = 1; seed <= 6; ++seed) {
            const std::string sd = ", seed " + std::to_string(seed) + (submit2 ? ", vkQueueSubmit2" : "");
            gTest = "frame owners: frame N on GPU N % 2, GPU1 frames cross" + sd;
            gOpt = {};
            gOpt.seed = seed;
            gOpt.submit2 = submit2;
            RouteRun r = runRoute(frames);
            checkClean(r);
            o2g::layer::RoutingTable rule(true);  // the layer's own rule, frame by frame
            std::vector<int> want;
            for (int f = 0; f < frames; ++f, rule.recordPresent()) want.push_back(int(rule.target()));
            for (int f = 0; f < frames; ++f) CHECK(want[f] == f % 2);
            ownersAre(frameOwners(r, frames), [&](int f) { return want[f]; }, [&](int f) { return want[f] == 1; });
            CHECK(r.info.frame == uint64_t(frames) && r.info.crossings == uint64_t(frames / 2));
            CHECK(allSuccess(r));

            // the link fails at the third GPU1 frame (frame 5): frames 1 and 3 crossed, frame 5 ran
            // on GPU1 and is shown as GPU0 has it, then GPU0 only for good
            gTest = "frame owners: the link fails at frame 5 -> GPU0 only from there" + sd;
            gOpt = {};
            gOpt.seed = seed;
            gOpt.submit2 = submit2;
            gOpt.failSubmitOnQueue = 10;
            gOpt.failSubmitSkip = 1 + 2 * perGpu1Frame + 2;  // set-up, frames 1 and 3, frame 5's A and B
            r = runRoute(frames);
            checkClean(r);
            CHECK(r.info.routeState == 2 && contains(r.info.routeNote, "the link failed"));
            CHECK(histIs(r.hist, 1, 1, 2, 1) && changeIs(r.hist, 0, 5, 1, 2));
            ownersAre(frameOwners(r, frames), [](int f) { return f <= 5 ? f % 2 : 0; },
                      [](int f) { return f == 1 || f == 3; });
            CHECK(r.info.crossings == 2 && r.info.crossSkipped == 1 && r.info.linkCopies == 2);
            CHECK(r.info.routedGpu1 == 6 && r.info.routedGpu0 == uint64_t(2 * frames - 6));
            // the AFR rule's decision is still made for every frame (and the transfer queue's)
            CHECK(r.info.submitsWouldGpu1 == base.info.submitsWouldGpu1);
            checkStrict(r, frames, 3, 2);
            CHECK(allSuccess(r));
            // presented from GPU0 only, on the game's queue and swapchain
            CHECK(countLines(r.v.driverLog, "QueuePresentKHR Q0 ") == size_t(frames) &&
                  countLines(r.v.driverLog, "QueuePresentKHR") == size_t(frames));
            // nothing on GPU1's queue after frame 5's failed link submit
            CHECK(queueSubmits(r, "Q10 ") == size_t(1 + 2 * perGpu1Frame + 2));
        }

    for (unsigned seed = 1; seed <= 4; ++seed) {
        const std::string sd = ", seed " + std::to_string(seed);
        // GPU0 only, then the game makes a swapchain of a new size: no new stand-ins, no new
        // link, no host memory import, nothing submitted on GPU1
        gTest = "frame owners: GPU0 only, then a new swapchain -> nothing made on GPU1" + sd;
        gOpt = {};
        gOpt.seed = seed;
        gOpt.failSubmitOnQueue = 10;
        gOpt.failSubmitSkip = 3;  // set-up; frame 1: A and B on GPU1, the link's first submit fails
        gOpt.recreateAt = 7;
        RouteRun r = runRoute(frames);
        checkClean(r);
        CHECK(r.recreations == 1 && r.info.routeState == 2 && changeIs(r.hist, 0, 1, 1, 2));
        ownersAre(frameOwners(r, frames), [](int f) { return f == 1 ? 1 : 0; }, [](int) { return false; });
        CHECK(countLines(r.v.driverLog, "CreateImage D1 640x360") == 3 && countLines(r.v.driverLog, "CreateImage D1") == 3);
        CHECK(countLines(r.v.driverLog, "CreateBuffer D1") == 1 &&
              countLines(r.v.driverLog, "AllocateMemory D1 type=2 host") == 1);
        CHECK(r.info.crossings == 0 && r.info.linkReuses == 0);
        CHECK(queueSubmits(r, "Q10 ") == 3);  // set-up, frame 1's A and B (the failed submit is not logged)
        CHECK(E.images.empty() && E.memory.empty() && E.buffers.empty());  // all gone after teardown
        checkStrict(r, frames, 1, 0);
        CHECK(allSuccess(r));

        // GPU0 only before any GPU1 frame ran (the twin's first submit fails): every frame on GPU0
        gTest = "frame owners: the twin's first submit fails -> every frame on GPU0" + sd;
        gOpt = {};
        gOpt.seed = seed;
        gOpt.failSubmitOnQueue = 10;
        gOpt.failSubmitSkip = 1;
        r = runRoute(frames);
        checkClean(r);
        CHECK(r.info.routeState == 2);
        ownersAre(frameOwners(r, frames), [](int) { return 0; }, [](int) { return false; });
        // the failed submit was replayed on GPU0's order queue: counted where its work went
        CHECK(r.info.routedGpu1 == 0 && r.info.routedGpu0 == uint64_t(2 * frames) && r.info.crossings == 0);
        CHECK(allSuccess(r));
    }

    // GPU0 only from the swapchain on (no stand-ins): every frame on GPU0, nothing crosses
    gTest = "frame owners: no stand-in images -> every frame on GPU0";
    gOpt = {};
    gOpt.failImageOnDevice = 1;
    RouteRun r = runRoute(frames);
    checkClean(r);
    CHECK(r.info.routeState == 2);
    ownersAre(frameOwners(r, frames), [](int) { return 0; }, [](int) { return false; });
    CHECK(queueSubmits(r, "Q10 ") == 0);
    CHECK(allSuccess(r));

    // routing off (no timeline semaphores): the game's submits as they are, every frame on GPU0
    gTest = "frame owners: routing off -> every frame on GPU0";
    gOpt = {};
    gOpt.timeline = false;
    r = runRoute(frames);
    checkClean(r);
    CHECK(r.info.routeState == 0 && r.info.crossings == 0 && r.info.routedGpu1 == 0);
    CHECK(queueSubmits(r, "Q10 ") == 0);
    CHECK(allSuccess(r));
    gOpt = {};
}

int main() {
    if (!L.open(O2G_LAYER_PATH)) {
        std::fprintf(stderr, "cannot open the layer: %s\n", dlerror());
        return 1;
    }
#ifdef O2G_STEPS_REAL_TWIN
    testRealTwinGate();
    std::printf("layer_steps_realtwin_test: %d checks, %d failed\n", gChecks, gFailed);
    return gFailed ? 1 : 0;
#endif
#ifdef O2G_STEPS_HOST_RELAY
    testHostRelay();
    std::printf("layer_steps_host_relay_test: %d checks, %d failed\n", gChecks, gFailed);
    return gFailed ? 1 : 0;
#endif
#ifdef O2G_STEPS_WIN32_HANDOFF
    testWin32Handoff();
    std::printf("layer_steps_win32_handoff_test: %d checks, %d failed\n", gChecks, gFailed);
    return gFailed ? 1 : 0;
#endif
    testLogLines();  // first: its counts are process-wide
    testPassThroughLog();
    testTwinCreated();
    testTwinNotCreated();
    testHideGpu1();
    testHideGpu1Counts();
    testLinkExtensions();
    testRouting();
    testPresentPath();
    testFrameOwners();
    testFailedGpu0Submit();
    testFormats();
    std::printf("layer_steps_test: %d checks, %d failed\n", gChecks, gFailed);
    return gFailed ? 1 : 0;
}
