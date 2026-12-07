// Open2GPU core/link: FrameLink + KeepAlive on VkDevices that core did NOT
// create (the DXVK situation). SPDX-License-Identifier: MIT
//
//   o2g_link_test stream-ext [--seconds=12] [--rate=82.5] [--fmt=rgba8|rgba16f]
//       [--slots=3] [--verify-every=8] [--keepalive=none|own-compute|own-gfx]
//       [--keepalive-us=2000] [--sync=syncfd|cpu] [--queue-lock=0|1]
//     Own VkInstance + two plain vkCreateDevice() devices (no core::Device);
//     GPU1 writes a per-frame hash pattern, FrameLink carries it to GPU0,
//     GPU0 reads back and checks every pixel of every n-th frame.
//   o2g_link_test ext-check
//     Devices created WITHOUT one requirement each: FrameLink/KeepAlive must
//     fail with a clear message (no crash); a bare device must run KeepAlive.
//
// Output: one JSON object on stdout. Headless (no surface, no window).
#include "link/frame_link.h"
#include "link/gpu_monitor.h"
#include "link/keep_alive.h"
#include "link/link_device.h"
#include "vk/check.h"
#include "vk/clock.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace o2g;

static const uint32_t kPatternExt[] = {
#include "pattern.comp.inc"
};

#include "raw_vk.h"
using namespace o2gt;

