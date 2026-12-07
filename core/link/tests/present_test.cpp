// Open2GPU core/link: present GPU1 frames on GPU0 through Presenter (L3c).
// SPDX-License-Identifier: MIT
//
//   o2g_link_test present-ext [--surface=headless|xcb] [--seconds=12] [--rate=82.5]
//       [--mode=fifo|mailbox|immediate] [--gpu0-load-ms=0] [--verify-every=16]
//       [--keepalive=none|own-compute] [--keepalive-us=2000] [--slots=3]
//   GPU1 writes a hash pattern per frame -> FrameLink -> GPU0 landing image ->
//   Presenter (GPU0 graphics family, queue 1) blits it into the swapchain and
//   presents. Optional GPU0 render load on queue 0 (burn shader). Every n-th
//   frame the swapchain image is read back and checked pixel by pixel.
//
// Surfaces (never a window on the desktop):
//   headless  VK_EXT_headless_surface: no window, no compositor.
//   xcb       an X11 window, ONLY inside a headless gamescope (refuses to run
//             unless GAMESCOPE_WAYLAND_DISPLAY is set, which gamescope sets
//             for its child): gamescope --backend headless -- o2g_link_test present-ext --surface=xcb
#include "link/keep_alive.h"
#include "link/present.h"
#include "raw_vk.h"

#ifdef O2G_HAVE_XCB
#include <xcb/xcb.h>
#include <vulkan/vulkan_xcb.h>
#endif

#include <cstdlib>
#include <memory>

using namespace o2gt;

static const uint32_t kPatternP[] = {
#include "pattern.comp.inc"
};
static const uint32_t kBurnP[] = {
#include "burn.comp.inc"
};

namespace {

struct ComputePipe {
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
};
ComputePipe makePipe(VkDevice d, const uint32_t* spv, size_t bytes, VkDescriptorType type, uint32_t push, uint32_t sets) {
    ComputePipe p;
    VkDescriptorSetLayoutBinding b{0, type, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1, &b};
    O2G_CHECK(vkCreateDescriptorSetLayout(d, &dci, nullptr, &p.dsl));
    VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, push};
    VkPipelineLayoutCreateInfo lci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &p.dsl, 1, &pr};
    O2G_CHECK(vkCreatePipelineLayout(d, &lci, nullptr, &p.layout));
    VkShaderModuleCreateInfo sci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, bytes, spv};
    VkShaderModule sm;
    O2G_CHECK(vkCreateShaderModule(d, &sci, nullptr, &sm));
    VkComputePipelineCreateInfo cci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main", nullptr};
    cci.layout = p.layout;
    O2G_CHECK(vkCreateComputePipelines(d, VK_NULL_HANDLE, 1, &cci, nullptr, &p.pipe));
    vkDestroyShaderModule(d, sm, nullptr);
    VkDescriptorPoolSize ps{type, sets};
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, sets, 1, &ps};
    O2G_CHECK(vkCreateDescriptorPool(d, &pci, nullptr, &p.pool));
    return p;
}
VkDescriptorSet allocSet(VkDevice d, ComputePipe& p) {
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, p.pool, 1, &p.dsl};
    VkDescriptorSet s;
    O2G_CHECK(vkAllocateDescriptorSets(d, &ai, &s));
    return s;
}
void destroyPipe(VkDevice d, ComputePipe& p) {
    vkDestroyDescriptorPool(d, p.pool, nullptr);
    vkDestroyPipeline(d, p.pipe, nullptr);
    vkDestroyPipelineLayout(d, p.layout, nullptr);
    vkDestroyDescriptorSetLayout(d, p.dsl, nullptr);
}

