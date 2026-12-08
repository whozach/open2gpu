// Open2GPU layer probe: the smallest Vulkan program that turns the layer's
// alternate-frame path on, for the first real-GPU run of the layer
// (bring-up stages S0-S3). SPDX-License-Identifier: MIT
//
//   o2g_layer_probe [--afr=off|pass|hooks --layer-dir=<manifest folder>] [--no-timeline]
//                   [--frames=600] [--ramp-s=2] [--ramp-fps=10] [--surface=xcb|headless]
//                   [--width=1280] [--height=720] [--pci=0000:01:00.0] [--check-every=30]
//                   [--out=<folder>] [--preflight] [--content] [--check-all] [--lookup=<vkCommand>]
//                   [--scene=clear|copy|upload|staged|split|buffer|buffer-readback] [--upload-every=6]
//
// Per frame: acquire, clear the swapchain image to a colour that encodes the
// frame number, submit (signalling a timeline semaphore unless --no-timeline),
// present. Every n-th even frame the same command buffer also copies a small
// square of the image to a host buffer, checked after the frame's fence
// (odd frames run on GPU1 under the layer's 1:1 rule, where only --content
// replays the frame, so they are checked only with --check-all; a read-back
// keeps its frame on GPU0, see the content slice's limits). Ramps of --ramp-s seconds at
// --ramp-fps before and after the main frames.
//
// --scene=copy clears an offscreen image (one per slot, device-local) and
// copies it into the swapchain image instead: the smallest frame whose
// content GPU1 cannot get without the layer's replay (docs/p5-gpu1-frame-
// content.md). --content asks the layer for that replay (test driver only);
// --check-all reads back odd frames too. --lookup asks the device for one
// command by name after vkCreateDevice (the JSON's lookupFound); a test aid.
//
// Scenes for the layer's per-frame rules (docs/p5-gpu1-frame-content.md):
// --scene=upload keeps one asset image (device-local). At frame 0 and every
// --upload-every frames, a submit of its own clears the asset to that frame's
// colour (a one-off upload); every frame copies the asset into the swapchain
// image, so frame f shows the colour of the last update. --scene=staged
// updates the asset from a host buffer (vkCmdCopyBufferToImage, which the
// layer does not record on GPU1). --scene=split is --scene=copy in two
// submits per frame: the clear of the offscreen image, then the copy (and
// the read-back, if any) with the frame's semaphores and fence. --scene=buffer
// keeps the asset in a device-local buffer B: each update fills buffer A with
// the colour (or, every second update, writes its first 64 KiB with
// vkCmdUpdateBuffer and fills the rest), copies A into B, and every frame
// copies B into the swapchain image (vkCmdCopyBufferToImage).
// --scene=buffer-readback also copies B into a host buffer in each update (a
// read-back, which the layer keeps on GPU0).
//
// Safety (decided before the Vulkan loader is loaded, see probe_logic.h):
// - the layer's variables are set by the probe for itself only, from --afr and
//   --layer-dir; inherited ones are refused, as is a parent with the layer loaded;
// - --surface=xcb only inside a headless gamescope;
// - a real driver only with O2G_PROBE_REAL=1 and O2G_PROBE_STOP_FILE naming a
//   GPU stop flag that does not exist; otherwise only the test driver.
// No NVML, no sysfs, no threads. Writes <out>/layer_probe.json (always, when
// the folder is writable) and <out>/layer_probe.csv (one row per frame).
// Exit codes: probe_logic.h (0 ok, 1 Vulkan error, 2 bad arguments, 3 device
// lost, 4 pixel check failed, 5 refused, 6 wrong GPU, 7 output failed,
// 8 stopped by SIGTERM/SIGINT).
#include "probe_logic.h"

#include "afr_layer.h"
#include "source_commit.h"

#include <vulkan/vulkan.h>
#ifdef O2G_HAVE_XCB
#include <xcb/xcb.h>
#include <vulkan/vulkan_xcb.h>
#endif

#include <dlfcn.h>
#include <signal.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <csignal>
#include <fstream>
#include <iterator>
#include <utility>
#include <sstream>

using namespace o2g::probe;

// The whole marker stays in the file (run-stage.sh reads the commit from it).
__attribute__((used)) const char kSourceCommitMarker[] = O2G_SOURCE_COMMIT_MARKER;

namespace {

volatile sig_atomic_t gStop = 0;
void onSignal(int) { gStop = 1; }

int64_t nowNs() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return int64_t(t.tv_sec) * 1000000000 + t.tv_nsec;
}

// Sleeps until `until` (monotonic ns) in short steps, so a signal stops it quickly.
void sleepUntil(int64_t until) {
    while (!gStop) {
        int64_t left = until - nowNs();
        if (left <= 0) return;
        int64_t step = std::min<int64_t>(left, 10'000'000);
        timespec ts{time_t(step / 1000000000), long(step % 1000000000)};
        nanosleep(&ts, nullptr);
    }
}