// ------------------------------------------------------------ stream-ext --
int streamOn(RawInstance& ri, RawDevice& g0, RawDevice& g1, const KV& kv, StreamSummary* out) {
    const uint32_t W = uint32_t(num(kv, "w", 2560)), H = uint32_t(num(kv, "h", 1440));
    const bool fp16 = get(kv, "fmt", "rgba8") == "rgba16f";
    const VkFormat fmt = fp16 ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
    const VkDeviceSize frameBytes = VkDeviceSize(W) * H * (fp16 ? 8 : 4);
    const double seconds = std::min(150.0, num(kv, "seconds", 12));
    const double rate = num(kv, "rate", 82.5);
    const uint32_t slots = uint32_t(num(kv, "slots", 3));
    const int verifyEvery = int(num(kv, "verify-every", 8));
    const std::string ka = get(kv, "keepalive", "none");
    const double kaUs = num(kv, "keepalive-us", 2000);
    const bool qlock = num(kv, "queue-lock", 1) != 0;
    RampSchedule rs = RampSchedule::from(kv, seconds, rate);

    link::ExternalDevice e0 = g0.ext(ri.inst, qlock), e1 = g1.ext(ri.inst, qlock);

    link::FrameLinkConfig cfg;
    cfg.slotBytes = frameBytes;
    cfg.slots = slots;
    cfg.sync = get(kv, "sync", "syncfd") == "cpu" ? link::SyncMode::CpuWait : link::SyncMode::SyncFd;
    std::unique_ptr<link::FrameLink> fl = std::make_unique<link::FrameLink>(e1, e0, cfg);
    std::unique_ptr<link::KeepAlive> kaHelper;
    if (ka == "own-compute" || ka == "own-gfx") {
        link::KeepAliveConfig kc;
        kc.periodUs = uint32_t(kaUs);
        kc.where = link::KeepAliveConfig::Where::OwnDevice;
        kc.ownCompute = ka == "own-compute";
        kaHelper = std::make_unique<link::KeepAlive>(e1, kc);
    }

    // images through the link's own helper on the external devices
    link::LinkDevice l0(e0), l1(e1);
    std::vector<link::LinkImage> src(slots), dst(slots);
    for (uint32_t i = 0; i < slots; i++) {
        src[i] = link::createLinkImage(l1, {W, H}, fmt, VK_IMAGE_USAGE_STORAGE_BIT);
        dst[i] = link::createLinkImage(l0, {W, H}, fmt, VK_IMAGE_USAGE_SAMPLED_BIT);
    }

    // GPU1 "render": pattern compute shader into src[slot]
    VkDescriptorSetLayoutBinding b{0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1, &b};
    VkDescriptorSetLayout dsl;
    O2G_CHECK(vkCreateDescriptorSetLayout(g1.dev, &dci, nullptr, &dsl));
    VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    VkPipelineLayoutCreateInfo lci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &dsl, 1, &pr};
    VkPipelineLayout pl;
    O2G_CHECK(vkCreatePipelineLayout(g1.dev, &lci, nullptr, &pl));
    VkShaderModuleCreateInfo sci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, sizeof kPatternExt, kPatternExt};
    VkShaderModule sm;
    O2G_CHECK(vkCreateShaderModule(g1.dev, &sci, nullptr, &sm));
    VkComputePipelineCreateInfo cci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main", nullptr};
    cci.layout = pl;
    VkPipeline pipe;
    O2G_CHECK(vkCreateComputePipelines(g1.dev, VK_NULL_HANDLE, 1, &cci, nullptr, &pipe));
    vkDestroyShaderModule(g1.dev, sm, nullptr);
    VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, slots};
    VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, slots, 1, &ps};
    VkDescriptorPool dp;
    O2G_CHECK(vkCreateDescriptorPool(g1.dev, &dpci, nullptr, &dp));
    std::vector<VkDescriptorSet> sets(slots);
    for (uint32_t i = 0; i < slots; i++) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, dp, 1, &dsl};
        O2G_CHECK(vkAllocateDescriptorSets(g1.dev, &ai, &sets[i]));
        VkDescriptorImageInfo ii{VK_NULL_HANDLE, src[i].view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets[i], 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ii, nullptr, nullptr};
        vkUpdateDescriptorSets(g1.dev, 1, &w, 0, nullptr);
    }
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    {
        VkCommandBuffer cb = allocCb(g1);
        vkBeginCommandBuffer(cb, &bi);
        for (auto& s : src) {
            VkImageMemoryBarrier2 ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
            ib.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            ib.dstAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT;
            ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            ib.image = s.image;
            ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            di.imageMemoryBarrierCount = 1;
            di.pImageMemoryBarriers = &ib;
            vkCmdPipelineBarrier2(cb, &di);
        }
        vkEndCommandBuffer(cb);
        submitWait(g1, cb, nullptr);
        vkFreeCommandBuffers(g1.dev, g1.gfxPool, 1, &cb);
    }
    HostBuf readback = makeReadback(g0, frameBytes);
    VkCommandBuffer rb = allocCb(g0);
    VkSemaphore renderTl = timelineSem(g1);
    std::vector<VkCommandBuffer> rcb(slots);
    for (auto& c : rcb) c = allocCb(g1);

    std::vector<uint64_t> ticketOf;
    std::vector<int> genAt;
    LinkReader links;  // GPU1's link at submit, from the port above, at most one read a second
    std::vector<int64_t> tSub;
    std::vector<link::Timing> tim;
    size_t nextTimed = 0;
    auto drain = [&] {
        link::Timing t;
        while (nextTimed < ticketOf.size() && fl->timing(ticketOf[nextTimed], t)) {
            tim.push_back(t);
            nextTimed++;
        }
    };
    uint64_t verified = 0, badFrames = 0, badPx = 0, n = 0;
    std::string err;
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
            LinkState ls;
            links.read(g1.pci, ls);
            genAt.push_back(ls.curGen);
            tSub.push_back(core::monotonicNs());
            VkCommandBuffer cb = rcb[s];
            O2G_CHECK(vkResetCommandBuffer(cb, 0));
            vkBeginCommandBuffer(cb, &bi);
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &sets[s], 0, nullptr);
            uint32_t pc[4] = {uint32_t(n), W, H, fp16 ? 1u : 0u};
            vkCmdPushConstants(cb, pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, pc);
            vkCmdDispatch(cb, (W + 15) / 16, (H + 15) / 16, 1);
            vkEndCommandBuffer(cb);
            // src[s] may be rewritten once the link copied it out (srcTimeline >= its ticket)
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
            link::Ticket t = fl->send(src[s].image, VK_IMAGE_LAYOUT_GENERAL, renderTl, n + 1, dst[s].image,
                                      VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, {W, H}, fmt);
            ticketOf.push_back(t.id);
            drain();
            if (verifyEvery > 0 && n % uint64_t(verifyEvery) == 0) {
                VkSemaphoreSubmitInfo wd{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, t.dstTimeline, t.dstValue,
                                         VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, 0};
                O2G_CHECK(vkResetCommandBuffer(rb, 0));
                vkBeginCommandBuffer(rb, &bi);
                VkBufferImageCopy r{};
                r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                r.imageExtent = {W, H, 1};
                vkCmdCopyImageToBuffer(rb, dst[s].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buf, 1, &r);
                VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, nullptr, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                    VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT};
                VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                di.memoryBarrierCount = 1;
                di.pMemoryBarriers = &mb;
                vkCmdPipelineBarrier2(rb, &di);
                vkEndCommandBuffer(rb);
                submitWait(g0, rb, &wd);
                uint64_t bad = checkFrame(readback.map, W, H, fp16, uint32_t(n));
                verified++;
                if (bad) { badFrames++; badPx += bad; }
            }
        }
        fl->waitIdle();
        drain();
    } catch (const std::exception& e) {
        err = e.what();
    }
    rs.quietPause();  // and nothing torn down right after the ramp-down
    const uint64_t kaSubmits = kaHelper ? kaHelper->submits() : 0;
    const std::string kaDesc = kaHelper ? kaHelper->describe() : "none";
    const std::string linkDesc = fl->describe();
    // link stack down in the library's order (link, quiet, KeepAlive last)
    link::ShutdownConfig sdc;
    sdc.quietMs = 1000;
    const link::ShutdownReport td = link::shutdownLinkStack(fl.get(), kaHelper.get(), sdc);

    std::vector<double> co, cin, e2e;
    uint64_t counted = 0, lowGen = 0, slow = 0;
    int64_t firstEnd = 0, lastEnd = 0;
    for (size_t i = 0; i < tim.size(); i++) {
        const link::Timing& t = tim[i];
        if (!rs.timed(tSub[i])) continue;
        double c1v = (t.srcEnd - t.srcBegin) / 1e6;
        co.push_back(c1v);
        cin.push_back((t.dstEnd - t.dstBegin) / 1e6);
        e2e.push_back((t.dstEnd - t.srcBegin) / 1e6);
        if (genAt[i] && genAt[i] < 4) lowGen++;
        if (c1v > 1.5 * (frameBytes / 7.0e6)) slow++;
        if (!counted) firstEnd = t.dstEnd;
        lastEnd = t.dstEnd;
        counted++;
    }
    const double fps = counted > 1 ? (counted - 1) / ((lastEnd - firstEnd) / 1e9) : NAN;
    const bool pass = err.empty() && verified && !badFrames;
    if (out) *out = {pass, n, verified, badFrames, slow, lowGen};
    printf("{\n  \"test\": \"stream-ext\", \"ok\": %s,%s\n", pass ? "true" : "false", err.empty() ? "" : (" \"error\": " + jsonStr(err) + ",").c_str());
    printf("  \"devices\": \"two plain vkCreateDevice() devices + own VkInstance (no core::Device)\",\n");
    printf("  \"link\": %s,\n  \"keepalive\": %s,\n", jsonStr(linkDesc).c_str(), jsonStr(kaDesc).c_str());
    printf("  \"config\": {\"fmt\": \"%s\", \"w\": %u, \"h\": %u, \"rate\": %.2f, \"seconds\": %.1f, \"slots\": %u, \"queue_lock\": %s, \"keepalive_us\": %.0f, \"edges\": %s},\n",
           fp16 ? "rgba16f" : "rgba8", W, H, rate, seconds, slots, qlock ? "true" : "false", kaUs, rs.json().c_str());
    printf("  \"frames_sent\": %llu, \"frames_counted\": %llu, \"frames_per_s\": %.2f, \"gbs\": %.3f,\n", (unsigned long long)n,
           (unsigned long long)counted, fps, fps * frameBytes / 1e9);
    printf("  \"verify\": {\"frames_checked\": %llu, \"bad_frames\": %llu, \"bad_pixels\": %llu, \"pass\": %s},\n",
           (unsigned long long)verified, (unsigned long long)badFrames, (unsigned long long)badPx, verified && !badFrames ? "true" : "false");
    printf("  \"gpu1_copy_ms\": %s,\n  \"gpu0_copy_ms\": %s,\n  \"e2e_ms\": %s,\n", sj(st(co)).c_str(), sj(st(cin)).c_str(), sj(st(e2e)).c_str());
    printf("  \"frames_low_gen\": %llu, \"frames_slow_copy\": %llu, \"keepalive_submits\": %llu,\n", (unsigned long long)lowGen,
           (unsigned long long)slow, (unsigned long long)kaSubmits);
    printf("  \"link_vram_mib\": {\"gpu0\": %llu, \"gpu1\": %llu},\n  \"teardown\": %s\n}\n", (unsigned long long)(l0.deviceLocalAllocated() >> 20),
           (unsigned long long)(l1.deviceLocalAllocated() >> 20), teardownJson(td).c_str());

    fl.reset();
    kaHelper.reset();
    vkDeviceWaitIdle(g1.dev);
    vkDeviceWaitIdle(g0.dev);
    vkDestroySemaphore(g1.dev, renderTl, nullptr);
    for (uint32_t i = 0; i < slots; i++) { link::destroy(l1, src[i]); link::destroy(l0, dst[i]); }
    freeBuf(g0, readback);
    vkDestroyDescriptorPool(g1.dev, dp, nullptr);
    vkDestroyPipeline(g1.dev, pipe, nullptr);
    vkDestroyPipelineLayout(g1.dev, pl, nullptr);
    vkDestroyDescriptorSetLayout(g1.dev, dsl, nullptr);
    return pass ? 0 : 5;
}