// expected texel of the pattern after the blit into a BGRA or RGBA swapchain
uint64_t checkPresented(const void* p, uint32_t w, uint32_t h, bool bgra, uint32_t frame) {
    uint64_t bad = 0;
    auto* px = static_cast<const uint32_t*>(p);
    for (uint64_t i = 0, n = uint64_t(w) * h; i < n; i++) {
        uint32_t hv = hashU(uint32_t(i % w) + uint32_t(i / w) * w + frame * 0x9E3779B9U);
        uint32_t want = !bgra ? hv : ((hv >> 16) & 0xff) | (hv & 0xff00) | ((hv & 0xff) << 16) | (hv & 0xff000000u);
        bad += px[i] != want;
    }
    return bad;
}

}  // namespace

int cmdPresentExt(const KV& kv) {
    const uint32_t W = uint32_t(num(kv, "w", 2560)), H = uint32_t(num(kv, "h", 1440));
    const VkFormat fmt = VK_FORMAT_R8G8B8A8_UNORM;
    const VkDeviceSize frameBytes = VkDeviceSize(W) * H * 4;
    const double seconds = std::min(150.0, num(kv, "seconds", 12));
    const double rate = num(kv, "rate", 82.5);
    RampSchedule rs = RampSchedule::from(kv, seconds, rate);
    const uint32_t slots = uint32_t(num(kv, "slots", 3));
    const int verifyEvery = int(num(kv, "verify-every", 16));
    const double loadMs = num(kv, "gpu0-load-ms", 0);
    const std::string surfKind = get(kv, "surface", "headless");
    const std::string modeS = get(kv, "mode", "fifo");
    const std::string ka = get(kv, "keepalive", "none");
    const VkPresentModeKHR mode = modeS == "mailbox" ? VK_PRESENT_MODE_MAILBOX_KHR
                                  : modeS == "immediate" ? VK_PRESENT_MODE_IMMEDIATE_KHR
                                                         : VK_PRESENT_MODE_FIFO_KHR;

    std::vector<const char*> iexts = {VK_KHR_SURFACE_EXTENSION_NAME};
    if (surfKind == "headless") {
        iexts.push_back(VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME);
    } else if (surfKind == "xcb") {
#ifdef O2G_HAVE_XCB
        const char* gs = getenv("GAMESCOPE_WAYLAND_DISPLAY");
        if (!gs || !*gs)
            throw std::runtime_error("--surface=xcb runs only inside a headless gamescope (GAMESCOPE_WAYLAND_DISPLAY not set); refusing to open a window on the desktop");
        iexts.push_back(VK_KHR_XCB_SURFACE_EXTENSION_NAME);
#else
        throw std::runtime_error("built without xcb");
#endif
    } else {
        throw std::invalid_argument("--surface must be headless or xcb");
    }
    RawInstance ri(iexts);

    // ---- surface (caller-owned, as in DXVK)
    VkSurfaceKHR surface = VK_NULL_HANDLE;
#ifdef O2G_HAVE_XCB
    xcb_connection_t* xc = nullptr;
    xcb_window_t xw = 0;
#endif
    if (surfKind == "headless") {
        auto create = reinterpret_cast<PFN_vkCreateHeadlessSurfaceEXT>(vkGetInstanceProcAddr(ri.inst, "vkCreateHeadlessSurfaceEXT"));
        if (!create) throw std::runtime_error("vkCreateHeadlessSurfaceEXT not available");
        VkHeadlessSurfaceCreateInfoEXT hi{VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT};
        O2G_CHECK(create(ri.inst, &hi, nullptr, &surface));
    }
#ifdef O2G_HAVE_XCB
    else {
        xc = xcb_connect(nullptr, nullptr);
        if (!xc || xcb_connection_has_error(xc)) throw std::runtime_error("xcb_connect failed");
        xcb_screen_t* scr = xcb_setup_roots_iterator(xcb_get_setup(xc)).data;
        xw = xcb_generate_id(xc);
        xcb_create_window(xc, XCB_COPY_FROM_PARENT, xw, scr->root, 0, 0, uint16_t(W), uint16_t(H), 0,
                          XCB_WINDOW_CLASS_INPUT_OUTPUT, scr->root_visual, 0, nullptr);
        xcb_map_window(xc, xw);
        xcb_flush(xc);
        auto create = reinterpret_cast<PFN_vkCreateXcbSurfaceKHR>(vkGetInstanceProcAddr(ri.inst, "vkCreateXcbSurfaceKHR"));
        VkXcbSurfaceCreateInfoKHR xi{VK_STRUCTURE_TYPE_XCB_SURFACE_CREATE_INFO_KHR, nullptr, 0, xc, xw};
        O2G_CHECK(create(ri.inst, &xi, nullptr, &surface));
    }
#endif

    RawDevice::Opt o0;
    o0.extraExts = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    o0.gfxQueues = 2;
    RawDevice g0(ri.gpus[0], "gpu0", o0), g1(ri.gpus[1], "gpu1", {});
    if (!g0.gfx2) throw std::runtime_error("gpu0: graphics family has only one queue");
    link::ExternalDevice e0 = g0.ext(ri.inst, true), e1 = g1.ext(ri.inst, true);

    link::FrameLinkConfig cfg;
    cfg.slotBytes = frameBytes;
    cfg.slots = slots;
    auto fl = std::make_unique<link::FrameLink>(e1, e0, cfg);
    std::unique_ptr<link::KeepAlive> keep;
    if (ka == "own-compute") {
        link::KeepAliveConfig kc;
        kc.periodUs = uint32_t(num(kv, "keepalive-us", 2000));
        keep = std::make_unique<link::KeepAlive>(e1, kc);
    }
    link::PresenterConfig pc;
    pc.surface = surface;
    pc.queue = g0.gfx2;  // graphics family, queue 1: never behind queue 0's rendering
    pc.family = g0.gfxFam;
    pc.mode = mode;
    pc.extent = {W, H};
    pc.allowReadback = verifyEvery > 0;
    auto pres = std::make_unique<link::Presenter>(e0, pc);

    link::LinkDevice l0(e0), l1(e1);
    std::vector<link::LinkImage> src(slots), dst(slots);
    for (uint32_t i = 0; i < slots; i++) {
        src[i] = link::createLinkImage(l1, {W, H}, fmt, VK_IMAGE_USAGE_STORAGE_BIT);
        dst[i] = link::createLinkImage(l0, {W, H}, fmt, VK_IMAGE_USAGE_SAMPLED_BIT);
    }
    // GPU1 pattern pipeline
    ComputePipe pat = makePipe(g1.dev, kPatternP, sizeof kPatternP, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 16, slots);
    std::vector<VkDescriptorSet> sets(slots);
    for (uint32_t i = 0; i < slots; i++) {
        sets[i] = allocSet(g1.dev, pat);
        VkDescriptorImageInfo ii{VK_NULL_HANDLE, src[i].view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets[i], 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ii, nullptr, nullptr};
        vkUpdateDescriptorSets(g1.dev, 1, &w, 0, nullptr);
    }
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    auto layoutOnce = [&](RawDevice& d, std::vector<link::LinkImage>& imgs, VkImageLayout to) {
        VkCommandBuffer cb = allocCb(d);
        vkBeginCommandBuffer(cb, &bi);
        for (auto& s : imgs) {
            VkImageMemoryBarrier2 ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
            ib.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            ib.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
            ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            ib.newLayout = to;
            ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            ib.image = s.image;
            ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            di.imageMemoryBarrierCount = 1;
            di.pImageMemoryBarriers = &ib;
            vkCmdPipelineBarrier2(cb, &di);
        }
        vkEndCommandBuffer(cb);
        submitWait(d, cb, nullptr);
        vkFreeCommandBuffers(d.dev, d.gfxPool, 1, &cb);
    };
    layoutOnce(g1, src, VK_IMAGE_LAYOUT_GENERAL);

    // GPU0 render load on queue 0 (stands in for GPU0's own frames)
    ComputePipe burn{};
    VkBuffer burnBuf = VK_NULL_HANDLE;
    VkDeviceMemory burnMem = VK_NULL_HANDLE;
    VkCommandBuffer burnCb = VK_NULL_HANDLE;
    uint32_t burnIters = 0;
    double burnMeasured = 0;
    if (loadMs > 0) {
        burn = makePipe(g0.dev, kBurnP, sizeof kBurnP, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4, 1);
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, 65536 * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE};
        O2G_CHECK(vkCreateBuffer(g0.dev, &bci, nullptr, &burnBuf));
        VkMemoryRequirements r;
        vkGetBufferMemoryRequirements(g0.dev, burnBuf, &r);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, r.size, g0.memType(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
        O2G_CHECK(vkAllocateMemory(g0.dev, &ai, nullptr, &burnMem));
        O2G_CHECK(vkBindBufferMemory(g0.dev, burnBuf, burnMem, 0));
        VkDescriptorSet bs = allocSet(g0.dev, burn);
        VkDescriptorBufferInfo dbi{burnBuf, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, bs, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &dbi, nullptr};
        vkUpdateDescriptorSets(g0.dev, 1, &w, 0, nullptr);
        burnCb = allocCb(g0);
        auto record = [&](uint32_t it) {
            O2G_CHECK(vkResetCommandBuffer(burnCb, 0));
            VkCommandBufferBeginInfo b2{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT};
            vkBeginCommandBuffer(burnCb, &b2);
            vkCmdBindPipeline(burnCb, VK_PIPELINE_BIND_POINT_COMPUTE, burn.pipe);
            vkCmdBindDescriptorSets(burnCb, VK_PIPELINE_BIND_POINT_COMPUTE, burn.layout, 0, 1, &bs, 0, nullptr);
            vkCmdPushConstants(burnCb, burn.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &it);
            vkCmdDispatch(burnCb, 4096, 1, 1);
            vkEndCommandBuffer(burnCb);
        };
        burnIters = 1024;
        for (int pass = 0; pass < 5; pass++) {
            record(burnIters);
            double best = 1e9;
            for (int k = 0; k < 3; k++) {
                int64_t t0 = core::monotonicNs();
                submitWait(g0, burnCb, nullptr);
                best = std::min(best, (core::monotonicNs() - t0) / 1e6);
            }
            burnMeasured = best;
            double sc = loadMs / std::max(best, 0.01);
            if (sc > 0.9 && sc < 1.1) break;
            burnIters = uint32_t(std::clamp(burnIters * sc, 16.0, 4e6));
        }
    }

    VkSemaphore renderTl = timelineSem(g1);
    VkSemaphore presentTl = timelineSem(g0);  // value n+1: frame n's landing image was blitted
    std::vector<VkCommandBuffer> rcb(slots);
    for (auto& c : rcb) c = allocCb(g1);
    std::vector<uint64_t> ticketOf, presentId;
    std::vector<int64_t> landed;
    std::vector<double> acqMs, presMs, blitMs, landToBlit, interval;
    uint64_t verified = 0, badFrames = 0, badPx = 0, n = 0, notShown = 0;
    std::map<int, int> results;
    std::string err;
    int64_t lastPresentRet = 0;
    const bool bgra = pres->format() == VK_FORMAT_B8G8R8A8_UNORM || pres->format() == VK_FORMAT_B8G8R8A8_SRGB;
    const bool canVerify = pres->format() == VK_FORMAT_B8G8R8A8_UNORM || pres->format() == VK_FORMAT_R8G8B8A8_UNORM;
    rs.quietPause();  // nothing new on the GPUs right after setup
    rs.start();
    const int64_t t0 = rs.t0, tEnd = rs.end();
    int64_t tNext = t0;
    try {
        for (;; n++) {
            if (rate > 0) {
                sleepUntil(tNext);
                tNext = rs.next(tNext);
            }
            if (core::monotonicNs() >= tEnd) break;
            const uint32_t s = uint32_t(n % slots);
            VkCommandBuffer cb = rcb[s];
            O2G_CHECK(vkResetCommandBuffer(cb, 0));
            vkBeginCommandBuffer(cb, &bi);
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pat.pipe);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pat.layout, 0, 1, &sets[s], 0, nullptr);
            uint32_t pcv[4] = {uint32_t(n), W, H, 0u};
            vkCmdPushConstants(cb, pat.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, pcv);
            vkCmdDispatch(cb, (W + 15) / 16, (H + 15) / 16, 1);
            vkEndCommandBuffer(cb);
            VkSemaphoreSubmitInfo w{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, fl->srcTimeline(),
                                    n >= slots ? ticketOf[n - slots] : 0, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, 0};
            VkSemaphoreSubmitInfo sg{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, renderTl, n + 1, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0};
            VkCommandBufferSubmitInfo ci{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, cb, 0};
            VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
            si.waitSemaphoreInfoCount = n >= slots ? 1 : 0;
            si.pWaitSemaphoreInfos = &w;
            si.commandBufferInfoCount = 1;
            si.pCommandBufferInfos = &ci;
            si.signalSemaphoreInfoCount = 1;
            si.pSignalSemaphoreInfos = &sg;
            O2G_CHECK(vkQueueSubmit2(g1.gfx, 1, &si, VK_NULL_HANDLE));
            // landing image dst[s] is free once frame n-slots was blitted
            link::Ticket t = fl->send(src[s].image, VK_IMAGE_LAYOUT_GENERAL, renderTl, n + 1, dst[s].image,
                                      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, {W, H}, fmt, presentTl,
                                      n >= slots ? n - slots + 1 : 0);
            ticketOf.push_back(t.id);
            if (burnCb) {  // GPU0's "own frame" on the render queue
                VkCommandBufferSubmitInfo bci2{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, burnCb, 0};
                VkSubmitInfo2 bs{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
                bs.commandBufferInfoCount = 1;
                bs.pCommandBufferInfos = &bci2;
                O2G_CHECK(vkQueueSubmit2(g0.gfx, 1, &bs, VK_NULL_HANDLE));
            }
            const bool rb = canVerify && verifyEvery > 0 && n % uint64_t(verifyEvery) == 0;
            link::PresentInfo pi = pres->present(dst[s].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, {W, H}, t.dstTimeline,
                                                 t.dstValue, presentTl, n + 1, rb);
            const int64_t now = core::monotonicNs();
            presentId.push_back(pi.id);
            results[int(pi.result)]++;
            if (pi.result != VK_SUCCESS && pi.result != VK_SUBOPTIMAL_KHR) notShown++;
            if (rs.timed(now)) {  // full-rate window only
                acqMs.push_back(pi.cpuAcquireNs / 1e6);
                presMs.push_back(pi.cpuPresentNs / 1e6);
                if (lastPresentRet && rs.timed(lastPresentRet)) interval.push_back((now - lastPresentRet) / 1e6);
            }
            lastPresentRet = now;
            if (rb) {
                uint64_t bad = checkPresented(pres->readbackData(), pres->extent().width, pres->extent().height, bgra, uint32_t(n));
                verified++;
                if (bad) { badFrames++; badPx += bad; }
            }
        }
        fl->waitIdle();
        pres->waitIdle();
    } catch (const std::exception& e) {
        err = e.what();
    }
    // per-frame GPU times: landed (FrameLink dstEnd) -> blit start / blit duration
    for (size_t i = 0; i < presentId.size(); i++) {
        link::Timing lt;
        link::BlitTiming bt;
        if (!fl->timing(ticketOf[i], lt) || !pres->blitTiming(presentId[i], bt)) continue;
        if (!rs.timed(lt.submitted)) continue;
        blitMs.push_back((bt.end - bt.begin) / 1e6);
        landToBlit.push_back((bt.begin - lt.dstEnd) / 1e6);
    }
    const std::string presDesc = pres->describe();
    const uint32_t recreations = pres->recreations();
    rs.quietPause();  // and nothing torn down right after the ramp-down
    const uint64_t kaSubmits = keep ? keep->submits() : 0;
    const std::string linkDesc = fl->describe();
    // link stack down in the library's order (link drained, presenter, link, quiet, KeepAlive last)
    link::ShutdownConfig sdc;
    sdc.quietMs = 1000;
    const link::ShutdownReport td =
        link::shutdownLinkStack(fl.get(), keep.get(), sdc, [&] { return pres->shutdown(sdc.drainTimeoutNs); });
    const bool pass = err.empty() && notShown == 0 && (!canVerify || (verified && !badFrames));
    std::string res;
    for (auto& [k, v] : results) res += (res.empty() ? "" : ", ") + std::string("\"") + std::to_string(k) + "\": " + std::to_string(v);
    printf("{\n  \"test\": \"present-ext\", \"ok\": %s,%s\n", pass ? "true" : "false", err.empty() ? "" : (" \"error\": " + jsonStr(err) + ",").c_str());
    printf("  \"surface\": \"%s\", \"presenter\": %s, \"link\": %s,\n", surfKind.c_str(), jsonStr(presDesc).c_str(), jsonStr(linkDesc).c_str());
    printf("  \"config\": {\"w\": %u, \"h\": %u, \"rate\": %.2f, \"seconds\": %.1f, \"mode_asked\": \"%s\", \"gpu0_load_ms_target\": %.2f, \"gpu0_load_ms_measured\": %.3f, \"keepalive\": \"%s\", \"edges\": %s},\n",
           W, H, rate, seconds, modeS.c_str(), loadMs, burnMeasured, ka.c_str(), rs.json().c_str());
    printf("  \"frames\": %llu, \"present_results\": {%s}, \"not_shown\": %llu, \"swapchain_recreations\": %u,\n",
           (unsigned long long)n, res.c_str(), (unsigned long long)notShown, recreations);
    printf("  \"verify\": {\"swapchain_frames_checked\": %llu, \"bad_frames\": %llu, \"bad_pixels\": %llu, \"possible\": %s},\n",
           (unsigned long long)verified, (unsigned long long)badFrames, (unsigned long long)badPx, canVerify ? "true" : "false");
    printf("  \"landed_to_blit_start_ms\": %s,\n  \"blit_ms\": %s,\n  \"cpu_acquire_ms\": %s,\n  \"cpu_present_ms\": %s,\n  \"present_interval_ms\": %s,\n",
           sj(st(landToBlit)).c_str(), sj(st(blitMs)).c_str(), sj(st(acqMs)).c_str(), sj(st(presMs)).c_str(), sj(st(interval)).c_str());
    printf("  \"keepalive_submits\": %llu,\n  \"teardown\": %s\n}\n", (unsigned long long)kaSubmits, teardownJson(td).c_str());

    // teardown: presenter before the surface; link before the devices
    pres.reset();
    fl.reset();
    keep.reset();
    vkDeviceWaitIdle(g0.dev);
    vkDeviceWaitIdle(g1.dev);
    vkDestroySemaphore(g1.dev, renderTl, nullptr);
    vkDestroySemaphore(g0.dev, presentTl, nullptr);
    for (uint32_t i = 0; i < slots; i++) { link::destroy(l1, src[i]); link::destroy(l0, dst[i]); }
    destroyPipe(g1.dev, pat);
    if (burnCb) {
        destroyPipe(g0.dev, burn);
        vkDestroyBuffer(g0.dev, burnBuf, nullptr);
        vkFreeMemory(g0.dev, burnMem, nullptr);
    }
    vkDestroySurfaceKHR(ri.inst, surface, nullptr);
#ifdef O2G_HAVE_XCB
    if (xc) {
        xcb_destroy_window(xc, xw);
        xcb_disconnect(xc);
    }
#endif
    return pass ? 0 : 5;
}