bool readFile(const std::string& p, std::string& out) {
    struct stat st;
    if (stat(p.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return false;
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

std::string mappedPath(const char* needle) {
    std::ifstream maps("/proc/self/maps");
    for (std::string l; std::getline(maps, l);)
        if (l.find(needle) != std::string::npos && l.find('/') != std::string::npos) return l.substr(l.find('/'));
    return "";
}

std::string pciString(const VkPhysicalDevicePCIBusInfoPropertiesEXT& p) {
    char b[32];
    std::snprintf(b, sizeof b, "%04x:%02x:%02x.%x", p.pciDomain, p.pciBus, p.pciDevice, p.pciFunction);
    return b;
}

// What the run found, for the JSON.
struct Report {
    int code = kOk;
    std::string reason;
    Safety safety;
    bool loaderLoaded = false, layerLoaded = false;
    bool lookupFound = false;  // --lookup
    std::string gpuName, gpuPci;
    uint32_t vendorID = 0, deviceID = 0, driverVersion = 0;
    std::vector<std::string> shownPci;
    uint32_t shown = 0;
    uint32_t scWidth = 0, scHeight = 0, scImages = 0, scFormat = 0, scUsage = 0, scPresentMode = 0;
    Schedule sched;
    int presented = 0, submitted = 0, extraSubmits = 0;  // extra: asset updates and split frames' first halves
    bool checksEnabled = false;
    int checksDone = 0, checksFailed = 0, firstFailFrame = -1;
    std::string firstFail;
    std::vector<int> failedFrames, verifiedFrames;
    int64_t startNs = 0, endNs = 0;
    std::string layerDump, layerDumpAfter;  // o2gAfrLayerDumpJson before vkDestroyDevice / after it
    std::vector<FrameRow> rows;
    // the first failure wins; later ones only add to the reason
    void fail(int c, const std::string& why) {
        if (code == kOk) {
            code = c;
            reason = why;
        } else if (reason.size() < 400) {
            reason += "; then: " + why;
        }
    }
};

std::string reportJson(const Args& a, const Report& r) {
    JsonObj args;
    args.num("frames", a.frames).real("rampS", a.rampS).real("rampFps", a.rampFps).str("afr", a.afr)
        .str("layerDir", a.layerDir).flag("timeline", a.timeline).str("surface", a.surface)
        .num("width", a.width).num("height", a.height).str("pci", a.pci).num("checkEvery", a.checkEvery)
        .flag("preflight", a.preflight).flag("content", a.content).str("scene", a.scene)
        .flag("checkAll", a.checkAll).str("lookup", a.lookup).num("uploadEvery", a.uploadEvery);
    JsonObj safety;
    safety.flag("ok", r.safety.ok).flag("fakeDriverOnly", r.safety.fake).str("refusal", r.safety.refusal)
        .raw("notes", jsonList(r.safety.notes));
    JsonObj gpu;
    gpu.str("name", r.gpuName).str("pci", r.gpuPci).num("vendorID", r.vendorID).num("deviceID", r.deviceID)
        .num("driverVersion", r.driverVersion).num("shown", r.shown).raw("shownPci", jsonList(r.shownPci));
    JsonObj sc;
    sc.num("width", r.scWidth).num("height", r.scHeight).num("images", r.scImages).num("format", r.scFormat)
        .num("usage", r.scUsage).num("presentMode", r.scPresentMode);
    JsonObj sched;
    sched.num("rampFrames", r.sched.rampFrames).num("mainFrames", r.sched.mainFrames).num("total", r.sched.total());
    JsonObj frames;
    frames.num("submitted", r.submitted).num("extraSubmits", r.extraSubmits).num("presented", r.presented);
    JsonObj checks;
    checks.flag("enabled", r.checksEnabled).num("done", r.checksDone).num("failed", r.checksFailed)
        .num("firstFailFrame", r.firstFailFrame).str("firstFail", r.firstFail);
    JsonObj timing;
    timing.num("startNs", r.startNs).num("endNs", r.endNs);
    JsonObj build;
    build.str("commit", o2g::sourceCommitOf(kSourceCommitMarker));
    JsonObj top;
    top.str("format", "o2g-layer-probe").num("version", 1).num("exitCode", r.code).str("exitName", exitName(r.code))
        .str("exitReason", r.reason).raw("args", args.done()).raw("safety", safety.done())
        .flag("loaderLoaded", r.loaderLoaded).flag("layerLoaded", r.layerLoaded).flag("lookupFound", r.lookupFound)
        .raw("gpu", gpu.done())
        .raw("swapchain", sc.done()).raw("schedule", sched.done()).raw("frames", frames.done())
        .raw("pixelChecks", checks.done()).raw("timing", timing.done())
        .raw("layer", r.layerDump.empty() ? "null" : r.layerDump)
        .raw("layerAfter", r.layerDumpAfter.empty() ? "null" : r.layerDumpAfter).raw("build", build.done());
    return top.done() + "\n";
}

bool writeOutputs(const Args& a, const Report& r) {
    const std::string base = a.out + "/layer_probe";
    std::string csv = kCsvHeader;
    for (const FrameRow& row : r.rows) csv += csvRow(row);
    bool ok = true;
    for (auto [path, body] : {std::pair<std::string, std::string>{base + ".json", reportJson(a, r)},
                              std::pair<std::string, std::string>{base + ".csv", csv}}) {
        const std::string tmp = path + ".tmp";
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f << body;
        f.close();
        ok = ok && f && std::rename(tmp.c_str(), path.c_str()) == 0;
        if (!f) std::remove(tmp.c_str());
    }
    return ok;
}

// ---- the Vulkan part ------------------------------------------------------------
struct Vk {
    void* lib = nullptr;
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    VkInstance inst = VK_NULL_HANDLE;
    VkPhysicalDevice pd = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    PFN_vkGetDeviceProcAddr gdpa = nullptr;
    template <class F>
    F i(const char* n) const { return reinterpret_cast<F>(gipa(inst, n)); }
    template <class F>
    F d(const char* n) const { return reinterpret_cast<F>(gdpa(dev, n)); }
};
#define IFN(name) auto name = vk.i<PFN_##name>(#name)
#define DFN(name) auto name = vk.d<PFN_##name>(#name)

// A call's result into the report: device lost has its own code.
bool okOr(Report& r, VkResult res, const char* what, bool& lost) {
    if (res == VK_SUCCESS) return true;
    if (res == VK_ERROR_DEVICE_LOST) {
        lost = true;
        r.fail(kDeviceLost, std::string(what) + ": VK_ERROR_DEVICE_LOST");
    } else {
        r.fail(kVulkanError, std::string(what) + ": VkResult " + std::to_string(res));
    }
    return false;
}

void run(const Args& a, Report& r) {
    Vk vk;
    bool lost = false;
    vk.lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!vk.lib) return r.fail(kVulkanError, std::string("no Vulkan loader: ") + dlerror());
    r.loaderLoaded = true;
    vk.gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(vk.lib, "vkGetInstanceProcAddr"));
    if (!vk.gipa) return r.fail(kVulkanError, "vkGetInstanceProcAddr missing");
    auto vkCreateInstance = vk.i<PFN_vkCreateInstance>("vkCreateInstance");

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "o2g-layer-probe";
    app.pEngineName = "o2g-layer-probe";
    app.apiVersion = VK_API_VERSION_1_3;
    std::vector<const char*> iext = {VK_KHR_SURFACE_EXTENSION_NAME};
#ifdef O2G_HAVE_XCB
    xcb_connection_t* xc = nullptr;
    xcb_window_t xw = 0;
#endif
    if (a.surface == "headless") {
        iext.push_back(VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME);
    } else {
#ifdef O2G_HAVE_XCB
        iext.push_back(VK_KHR_XCB_SURFACE_EXTENSION_NAME);
#else
        return r.fail(kVulkanError, "built without xcb: --surface=xcb not available");
#endif
    }
    VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = uint32_t(iext.size());
    ici.ppEnabledExtensionNames = iext.data();
    if (!okOr(r, vkCreateInstance(&ici, nullptr, &vk.inst), "vkCreateInstance", lost)) return;
    r.layerLoaded = !mappedPath("libVkLayer_open2gpu_afr").empty();
    PFN_o2gAfrLayerDumpJson dump = nullptr;
    PFN_o2gAfrLayerInstanceInfo instanceInfo = nullptr;
    if (r.layerLoaded)
        if (void* h = dlopen(mappedPath("libVkLayer_open2gpu_afr").c_str(), RTLD_NOW | RTLD_NOLOAD)) {
            dump = reinterpret_cast<PFN_o2gAfrLayerDumpJson>(dlsym(h, "o2gAfrLayerDumpJson"));
            instanceInfo = reinterpret_cast<PFN_o2gAfrLayerInstanceInfo>(dlsym(h, "o2gAfrLayerInstanceInfo"));
        }
    auto dumpNow = [&](void* inst, void* dev) {
        std::string s;
        if (!dump) return s;
        s.resize(dump(inst, dev, nullptr, 0));
        dump(inst, dev, s.data(), s.size() + 1);
        return s;
    };

    IFN(vkDestroyInstance);
    IFN(vkEnumeratePhysicalDevices);
    IFN(vkGetPhysicalDeviceProperties);
    IFN(vkGetPhysicalDeviceProperties2);
    IFN(vkEnumerateDeviceExtensionProperties);
    IFN(vkGetPhysicalDeviceQueueFamilyProperties);
    IFN(vkGetPhysicalDeviceFeatures2);
    IFN(vkGetPhysicalDeviceMemoryProperties);
    IFN(vkGetPhysicalDeviceSurfaceSupportKHR);
    IFN(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
    IFN(vkGetPhysicalDeviceSurfaceFormatsKHR);
    IFN(vkDestroySurfaceKHR);
    IFN(vkCreateDevice);
    IFN(vkGetDeviceProcAddr);
    vk.gdpa = vkGetDeviceProcAddr;
    auto finishInstance = [&]() {
        if (vk.surface) vkDestroySurfaceKHR(vk.inst, vk.surface, nullptr);
#ifdef O2G_HAVE_XCB
        if (xc) {
            xcb_destroy_window(xc, xw);
            xcb_disconnect(xc);
        }
#endif
        vkDestroyInstance(vk.inst, nullptr);
    };

    // ---- the GPU: only the test driver in fake mode; the one at --pci
    uint32_t n = 0;
    if (!okOr(r, vkEnumeratePhysicalDevices(vk.inst, &n, nullptr), "vkEnumeratePhysicalDevices", lost)) return finishInstance();
    std::vector<VkPhysicalDevice> pds(n);
    if (n && !okOr(r, vkEnumeratePhysicalDevices(vk.inst, &n, pds.data()), "vkEnumeratePhysicalDevices", lost))
        return finishInstance();
    r.shown = n;
    // --afr=hooks (stages S2, S3) puts a twin on the second GPU: refused, before
    // any device, when the layer lists fewer than two GPUs below it
    if (a.afr == "hooks") {
        O2gAfrInstanceInfo ii{};
        const bool answered = instanceInfo && instanceInfo(vk.inst, &ii) == 0;
        const std::string why = hooksGpuRefusal(answered, ii.enumerateCalls, ii.gpusBelow);
        if (!why.empty()) return r.fail(kRefused, why), finishInstance();
    }
    if (!n) return r.fail(kWrongGpu, "no GPU shown"), finishInstance();
    int pick = -1;
    std::string firstNoPci;
    for (uint32_t k = 0; k < n; ++k) {
        VkPhysicalDeviceProperties p{};
        vkGetPhysicalDeviceProperties(pds[k], &p);
        if (r.safety.fake && std::strcmp(p.deviceName, "o2g fake driver") != 0)
            return r.fail(kRefused, std::string("fake-driver mode, but the loader shows ") + p.deviceName), finishInstance();
        uint32_t ne = 0;
        vkEnumerateDeviceExtensionProperties(pds[k], nullptr, &ne, nullptr);
        std::vector<VkExtensionProperties> ep(ne);
        vkEnumerateDeviceExtensionProperties(pds[k], nullptr, &ne, ep.data());
        bool hasPci = std::any_of(ep.begin(), ep.end(), [](const VkExtensionProperties& e) {
            return !std::strcmp(e.extensionName, VK_EXT_PCI_BUS_INFO_EXTENSION_NAME);
        });
        std::string pci;
        if (hasPci) {
            VkPhysicalDevicePCIBusInfoPropertiesEXT bus{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PCI_BUS_INFO_PROPERTIES_EXT};
            VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &bus};
            vkGetPhysicalDeviceProperties2(pds[k], &p2);
            pci = pciString(bus);
        }
        r.shownPci.push_back(hasPci ? pci : "unknown");
        if (pick < 0 && (a.pci.empty() || (hasPci && pci == a.pci))) {
            pick = int(k);
            r.gpuName = p.deviceName;
            r.gpuPci = hasPci ? pci : "";
            r.vendorID = p.vendorID;
            r.deviceID = p.deviceID;
            r.driverVersion = p.driverVersion;
        }
    }
    if (pick < 0) {
        std::string seen;
        for (auto& s : r.shownPci) seen += (seen.empty() ? "" : ", ") + s;
        return r.fail(kWrongGpu, "GPU " + a.pci + " not shown (shown: " + seen + ")"), finishInstance();
    }
    vk.pd = pds[size_t(pick)];

    // ---- surface
    if (a.surface == "headless") {
        auto create = vk.i<PFN_vkCreateHeadlessSurfaceEXT>("vkCreateHeadlessSurfaceEXT");
        VkHeadlessSurfaceCreateInfoEXT hi{VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT};
        if (!create || !okOr(r, create(vk.inst, &hi, nullptr, &vk.surface), "vkCreateHeadlessSurfaceEXT", lost))
            return r.fail(kVulkanError, "no headless surface"), finishInstance();
    }
#ifdef O2G_HAVE_XCB
    else {
        xc = xcb_connect(nullptr, nullptr);
        if (!xc || xcb_connection_has_error(xc)) {
            if (xc) xcb_disconnect(xc);
            xc = nullptr;
            return r.fail(kVulkanError, "xcb_connect failed"), finishInstance();
        }
        xcb_screen_t* scr = xcb_setup_roots_iterator(xcb_get_setup(xc)).data;
        xw = xcb_generate_id(xc);
        xcb_create_window(xc, XCB_COPY_FROM_PARENT, xw, scr->root, 0, 0, uint16_t(a.width), uint16_t(a.height), 0,
                          XCB_WINDOW_CLASS_INPUT_OUTPUT, scr->root_visual, 0, nullptr);
        xcb_map_window(xc, xw);
        xcb_flush(xc);
        auto create = vk.i<PFN_vkCreateXcbSurfaceKHR>("vkCreateXcbSurfaceKHR");
        VkXcbSurfaceCreateInfoKHR xi{VK_STRUCTURE_TYPE_XCB_SURFACE_CREATE_INFO_KHR, nullptr, 0, xc, xw};
        if (!create || !okOr(r, create(vk.inst, &xi, nullptr, &vk.surface), "vkCreateXcbSurfaceKHR", lost))
            return finishInstance();
    }
#endif

    // ---- device: one queue of the first graphics family that can present (the layer adds its own)
    uint32_t nf = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(vk.pd, &nf, nullptr);
    std::vector<VkQueueFamilyProperties> fams(nf);
    vkGetPhysicalDeviceQueueFamilyProperties(vk.pd, &nf, fams.data());
    int family = -1;
    for (uint32_t f = 0; f < nf && family < 0; ++f) {
        VkBool32 present = VK_FALSE;
        if ((fams[f].queueFlags & VK_QUEUE_GRAPHICS_BIT) &&
            vkGetPhysicalDeviceSurfaceSupportKHR(vk.pd, f, vk.surface, &present) == VK_SUCCESS && present)
            family = int(f);
    }
    if (family < 0) return r.fail(kVulkanError, "no graphics queue family that can present"), finishInstance();
    if (a.timeline) {
        VkPhysicalDeviceTimelineSemaphoreFeatures tf{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
        VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &tf};
        vkGetPhysicalDeviceFeatures2(vk.pd, &f2);
        if (!tf.timelineSemaphore) return r.fail(kVulkanError, "timeline semaphores not supported"), finishInstance();
    }
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qci.queueFamilyIndex = uint32_t(family);
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    f12.timelineSemaphore = VK_TRUE;
    const char* dext[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    dci.pNext = a.timeline ? &f12 : nullptr;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = dext;
    if (!okOr(r, vkCreateDevice(vk.pd, &dci, nullptr, &vk.dev), "vkCreateDevice", lost)) return finishInstance();

    DFN(vkDestroyDevice);
    if (!a.lookup.empty()) r.lookupFound = vk.d<PFN_vkVoidFunction>(a.lookup.c_str()) != nullptr;
    DFN(vkGetDeviceQueue);
    DFN(vkDeviceWaitIdle);
    DFN(vkCreateSwapchainKHR);
    DFN(vkDestroySwapchainKHR);
    DFN(vkGetSwapchainImagesKHR);
    DFN(vkAcquireNextImageKHR);
    DFN(vkQueuePresentKHR);
    DFN(vkQueueSubmit);
    DFN(vkCreateSemaphore);
    DFN(vkDestroySemaphore);
    DFN(vkCreateFence);
    DFN(vkDestroyFence);
    DFN(vkWaitForFences);
    DFN(vkResetFences);
    DFN(vkCreateCommandPool);
    DFN(vkDestroyCommandPool);
    DFN(vkAllocateCommandBuffers);
    DFN(vkBeginCommandBuffer);
    DFN(vkEndCommandBuffer);
    DFN(vkResetCommandBuffer);
    DFN(vkCmdPipelineBarrier);
    DFN(vkCmdClearColorImage);
    DFN(vkCmdCopyImageToBuffer);
    DFN(vkCmdCopyImage);
    DFN(vkCmdCopyBufferToImage);
    DFN(vkCreateImage);
    DFN(vkDestroyImage);
    DFN(vkGetImageMemoryRequirements);
    DFN(vkBindImageMemory);
    DFN(vkCreateBuffer);
    DFN(vkDestroyBuffer);
    DFN(vkGetBufferMemoryRequirements);
    DFN(vkAllocateMemory);
    DFN(vkFreeMemory);
    DFN(vkBindBufferMemory);
    DFN(vkMapMemory);
    DFN(vkUnmapMemory);
    DFN(vkCmdCopyBuffer);
    DFN(vkCmdFillBuffer);
    DFN(vkCmdUpdateBuffer);
    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(vk.dev, uint32_t(family), 0, &queue);

    // everything below is destroyed in `teardown`, whatever happened
    VkSwapchainKHR sc = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkSemaphore timeline = VK_NULL_HANDLE;
    constexpr int kSlots = 3;
    VkCommandBuffer cbs[kSlots] = {};
    VkSemaphore acq[kSlots] = {};
    VkFence fences[kSlots] = {};
    VkBuffer rb[kSlots] = {};
    VkDeviceMemory rbMem[kSlots] = {};
    void* rbPtr[kSlots] = {};
    int pendingCheck[kSlots] = {-1, -1, -1};  // frame whose read-back waits in the slot
    VkImage off[kSlots] = {};  // --scene=copy, split: the offscreen image each slot clears
    VkDeviceMemory offMem[kSlots] = {};
    VkCommandBuffer cbs2[kSlots] = {};  // upload, staged: the asset's update; split: the frame's first half
    VkImage assetImg = VK_NULL_HANDLE;  // upload, staged: the asset
    VkDeviceMemory assetMem = VK_NULL_HANDLE;
    VkBuffer stage[kSlots] = {};        // staged: the host buffer an update copies from
    VkDeviceMemory stageMem[kSlots] = {};
    void* stagePtr[kSlots] = {};
    VkBuffer bufA = VK_NULL_HANDLE, bufB = VK_NULL_HANDLE, bufHost = VK_NULL_HANDLE;  // buffer scenes
    VkDeviceMemory bufAMem = VK_NULL_HANDLE, bufBMem = VK_NULL_HANDLE, bufHostMem = VK_NULL_HANDLE;
    std::vector<VkSemaphore> done;
    auto teardown = [&]() {
        if (!lost) {
            VkResult w = vkDeviceWaitIdle(vk.dev);
            if (w != VK_SUCCESS) okOr(r, w, "vkDeviceWaitIdle", lost);
        }
        r.layerDump = dumpNow(vk.inst, vk.dev);  // before anything of the device goes
        for (int s = 0; s < kSlots; ++s) {
            if (rbPtr[s]) vkUnmapMemory(vk.dev, rbMem[s]);
            if (rb[s]) vkDestroyBuffer(vk.dev, rb[s], nullptr);
            if (rbMem[s]) vkFreeMemory(vk.dev, rbMem[s], nullptr);
            if (fences[s]) vkDestroyFence(vk.dev, fences[s], nullptr);
            if (acq[s]) vkDestroySemaphore(vk.dev, acq[s], nullptr);
            if (off[s]) vkDestroyImage(vk.dev, off[s], nullptr);
            if (offMem[s]) vkFreeMemory(vk.dev, offMem[s], nullptr);
            if (stagePtr[s]) vkUnmapMemory(vk.dev, stageMem[s]);
            if (stage[s]) vkDestroyBuffer(vk.dev, stage[s], nullptr);
            if (stageMem[s]) vkFreeMemory(vk.dev, stageMem[s], nullptr);
        }
        for (VkBuffer b : {bufA, bufB, bufHost})
            if (b) vkDestroyBuffer(vk.dev, b, nullptr);
        for (VkDeviceMemory m : {bufAMem, bufBMem, bufHostMem})
            if (m) vkFreeMemory(vk.dev, m, nullptr);
        if (assetImg) vkDestroyImage(vk.dev, assetImg, nullptr);
        if (assetMem) vkFreeMemory(vk.dev, assetMem, nullptr);
        for (VkSemaphore s : done) vkDestroySemaphore(vk.dev, s, nullptr);
        if (timeline) vkDestroySemaphore(vk.dev, timeline, nullptr);
        if (pool) vkDestroyCommandPool(vk.dev, pool, nullptr);
        if (sc) vkDestroySwapchainKHR(vk.dev, sc, nullptr);
        vkDestroyDevice(vk.dev, nullptr);
        r.layerDumpAfter = dumpNow(vk.inst, nullptr);  // the device's teardown record
        finishInstance();
    };

    // ---- swapchain: a 4-byte unorm format, transfer destination (the clear), source if it can be read back
    VkSurfaceCapabilitiesKHR caps{};
    if (!okOr(r, vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk.pd, vk.surface, &caps), "surface capabilities", lost))
        return teardown();
    uint32_t nfmt = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(vk.pd, vk.surface, &nfmt, nullptr);
    std::vector<VkSurfaceFormatKHR> fmts(nfmt);
    if (nfmt) vkGetPhysicalDeviceSurfaceFormatsKHR(vk.pd, vk.surface, &nfmt, fmts.data());
    VkSurfaceFormatKHR fmt{VK_FORMAT_UNDEFINED, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    for (VkFormat want : {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM})
        for (auto& f : fmts)
            if (fmt.format == VK_FORMAT_UNDEFINED && f.format == want) fmt = f;
    if (fmt.format == VK_FORMAT_UNDEFINED) return r.fail(kVulkanError, "no B8G8R8A8/R8G8B8A8 unorm surface format"), teardown();
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
        return r.fail(kVulkanError, "the surface does not allow transfer destination (the clear)"), teardown();
    r.checksEnabled = a.checkEvery > 0 && (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkExtent2D ext = caps.currentExtent.width == 0xFFFFFFFFu ? VkExtent2D{a.width, a.height} : caps.currentExtent;
    VkSwapchainCreateInfoKHR sci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sci.surface = vk.surface;
    sci.minImageCount = std::max(caps.minImageCount, std::min(3u, caps.maxImageCount ? caps.maxImageCount : 3u));
    sci.imageFormat = fmt.format;
    sci.imageColorSpace = fmt.colorSpace;
    sci.imageExtent = ext;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
                     (r.checksEnabled ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
    sci.preTransform = caps.currentTransform;
    sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sci.presentMode = VK_PRESENT_MODE_FIFO_KHR;  // always supported
    sci.clipped = VK_TRUE;
    if (!okOr(r, vkCreateSwapchainKHR(vk.dev, &sci, nullptr, &sc), "vkCreateSwapchainKHR", lost)) return teardown();
    uint32_t ni = 0;
    vkGetSwapchainImagesKHR(vk.dev, sc, &ni, nullptr);
    std::vector<VkImage> images(ni);
    if (!okOr(r, vkGetSwapchainImagesKHR(vk.dev, sc, &ni, images.data()), "vkGetSwapchainImagesKHR", lost)) return teardown();
    r.scWidth = ext.width;
    r.scHeight = ext.height;
    r.scImages = ni;
    r.scFormat = uint32_t(fmt.format);
    r.scUsage = sci.imageUsage;
    r.scPresentMode = uint32_t(sci.presentMode);

    // ---- per slot: command buffer, acquire semaphore, fence, read-back buffer; per image: done semaphore
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pci.queueFamilyIndex = uint32_t(family);
    if (!okOr(r, vkCreateCommandPool(vk.dev, &pci, nullptr, &pool), "vkCreateCommandPool", lost)) return teardown();
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = kSlots;
    if (!okOr(r, vkAllocateCommandBuffers(vk.dev, &cai, cbs), "vkAllocateCommandBuffers", lost)) return teardown();
    const bool asset = hasAsset(a.scene), split = a.scene == "split", bufScene = isBufferScene(a.scene);
    if ((asset || split || bufScene) &&
        !okOr(r, vkAllocateCommandBuffers(vk.dev, &cai, cbs2), "vkAllocateCommandBuffers", lost))
        return teardown();
    VkSemaphoreCreateInfo bsci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    for (int s = 0; s < kSlots; ++s) {
        if (!okOr(r, vkCreateSemaphore(vk.dev, &bsci, nullptr, &acq[s]), "vkCreateSemaphore", lost) ||
            !okOr(r, vkCreateFence(vk.dev, &fci, nullptr, &fences[s]), "vkCreateFence", lost))
            return teardown();
    }
    done.resize(ni, VK_NULL_HANDLE);
    for (auto& s : done)
        if (!okOr(r, vkCreateSemaphore(vk.dev, &bsci, nullptr, &s), "vkCreateSemaphore", lost)) return teardown();
    if (a.timeline) {
        VkSemaphoreTypeCreateInfo tci{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr, VK_SEMAPHORE_TYPE_TIMELINE, 0};
        VkSemaphoreCreateInfo tsci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &tci};
        if (!okOr(r, vkCreateSemaphore(vk.dev, &tsci, nullptr, &timeline), "vkCreateSemaphore (timeline)", lost))
            return teardown();
    }
    // read-back: a square of up to 32x32 texels at the image's centre
    const uint32_t side = std::min({32u, ext.width, ext.height});
    const VkDeviceSize rbBytes = VkDeviceSize(side) * side * 4;
    if (r.checksEnabled) {
        VkPhysicalDeviceMemoryProperties mp{};
        vkGetPhysicalDeviceMemoryProperties(vk.pd, &mp);
        for (int s = 0; s < kSlots; ++s) {
            VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            bci.size = rbBytes;
            bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            if (!okOr(r, vkCreateBuffer(vk.dev, &bci, nullptr, &rb[s]), "vkCreateBuffer", lost)) return teardown();
            VkMemoryRequirements req{};
            vkGetBufferMemoryRequirements(vk.dev, rb[s], &req);
            const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            int type = -1;
            for (uint32_t t = 0; t < mp.memoryTypeCount && type < 0; ++t)
                if ((req.memoryTypeBits & (1u << t)) && (mp.memoryTypes[t].propertyFlags & want) == want) type = int(t);
            if (type < 0) return r.fail(kVulkanError, "no host-visible coherent memory for the read-back"), teardown();
            VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            mai.allocationSize = req.size;
            mai.memoryTypeIndex = uint32_t(type);
            if (!okOr(r, vkAllocateMemory(vk.dev, &mai, nullptr, &rbMem[s]), "vkAllocateMemory", lost) ||
                !okOr(r, vkBindBufferMemory(vk.dev, rb[s], rbMem[s], 0), "vkBindBufferMemory", lost) ||
                !okOr(r, vkMapMemory(vk.dev, rbMem[s], 0, VK_WHOLE_SIZE, 0, &rbPtr[s]), "vkMapMemory", lost))
                return teardown();
        }
    }
    // offscreen images and the asset: the swapchain's format and size, device-local memory
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(vk.pd, &mp);
    auto makeImage = [&](VkImage& img, VkDeviceMemory& mem) {
        VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = fmt.format;
        ici.extent = {ext.width, ext.height, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (!okOr(r, vkCreateImage(vk.dev, &ici, nullptr, &img), "vkCreateImage", lost)) return false;
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements(vk.dev, img, &req);
        int type = -1;
        for (uint32_t t = 0; t < mp.memoryTypeCount && type < 0; ++t)
            if ((req.memoryTypeBits & (1u << t)) && (mp.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
                type = int(t);
        for (uint32_t t = 0; t < mp.memoryTypeCount && type < 0; ++t)
            if (req.memoryTypeBits & (1u << t)) type = int(t);
        if (type < 0) return r.fail(kVulkanError, "no memory type for an offscreen image"), false;
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = uint32_t(type);
        return okOr(r, vkAllocateMemory(vk.dev, &mai, nullptr, &mem), "vkAllocateMemory", lost) &&
               okOr(r, vkBindImageMemory(vk.dev, img, mem, 0), "vkBindImageMemory", lost);
    };
    if (a.scene == "copy" || split)
        for (int s = 0; s < kSlots; ++s)
            if (!makeImage(off[s], offMem[s])) return teardown();
    if (asset && !makeImage(assetImg, assetMem)) return teardown();
    const VkDeviceSize imageBytes = VkDeviceSize(ext.width) * ext.height * 4;
    if (a.scene == "staged")  // host buffers, one per slot (an update's copy is done before the slot comes back)
        for (int s = 0; s < kSlots; ++s) {
            VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
            bci.size = imageBytes;
            bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
            if (!okOr(r, vkCreateBuffer(vk.dev, &bci, nullptr, &stage[s]), "vkCreateBuffer", lost)) return teardown();
            VkMemoryRequirements req{};
            vkGetBufferMemoryRequirements(vk.dev, stage[s], &req);
            const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            int type = -1;
            for (uint32_t t = 0; t < mp.memoryTypeCount && type < 0; ++t)
                if ((req.memoryTypeBits & (1u << t)) && (mp.memoryTypes[t].propertyFlags & want) == want) type = int(t);
            if (type < 0) return r.fail(kVulkanError, "no host-visible coherent memory for the asset's updates"), teardown();
            VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            mai.allocationSize = req.size;
            mai.memoryTypeIndex = uint32_t(type);
            if (!okOr(r, vkAllocateMemory(vk.dev, &mai, nullptr, &stageMem[s]), "vkAllocateMemory", lost) ||
                !okOr(r, vkBindBufferMemory(vk.dev, stage[s], stageMem[s], 0), "vkBindBufferMemory", lost) ||
                !okOr(r, vkMapMemory(vk.dev, stageMem[s], 0, VK_WHOLE_SIZE, 0, &stagePtr[s]), "vkMapMemory", lost))
                return teardown();
        }
    // buffer scenes: A and B device-local (the image's size), a small host buffer for the read-back
    auto makeBuffer = [&](VkBuffer& b, VkDeviceMemory& m, VkDeviceSize size, VkBufferUsageFlags usage, bool host) {
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = size;
        bci.usage = usage;
        if (!okOr(r, vkCreateBuffer(vk.dev, &bci, nullptr, &b), "vkCreateBuffer", lost)) return false;
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(vk.dev, b, &req);
        const VkMemoryPropertyFlags want = host ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
                                                : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        int type = -1;
        for (uint32_t t = 0; t < mp.memoryTypeCount && type < 0; ++t)
            if ((req.memoryTypeBits & (1u << t)) && (mp.memoryTypes[t].propertyFlags & want) == want) type = int(t);
        if (type < 0) return r.fail(kVulkanError, "no memory type for a scene buffer"), false;
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = uint32_t(type);
        return okOr(r, vkAllocateMemory(vk.dev, &mai, nullptr, &m), "vkAllocateMemory", lost) &&
               okOr(r, vkBindBufferMemory(vk.dev, b, m, 0), "vkBindBufferMemory", lost);
    };
    constexpr VkBufferUsageFlags kXfer = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (bufScene && (!makeBuffer(bufA, bufAMem, imageBytes, kXfer, false) ||
                     !makeBuffer(bufB, bufBMem, imageBytes, kXfer, false)))
        return teardown();
    if (a.scene == "buffer-readback" && !makeBuffer(bufHost, bufHostMem, 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true))
        return teardown();
    const bool bgra = fmt.format == VK_FORMAT_B8G8R8A8_UNORM;
    auto verify = [&](int slot) {
        int f = pendingCheck[slot];
        if (f < 0) return;
        pendingCheck[slot] = -1;
        uint8_t want[4];
        pixelBytes(colourOf(shownFrame(a.scene, uint64_t(f), a.uploadEvery)), bgra, want);
        const auto* px = static_cast<const uint8_t*>(rbPtr[slot]);
        r.checksDone++;
        r.verifiedFrames.push_back(f);
        for (VkDeviceSize i = 0; i < rbBytes; i += 4)
            if (std::memcmp(px + i, want, 4) != 0) {
                r.checksFailed++;
                r.failedFrames.push_back(f);
                if (r.firstFailFrame < 0) {
                    char b[160];
                    std::snprintf(b, sizeof b, "frame %d texel %llu: %02x%02x%02x%02x, expected %02x%02x%02x%02x", f,
                                  (unsigned long long)(i / 4), px[i], px[i + 1], px[i + 2], px[i + 3], want[0], want[1],
                                  want[2], want[3]);
                    r.firstFailFrame = f;
                    r.firstFail = b;
                }
                return;
            }
    };

    // ---- frames
    r.sched = schedule(a);
    const int total = r.sched.total();
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    auto barrier = [&](VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to, VkAccessFlags src,
                       VkAccessFlags dst, VkPipelineStageFlags s0, VkPipelineStageFlags s1) {
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcAccessMask = src;
        b.dstAccessMask = dst;
        b.oldLayout = from;
        b.newLayout = to;
        b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = img;
        b.subresourceRange = range;
        vkCmdPipelineBarrier(cb, s0, s1, 0, 0, nullptr, 0, nullptr, 1, &b);
    };
    constexpr uint64_t kWaitNs = 10'000'000'000ull;  // 10 s: a frame that takes longer is a hung GPU
    int64_t lastStart = 0;
    for (int f = 0; f < total; ++f) {
        if (gStop) break;
        const int phase = r.sched.phase(f);
        if (phase != 1 && lastStart) sleepUntil(lastStart + int64_t(1e9 / a.rampFps));
        if (gStop) break;
        lastStart = nowNs();
        const int slot = f % kSlots;
        VkResult w = vkWaitForFences(vk.dev, 1, &fences[slot], VK_TRUE, kWaitNs);
        if (w == VK_TIMEOUT) {
            r.fail(kVulkanError, "frame " + std::to_string(f) + ": the GPU did not finish an earlier frame in 10 s");
            lost = true;  // do not wait on it again
            break;
        }
        if (!okOr(r, w, "vkWaitForFences", lost)) break;
        if (rbPtr[slot]) verify(slot);
        if (!okOr(r, vkResetFences(vk.dev, 1, &fences[slot]), "vkResetFences", lost)) break;
        uint32_t idx = 0;
        VkResult ar = vkAcquireNextImageKHR(vk.dev, sc, kWaitNs, acq[slot], VK_NULL_HANDLE, &idx);
        if (ar != VK_SUBOPTIMAL_KHR && !okOr(r, ar, "vkAcquireNextImageKHR", lost)) break;
        FrameRow row;
        row.frame = f;
        row.phase = phase;
        row.acquireNs = nowNs();
        const bool check = r.checksEnabled && checkFrame(f, a.checkEvery, a.checkAll);
        VkCommandBuffer cb = cbs[slot];
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        auto clearTo = [&](VkCommandBuffer b, VkImage target, uint64_t frame) {
            barrier(b, target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            const Rgba8 c = colourOf(frame);
            VkClearColorValue cv{};
            cv.float32[0] = c.r / 255.0f;
            cv.float32[1] = c.g / 255.0f;
            cv.float32[2] = c.b / 255.0f;
            cv.float32[3] = 1.0f;
            vkCmdClearColorImage(b, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &range);
        };
        auto toSource = [&](VkCommandBuffer b, VkImage target) {
            barrier(b, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT);
        };
        // a submit of its own before the frame's: the asset's update, or a split frame's first half
        VkCommandBuffer first = VK_NULL_HANDLE;
        auto bufBarrier = [&](VkCommandBuffer b, VkBuffer buf, VkAccessFlags src, VkAccessFlags dst) {
            VkBufferMemoryBarrier bb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
            bb.srcAccessMask = src;
            bb.dstAccessMask = dst;
            bb.srcQueueFamilyIndex = bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            bb.buffer = buf;
            bb.size = VK_WHOLE_SIZE;
            vkCmdPipelineBarrier(b, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 1, &bb, 0,
                                 nullptr);
        };
        if (bufScene && f % a.uploadEvery == 0) {  // the buffer asset's update, in a submit of its own
            first = cbs2[slot];
            if (!okOr(r, vkResetCommandBuffer(first, 0), "vkResetCommandBuffer", lost) ||
                !okOr(r, vkBeginCommandBuffer(first, &bi), "vkBeginCommandBuffer", lost))
                break;
            uint8_t px[4];
            pixelBytes(colourOf(uint64_t(f)), bgra, px);
            uint32_t word;
            std::memcpy(&word, px, 4);
            constexpr VkDeviceSize kUpd = 65536;  // vkCmdUpdateBuffer's limit
            if ((f / a.uploadEvery) % 2 == 0 || imageBytes <= kUpd) {
                vkCmdFillBuffer(first, bufA, 0, VK_WHOLE_SIZE, word);
            } else {
                std::vector<uint32_t> words(kUpd / 4, word);
                vkCmdUpdateBuffer(first, bufA, 0, kUpd, words.data());
                vkCmdFillBuffer(first, bufA, kUpd, VK_WHOLE_SIZE, word);
            }
            bufBarrier(first, bufA, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
            VkBufferCopy bc{0, 0, imageBytes};
            vkCmdCopyBuffer(first, bufA, bufB, 1, &bc);
            bufBarrier(first, bufB, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
            if (bufHost) {  // a read-back of B's first texel
                VkBufferCopy rc{0, 0, 4};
                vkCmdCopyBuffer(first, bufB, bufHost, 1, &rc);
            }
            if (!okOr(r, vkEndCommandBuffer(first), "vkEndCommandBuffer", lost)) break;
            VkSubmitInfo fsi{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            fsi.commandBufferCount = 1;
            fsi.pCommandBuffers = &first;
            if (!okOr(r, vkQueueSubmit(queue, 1, &fsi, VK_NULL_HANDLE), "vkQueueSubmit", lost)) break;
            r.extraSubmits++;
        }
        if ((asset && f % a.uploadEvery == 0) || split) {
            first = cbs2[slot];
            if (!okOr(r, vkResetCommandBuffer(first, 0), "vkResetCommandBuffer", lost) ||
                !okOr(r, vkBeginCommandBuffer(first, &bi), "vkBeginCommandBuffer", lost))
                break;
            if (a.scene == "staged") {  // the CPU writes the colour, a copy takes it into the asset
                uint8_t px[4];
                pixelBytes(colourOf(uint64_t(f)), bgra, px);
                for (VkDeviceSize i = 0; i + 4 <= imageBytes; i += 4) std::memcpy(static_cast<uint8_t*>(stagePtr[slot]) + i, px, 4);
                barrier(first, assetImg, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                        VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
                VkBufferImageCopy reg{};
                reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                reg.imageExtent = {ext.width, ext.height, 1};
                vkCmdCopyBufferToImage(first, stage[slot], assetImg, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);
            } else {
                clearTo(first, split ? off[slot] : assetImg, uint64_t(f));
            }
            toSource(first, split ? off[slot] : assetImg);
            if (!okOr(r, vkEndCommandBuffer(first), "vkEndCommandBuffer", lost)) break;
            VkSubmitInfo fsi{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            fsi.commandBufferCount = 1;
            fsi.pCommandBuffers = &first;
            if (!okOr(r, vkQueueSubmit(queue, 1, &fsi, VK_NULL_HANDLE), "vkQueueSubmit", lost)) break;
            r.extraSubmits++;
        }
        if (!okOr(r, vkResetCommandBuffer(cb, 0), "vkResetCommandBuffer", lost) ||
            !okOr(r, vkBeginCommandBuffer(cb, &bi), "vkBeginCommandBuffer", lost))
            break;
        VkImage img = images[idx];
        if (a.scene == "clear") {
            clearTo(cb, img, uint64_t(f));
        } else if (bufScene) {  // buffer B -> the swapchain image
            barrier(cb, img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkBufferImageCopy reg{};
            reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            reg.imageExtent = {ext.width, ext.height, 1};
            vkCmdCopyBufferToImage(cb, bufB, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);
        } else {  // an offscreen image or the asset -> the swapchain image
            const VkImage src = asset ? assetImg : off[slot];
            if (a.scene == "copy") {
                clearTo(cb, src, uint64_t(f));
                toSource(cb, src);
            }
            barrier(cb, img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkImageCopy ic{};
            ic.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            ic.dstSubresource = ic.srcSubresource;
            ic.extent = {ext.width, ext.height, 1};
            vkCmdCopyImage(cb, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &ic);
        }
        VkImageLayout last = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        if (check) {
            barrier(cb, img, last, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            last = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            VkBufferImageCopy reg{};
            reg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            reg.imageOffset = {int32_t((ext.width - side) / 2), int32_t((ext.height - side) / 2), 0};
            reg.imageExtent = {side, side, 1};
            vkCmdCopyImageToBuffer(cb, img, last, rb[slot], 1, &reg);
        }
        barrier(cb, img, last, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                check ? VK_ACCESS_TRANSFER_READ_BIT : VK_ACCESS_TRANSFER_WRITE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
        if (!okOr(r, vkEndCommandBuffer(cb), "vkEndCommandBuffer", lost)) break;
        VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkSemaphore sig[2] = {done[idx], timeline};
        const uint64_t sigVals[2] = {0, uint64_t(f) + 1};
        VkTimelineSemaphoreSubmitInfo tsi{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
        tsi.signalSemaphoreValueCount = 2;
        tsi.pSignalSemaphoreValues = sigVals;
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.pNext = a.timeline ? &tsi : nullptr;
        si.waitSemaphoreCount = 1;
        si.pWaitSemaphores = &acq[slot];
        si.pWaitDstStageMask = &waitStage;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cb;
        si.signalSemaphoreCount = a.timeline ? 2 : 1;
        si.pSignalSemaphores = sig;
        if (!okOr(r, vkQueueSubmit(queue, 1, &si, fences[slot]), "vkQueueSubmit", lost)) break;
        r.submitted++;
        if (check) pendingCheck[slot] = f;
        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &done[idx];
        pi.swapchainCount = 1;
        pi.pSwapchains = &sc;
        pi.pImageIndices = &idx;
        VkResult pr = vkQueuePresentKHR(queue, &pi);
        row.presentNs = nowNs();
        row.presentResult = int(pr);
        r.rows.push_back(row);
        if (pr != VK_SUBOPTIMAL_KHR && !okOr(r, pr, "vkQueuePresentKHR", lost)) break;
        r.presented++;
    }
    // the read-backs still in flight
    if (!lost && r.code == kOk) {
        VkResult w = vkDeviceWaitIdle(vk.dev);
        if (okOr(r, w, "vkDeviceWaitIdle", lost))
            for (int s = 0; s < kSlots; ++s)
                if (rbPtr[s]) verify(s);
    }
    // per row: read back and checked (a check whose frame never finished is not), and whether it matched
    auto has = [](const std::vector<int>& v, int f) { return std::find(v.begin(), v.end(), f) != v.end(); };
    for (FrameRow& row : r.rows) {
        row.checked = has(r.verifiedFrames, row.frame);
        row.checkOk = row.checked && !has(r.failedFrames, row.frame);
    }
    if (gStop && r.code == kOk) r.fail(kStopped, "stopped by a signal after " + std::to_string(r.presented) + " frames");
    if (r.code == kOk && r.checksFailed) r.fail(kPixelFail, r.firstFail);
    teardown();
}

}  // namespace

int main(int argc, char** argv) {
    Args a;
    std::string err;
    if (!parseArgs(argc, argv, a, err)) {
        std::fprintf(stderr, "o2g_layer_probe: %s\n", err.c_str());
        return kBadArgs;
    }
    struct sigaction sa{};
    sa.sa_handler = onSignal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT, &sa, nullptr);

    Report r;
    r.startNs = nowNs();
    std::string parentMaps;
    const bool mapsRead = readFile("/proc/" + std::to_string(getppid()) + "/maps", parentMaps);
    r.safety = decide(
        a, [](const char* n) { return static_cast<const char*>(std::getenv(n)); },
        [](const std::string& p) {
            struct stat st;
            return lstat(p.c_str(), &st) == 0;
        },
        readFile, parentMaps, mapsRead);
    if (!r.safety.ok) {
        r.fail(kRefused, r.safety.refusal);
    } else if (!a.preflight) {
        // the layer's variables, for this process only (and no other implicit layer)
        if (a.afr != "off") {
            setenv("OPEN2GPU_AFR", "1", 1);
            setenv("VK_ADD_IMPLICIT_LAYER_PATH", a.layerDir.c_str(), 1);
        }
        if (a.afr == "hooks") setenv("OPEN2GPU_AFR_TEST_HOOKS", "1", 1);
        if (a.content) setenv("OPEN2GPU_AFR_CONTENT", "1", 1);
        setenv("VK_LOADER_LAYERS_DISABLE", "~implicit~", 1);
        setenv("VK_LOADER_LAYERS_ALLOW", "VK_LAYER_OPEN2GPU_afr", 1);
        run(a, r);
    }
    r.endNs = nowNs();
    const bool wrote = writeOutputs(a, r);
    std::printf("o2g_layer_probe: %s (%d)%s%s; %d of %d frames presented, %d/%d pixel checks failed%s\n",
                exitName(r.code), r.code, r.reason.empty() ? "" : ": ", r.reason.c_str(), r.presented,
                r.sched.total(), r.checksFailed, r.checksDone, wrote ? "" : "; OUTPUT NOT WRITTEN");
    if (!wrote && r.code == kOk) return kOutputFailed;
    return r.code;
}