int cmdStreamExt(const KV& kv) {
    RawInstance ri;
    RawDevice g0(ri.gpus[0], "gpu0", {}), g1(ri.gpus[1], "gpu1", {});
    return streamOn(ri, g0, g1, kv);
}

// ------------------------------------------------------------- ext-check --
int cmdExtCheck(const KV& kv) {
    RawInstance ri;
    struct Case {
        const char* name;
        RawDevice::Opt opt;
        bool keepAliveOnly;
        const char* expect;  // substring the error must contain; "" = must succeed; "!x" = must succeed and describe() contain x
    };
    const Case cases[] = {
        {"no_link_extensions", {false, true, true, true, false}, false, "extension VK_EXT_external_memory_host"},
        // optional sync_fd missing on one side: link must still work, in cpu-wait mode
        {"no_semaphore_fd_falls_back", {true, true, true, true, false}, false, "!cpu-wait"},
        {"no_timeline_semaphore", {true, false, true, true}, false, "feature timelineSemaphore"},
        {"no_synchronization2", {true, true, false, true}, false, "feature synchronization2"},
        {"no_transfer_queue_given", {true, true, true, false}, false, "transfer queue"},
        {"keepalive_on_bare_device", {false, false, false, false, false}, true, ""},
        {"all_requirements", {true, true, true, true}, false, ""},
    };
    bool allOk = true;
    printf("{\n  \"test\": \"ext-check\",\n  \"cases\": [\n");
    const double gapS = std::clamp(num(kv, "gap-s", 1), 0.0, 10.0);  // soft edges: pause between device create/destroy
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        const Case& c = cases[i];
        if (i && gapS > 0) std::this_thread::sleep_for(std::chrono::milliseconds(int64_t(gapS * 1000)));
        std::string msg;
        bool threw = false, ran = false;
        uint64_t kaSubmits = 0;
        try {
            RawDevice g0(ri.gpus[0], "gpu0", {}), g1(ri.gpus[1], "gpu1", c.opt);
            link::ExternalDevice e0 = g0.ext(ri.inst, false), e1 = g1.ext(ri.inst, false);
            if (c.keepAliveOnly) {
                link::KeepAliveConfig kc;
                kc.periodUs = 2000;
                link::KeepAlive k(e1, kc);
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                kaSubmits = k.submits();
                ran = kaSubmits > 0;
            } else {
                link::FrameLinkConfig cfg;
                cfg.slotBytes = 1 << 20;
                link::FrameLink fl(e1, e0, cfg);
                msg = fl.describe();
                ran = true;
            }
        } catch (const std::exception& e) {
            threw = true;
            msg = e.what();
        }
        bool want;
        if (c.expect[0] == '!') want = !threw && ran && msg.find(c.expect + 1) != std::string::npos;
        else if (*c.expect) want = threw && msg.find(c.expect) != std::string::npos;
        else want = !threw && ran;
        allOk &= want;
        printf("    {\"case\": \"%s\", \"threw\": %s, \"pass\": %s, \"message\": %s%s}%s\n", c.name, threw ? "true" : "false",
               want ? "true" : "false", jsonStr(msg).c_str(),
               c.keepAliveOnly ? (", \"keepalive_submits_100ms\": " + std::to_string(kaSubmits)).c_str() : "",
               i + 1 < sizeof cases / sizeof cases[0] ? "," : "");
    }
    printf("  ],\n  \"pass\": %s\n}\n", allOk ? "true" : "false");
    return allOk ? 0 : 5;
}
