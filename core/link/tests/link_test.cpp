// Open2GPU core/link two-GPU test program (headless). SPDX-License-Identifier: MIT
//
//   o2g_link_test stream [--fmt=rgba8|rgba16f] [--sync=syncfd|cpu] [--seconds=4]
//       [--rate=82.5] [--slots=3] [--verify-every=8] [--render-ms=0]
//       [--keepalive=none|compute|pcie|gfx-shared|own-gfx|own-compute] [--keepalive-us=1000] [--csv=frames.csv]
//     GPU1 "renders" (pattern shader + optional calibrated ALU load) and sends
//     each frame to GPU0 through FrameLink; GPU0 reads back and checks pixels.
//   o2g_link_test stream-ext / ext-check   (tests/external_test.cpp: devices not made by core)
//   o2g_link_test paired ...   (see paired_alloc tests)
//
// Output: one JSON object on stdout.
#include "link/frame_link.h"
#include "link/keep_alive.h"
#include <memory>
#include "link/gpu_monitor.h"
#include "vk/check.h"
#include "vk/clock.h"
#include "vk/device.h"
#include "vk/instance.h"
#include "vk/resources.h"

#include <sys/mman.h>
#include <sys/resource.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace o2g;

static const uint32_t kPattern[] = {
#include "pattern.comp.inc"
};
static const uint32_t kBurn[] = {
#include "burn.comp.inc"
};

// ---------------------------------------------------------------- utils --
struct Args {
    std::map<std::string, std::string> kv;
    std::string get(const std::string& k, const std::string& d = "") const {
        auto it = kv.find(k);
        return it == kv.end() ? d : it->second;
    }
    double num(const std::string& k, double d) const {
        auto it = kv.find(k);
        return it == kv.end() ? d : atof(it->second.c_str());
    }
};

struct Stats {
    int n = 0;
    double p50 = NAN, p95 = NAN, p99 = NAN, max = NAN, mean = NAN;
};
static Stats stats(std::vector<double> v) {
    Stats s;
    s.n = int(v.size());
    if (v.empty()) return s;
    std::sort(v.begin(), v.end());
    auto pct = [&](double p) { return v[std::min(v.size() - 1, size_t(p * (v.size() - 1) + 0.5))]; };
    double sum = 0;
    for (double x : v) sum += x;
    s.mean = sum / v.size();
    s.p50 = pct(0.5); s.p95 = pct(0.95); s.p99 = pct(0.99); s.max = v.back();
    return s;
}
static std::string sj(const Stats& s) {
    char b[256];
    snprintf(b, sizeof b, "{\"n\": %d, \"mean\": %.3f, \"p50\": %.3f, \"p95\": %.3f, \"p99\": %.3f, \"max\": %.3f}", s.n,
             s.mean, s.p50, s.p95, s.p99, s.max);
    return b;
}
static double cpuSec() {
    rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    return ru.ru_utime.tv_sec + ru.ru_utime.tv_usec * 1e-6 + ru.ru_stime.tv_sec + ru.ru_stime.tv_usec * 1e-6;
}
static void sleepUntil(int64_t t) {
    for (;;) {
        int64_t d = t - core::monotonicNs();
        if (d <= 0) return;
        if (d > 300000) std::this_thread::sleep_for(std::chrono::nanoseconds(d - 200000));
        else std::this_thread::yield();
    }
}
static inline uint32_t hashU(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16;
    return x;
}
static uint16_t half8(uint32_t v) {
    if (!v) return 0;
    int e = 31 - __builtin_clz(v);
    return uint16_t(((e + 15) << 10) | ((v << (10 - e)) & 0x3ff));
}
static uint64_t checkFrame(const void* p, uint32_t w, uint32_t h, bool fp16, uint32_t frame) {
    uint64_t bad = 0;
    const uint32_t* p32 = (const uint32_t*)p;
    const uint16_t* p16 = (const uint16_t*)p;
    for (uint64_t i = 0, n = uint64_t(w) * h; i < n; i++) {
        uint32_t hv = hashU(uint32_t(i % w) + uint32_t(i / w) * w + frame * 0x9E3779B9U);
        bool ok = !fp16 ? p32[i] == hv
                        : (p16[4 * i] == half8(hv & 255) && p16[4 * i + 1] == half8((hv >> 8) & 255) &&
                           p16[4 * i + 2] == half8((hv >> 16) & 255) && p16[4 * i + 3] == half8(hv >> 24));
        bad += !ok;
    }
    return bad;
}

struct Pipe {
    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
};
static Pipe makePipe(core::Device& d, const uint32_t* spv, size_t bytes, VkDescriptorType type, uint32_t push, uint32_t sets) {
    Pipe p;
    VkDescriptorSetLayoutBinding b{0, type, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1, &b};
    O2G_CHECK(vkCreateDescriptorSetLayout(d.handle(), &dci, nullptr, &p.dsl));
    VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, push};
    VkPipelineLayoutCreateInfo lci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &p.dsl, 1, &pr};
    O2G_CHECK(vkCreatePipelineLayout(d.handle(), &lci, nullptr, &p.layout));
    VkShaderModule sm = core::createShaderModule(d, spv, bytes);
    VkComputePipelineCreateInfo cci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main", nullptr};
    cci.layout = p.layout;
    O2G_CHECK(vkCreateComputePipelines(d.handle(), VK_NULL_HANDLE, 1, &cci, nullptr, &p.pipe));
    vkDestroyShaderModule(d.handle(), sm, nullptr);
    VkDescriptorPoolSize ps{type, sets};
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, sets, 1, &ps};
    O2G_CHECK(vkCreateDescriptorPool(d.handle(), &pci, nullptr, &p.pool));
    return p;
}
static VkDescriptorSet allocSet(core::Device& d, Pipe& p) {
    VkDescriptorSet s;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, p.pool, 1, &p.dsl};
    O2G_CHECK(vkAllocateDescriptorSets(d.handle(), &ai, &s));
    return s;
}
static void destroyPipe(core::Device& d, Pipe& p) {
    vkDestroyDescriptorPool(d.handle(), p.pool, nullptr);
    vkDestroyPipeline(d.handle(), p.pipe, nullptr);
    vkDestroyPipelineLayout(d.handle(), p.layout, nullptr);
    vkDestroyDescriptorSetLayout(d.handle(), p.dsl, nullptr);
}

struct Rig {
    core::Instance inst{core::Instance::Options{}};
    std::unique_ptr<core::Device> d0, d1;
    explicit Rig(uint64_t capMiB) {
        core::Device::Options o;
        o.requiredExtensions = link::requiredDeviceExtensions();
        o.optionalExtensions = link::optionalDeviceExtensions();
        o.vramCapBytes = capMiB << 20;
        o.bufferDeviceAddress = true;
        d0 = std::make_unique<core::Device>(inst, inst.select("gpu0"), o);
        d1 = std::make_unique<core::Device>(inst, inst.select("gpu1"), o);
    }
};

// ---------------------------------------------------------------- stream --
static int cmdStream(const Args& a) {
    const uint32_t W = uint32_t(a.num("w", 2560)), H = uint32_t(a.num("h", 1440));
    const bool fp16 = a.get("fmt", "rgba8") == "rgba16f";
    const VkFormat fmt = fp16 ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
    const VkDeviceSize frameBytes = VkDeviceSize(W) * H * (fp16 ? 8 : 4);
    const double seconds = std::min(30.0, a.num("seconds", 4));
    const double rate = a.num("rate", 82.5);
    const uint32_t slots = uint32_t(a.num("slots", 3));
    const int verifyEvery = int(a.num("verify-every", 8));
    const double renderMs = a.num("render-ms", 0);
    const std::string ka = a.get("keepalive", "none");
    const double kaUs = a.num("keepalive-us", 1000);
    const double warm = a.num("warmup", 0.5);
    // soft load edges: quiet pause, ramp 10% -> 100%, measured window, ramp down, quiet pause
    const double rampS = std::clamp(a.num("ramp-s", 2), 0.0, 5.0), quietS = std::clamp(a.num("quiet-s", 1), 0.0, 10.0);

    Rig rig(1024);
    core::Device& g0 = *rig.d0;
    core::Device& g1 = *rig.d1;
    link::FrameLinkConfig cfg;
    cfg.slotBytes = frameBytes;
    cfg.slots = slots;
    cfg.sync = a.get("sync", "syncfd") == "cpu" ? link::SyncMode::CpuWait : link::SyncMode::SyncFd;
    link::FrameLink fl(g1, g0, cfg);

    // GPU1 resources: per-slot source images, pattern + burn pipelines
    Pipe pat = makePipe(g1, kPattern, sizeof kPattern, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 16, slots);
    Pipe burn = makePipe(g1, kBurn, sizeof kBurn, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4, 2);
    core::Buffer burnOut = core::createBuffer(g1, 65536 * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDescriptorSet burnSet = allocSet(g1, burn);
    {
        VkDescriptorBufferInfo bi{burnOut.buffer, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, burnSet, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi, nullptr};
        vkUpdateDescriptorSets(g1.handle(), 1, &w, 0, nullptr);
    }
    std::vector<link::LinkImage> src(slots), dst(slots);
    std::vector<VkDescriptorSet> sets(slots);
    for (uint32_t i = 0; i < slots; i++) {
        src[i] = link::createLinkImage(g1, {W, H}, fmt, VK_IMAGE_USAGE_STORAGE_BIT);
        dst[i] = link::createLinkImage(g0, {W, H}, fmt, VK_IMAGE_USAGE_SAMPLED_BIT);
        sets[i] = allocSet(g1, pat);
        VkDescriptorImageInfo ii{VK_NULL_HANDLE, src[i].view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets[i], 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ii, nullptr, nullptr};
        vkUpdateDescriptorSets(g1.handle(), 1, &w, 0, nullptr);
    }
    core::submitAndWait(g1, g1.graphics(), [&](VkCommandBuffer cb) {
        for (auto& s : src)
            core::imageBarrier(cb, s.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_NONE, 0,
                               VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_SHADER_WRITE_BIT);
    });
    core::Buffer readback = core::createBuffer(g0, frameBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                                               VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);

    // burn calibration: iterations for 'renderMs' per frame (one dispatch)
    uint32_t iters = 0;
    const uint32_t groups = 4096;
    auto recBurn = [&](VkCommandBuffer cb, uint32_t it, uint32_t g) {
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, burn.pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, burn.layout, 0, 1, &burnSet, 0, nullptr);
        vkCmdPushConstants(cb, burn.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &it);
        vkCmdDispatch(cb, g, 1, 1);
    };
    double measuredRender = 0;
    if (renderMs > 0) {
        iters = 1024;
        for (int pass = 0; pass < 4; pass++) {
            double best = 1e9;
            for (int k = 0; k < 3; k++) {
                int64_t t0 = core::monotonicNs();
                core::submitAndWait(g1, g1.graphics(), [&](VkCommandBuffer cb) { recBurn(cb, iters, groups); });
                best = std::min(best, (core::monotonicNs() - t0) / 1e6);
            }
            measuredRender = best;
            double sc = renderMs / std::max(best, 0.01);
            if (sc > 0.9 && sc < 1.1) break;
            iters = uint32_t(std::clamp(iters * sc, 16.0, 2e6));
        }
    }

    // keep-alive thread on GPU1's graphics queue (shared with the render submits)
    std::mutex gfxMu;
    std::atomic<bool> kaStop{false};
    std::atomic<uint64_t> kaCount{0};
    std::thread kaThread;
    core::Buffer kaHost, kaDev;
    // core/link KeepAlive helper: gfx-shared (GPU1 graphics queue + gfxMu), own-gfx, own-compute
    std::unique_ptr<link::KeepAlive> kaHelper;
    if (ka == "gfx-shared" || ka == "own-gfx" || ka == "own-compute") {
        link::KeepAliveConfig kc;
        kc.periodUs = uint32_t(kaUs);
        kc.where = ka == "gfx-shared" ? link::KeepAliveConfig::Where::SharedGraphicsQueue : link::KeepAliveConfig::Where::OwnDevice;
        kc.graphicsQueueLock = &gfxMu;
        kc.ownCompute = ka == "own-compute";
        kaHelper = std::make_unique<link::KeepAlive>(g1, kc);
        fprintf(stderr, "keep-alive: %s\n", kaHelper->describe().c_str());
    } else if (ka == "compute" || ka == "pcie") {
        kaHost = core::createBuffer(g1, 64 << 10, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        kaDev = core::createBuffer(g1, 64 << 10, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        kaThread = std::thread([&] {
            VkCommandPool pool;
            VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, g1.graphics().family};
            vkCreateCommandPool(g1.handle(), &pci, nullptr, &pool);
            VkCommandBuffer cb;
            VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
            vkAllocateCommandBuffers(g1.handle(), &ai, &cb);
            VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            vkBeginCommandBuffer(cb, &bi);
            if (ka == "compute") recBurn(cb, 64, 70);  // a few us of ALU on all SMs
            else { VkBufferCopy c{0, 0, 64 << 10}; vkCmdCopyBuffer(cb, kaHost.buffer, kaDev.buffer, 1, &c); }  // 64 KiB over PCIe
            vkEndCommandBuffer(cb);
            VkFence f;
            VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, VK_FENCE_CREATE_SIGNALED_BIT};
            vkCreateFence(g1.handle(), &fci, nullptr, &f);
            int64_t next = core::monotonicNs();
            while (!kaStop) {
                vkWaitForFences(g1.handle(), 1, &f, VK_TRUE, 1000000000ull);
                vkResetFences(g1.handle(), 1, &f);
                VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cb};
                {
                    std::lock_guard<std::mutex> lk(gfxMu);
                    vkQueueSubmit(g1.graphics().queue, 1, &si, f);
                }
                kaCount++;
                next += int64_t(kaUs * 1000);
                // plain timed sleep (no spinning): keep-alive timing need not be exact
                std::this_thread::sleep_for(std::chrono::nanoseconds(std::max<int64_t>(0, next - core::monotonicNs())));
            }
            vkWaitForFences(g1.handle(), 1, &f, VK_TRUE, 1000000000ull);
            vkDestroyFence(g1.handle(), f, nullptr);
            vkDestroyCommandPool(g1.handle(), pool, nullptr);
        });
    }

    o2g::GpuMonitor mon;
    // link state from the port above each GPU, no NVML (docs/link-aer-risks.md items 1 and 3)
    // (the defaults cannot be refused: no NVML to load, intervals within the limits)
    (void)mon.start({g0.gpu().pci.str(), g1.gpu().pci.str()}, o2g::MonitorOptions{});
    const std::string pci1 = g1.gpu().pci.str();
    o2g::LinkReader links;  // GPU1's link at submit: at most one read a second

    VkSemaphore renderTl = core::createTimelineSemaphore(g1);
    std::vector<VkCommandBuffer> rcb(slots);
    for (auto& c : rcb) c = core::allocateCommandBuffer(g1, g1.graphics());
    std::vector<uint64_t> ticketOf;  // frame -> link id
    std::vector<int> genAt;
    std::vector<int64_t> tSub;
    uint64_t verified = 0, badFrames = 0, badPx = 0;
    std::vector<link::Timing> tim;  // index = frame
    size_t nextTimed = 0;
    auto drainTimings = [&]() {
        link::Timing t;
        while (nextTimed < ticketOf.size() && fl.timing(ticketOf[nextTimed], t)) {
            tim.push_back(t);
            nextTimed++;
        }
    };

    if (quietS > 0) std::this_thread::sleep_for(std::chrono::milliseconds(int64_t(quietS * 1000)));
    const int64_t tR = core::monotonicNs();  // ramp-up starts
    const int64_t t0 = tR + int64_t(rampS * 1e9), tEnd = t0 + int64_t(seconds * 1e9);  // measured window
    const int64_t tStop = tEnd + int64_t(rampS * 1e9);
    auto factor = [&](int64_t t) {
        if (rampS <= 0) return 1.0;
        if (t < t0) return 0.1 + 0.9 * double(t - tR) / (rampS * 1e9);
        if (t < tEnd) return 1.0;
        return std::max(0.1, 0.1 + 0.9 * double(tStop - t) / (rampS * 1e9));
    };
    int64_t tNext = tR;
    const double c0 = cpuSec();
    uint64_t n = 0;
    std::string err;
    try {
        for (;; n++) {
            if (rate > 0) {
                sleepUntil(tNext);
                tNext += int64_t(1e9 / (rate * factor(tNext)));
            }
            if (core::monotonicNs() >= tStop) break;
            uint32_t s = uint32_t(n % slots);
            o2g::LinkState ls;
            links.read(pci1, ls);
            genAt.push_back(ls.curGen);
            tSub.push_back(core::monotonicNs());
            // render frame n into src[s]; must not overwrite what the link still copies
            VkCommandBuffer cb = rcb[s];
            O2G_CHECK(vkResetCommandBuffer(cb, 0));
            VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
            vkBeginCommandBuffer(cb, &bi);
            if (iters) recBurn(cb, iters, groups);
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pat.pipe);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pat.layout, 0, 1, &sets[s], 0, nullptr);
            uint32_t pc[4] = {uint32_t(n), W, H, fp16 ? 1u : 0u};
            vkCmdPushConstants(cb, pat.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, pc);
            vkCmdDispatch(cb, (W + 15) / 16, (H + 15) / 16, 1);
            vkEndCommandBuffer(cb);
            VkSemaphoreSubmitInfo w{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, fl.srcTimeline(),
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
            {
                std::lock_guard<std::mutex> lk(gfxMu);
                O2G_CHECK(vkQueueSubmit2(g1.graphics().queue, 1, &si, VK_NULL_HANDLE));
            }
            link::Ticket t = fl.send(src[s].image, VK_IMAGE_LAYOUT_GENERAL, renderTl, n + 1, dst[s].image,
                                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, {W, H}, fmt);
            ticketOf.push_back(t.id);
            drainTimings();
            if (verifyEvery > 0 && n % uint64_t(verifyEvery) == 0) {
                // readback on GPU0's graphics queue (never the link's queue)
                VkSemaphoreSubmitInfo wd{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, t.dstTimeline, t.dstValue,
                                         VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, 0};
                VkCommandBuffer rb = core::allocateCommandBuffer(g0, g0.graphics());
                vkBeginCommandBuffer(rb, &bi);
                VkBufferImageCopy r{};
                r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
                r.imageExtent = {W, H, 1};
                vkCmdCopyImageToBuffer(rb, dst[s].image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback.buffer, 1, &r);
                VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, nullptr, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                                    VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT};
                VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
                di.memoryBarrierCount = 1;
                di.pMemoryBarriers = &mb;
                vkCmdPipelineBarrier2(rb, &di);
                vkEndCommandBuffer(rb);
                VkCommandBufferSubmitInfo rci{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, rb, 0};
                VkSubmitInfo2 rsi{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
                rsi.waitSemaphoreInfoCount = 1;
                rsi.pWaitSemaphoreInfos = &wd;
                rsi.commandBufferInfoCount = 1;
                rsi.pCommandBufferInfos = &rci;
                VkFence f;
                VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
                vkCreateFence(g0.handle(), &fci, nullptr, &f);
                O2G_CHECK(vkQueueSubmit2(g0.graphics().queue, 1, &rsi, f));
                VkResult wr = vkWaitForFences(g0.handle(), 1, &f, VK_TRUE, 3000000000ull);
                vkDestroyFence(g0.handle(), f, nullptr);
                vkFreeCommandBuffers(g0.handle(), g0.graphics().pool, 1, &rb);
                if (wr != VK_SUCCESS) throw std::runtime_error("readback timeout");
                uint64_t bad = checkFrame(readback.mapped, W, H, fp16, uint32_t(n));
                verified++;
                if (bad) { badFrames++; badPx += bad; }
            }
        }
        fl.waitIdle();
        drainTimings();
    } catch (const std::exception& e) {
        err = e.what();
    }
    const int64_t tDone = core::monotonicNs();
    const double c1 = cpuSec();
    kaStop = true;
    if (kaThread.joinable()) kaThread.join();
    if (quietS > 0) std::this_thread::sleep_for(std::chrono::milliseconds(int64_t(quietS * 1000)));
    const uint64_t kaHelperSubmits = kaHelper ? kaHelper->submits() : 0;  // KeepAlive stops after the link (cleanup)
    mon.stop();

    // per-frame timing (frames after the warm-up)
    std::vector<double> co, cin, ho, e2e, lat, coAt[6];
    uint64_t counted = 0, lowGen = 0, slow = 0;
    FILE* csv = a.get("csv").empty() ? nullptr : fopen(a.get("csv").c_str(), "w");
    if (csv) fprintf(csv, "frame,submit_ns,gpu1_copy_ms,gpu0_copy_ms,handoff_ms,e2e_ms,gpu1_gen_at_submit\n");
    int64_t firstEnd = 0, lastEnd = 0;
    for (size_t i = 0; i < tim.size(); i++) {
        const link::Timing& t = tim[i];
        double c1v = (t.srcEnd - t.srcBegin) / 1e6, c0v = (t.dstEnd - t.dstBegin) / 1e6;
        double hov = (t.dstBegin - t.srcEnd) / 1e6, ev = (t.dstEnd - t.srcBegin) / 1e6;
        if (csv) fprintf(csv, "%zu,%lld,%.4f,%.4f,%.4f,%.4f,%d\n", i, (long long)tSub[i], c1v, c0v, hov, ev, genAt[i]);
        if (tSub[i] < t0 + int64_t((rampS > 0 ? 0 : warm) * 1e9) || tSub[i] >= tEnd) continue;  // measured window only
        co.push_back(c1v); cin.push_back(c0v); ho.push_back(hov); e2e.push_back(ev);
        lat.push_back((t.dstEnd - t.submitted) / 1e6);
        if (genAt[i] >= 0 && genAt[i] < 6) coAt[genAt[i]].push_back(c1v);
        if (genAt[i] && genAt[i] < 4) lowGen++;
        if (c1v > 1.5 * (frameBytes / 7.0e6)) slow++;  // > 1.5x the Gen4 x4 copy time
        if (!counted) firstEnd = t.dstEnd;
        lastEnd = t.dstEnd;
        counted++;
    }
    if (csv) fclose(csv);
    double span = (lastEnd - firstEnd) / 1e9;
    double fps = counted > 1 ? (counted - 1) / span : NAN;
    auto ss = mon.samples();
    auto avg = [&](int gpu, int what) {
        double sum = 0; int k = 0;
        for (auto& x : ss) {
            if (x.gpu != gpu || x.t_ns < t0 || x.t_ns > tEnd) continue;
            double v = what == 0 ? x.util : what == 1 ? x.powerW : what == 2 ? x.txKBs / 1000.0 : x.gen;
            if (v < 0) continue;
            sum += v; k++;
        }
        return k ? sum / k : NAN;
    };
    int genMin = 9;
    for (auto& x : ss) if (x.gpu == 1 && x.t_ns >= t0 && x.t_ns <= tEnd && x.gen) genMin = std::min(genMin, x.gen);
    printf("{\n");
    printf("  \"test\": \"stream\", \"ok\": %s,%s\n", err.empty() ? "true" : "false",
           err.empty() ? "" : (" \"error\": \"" + err + "\",").c_str());
    printf("  \"link\": \"%s\",\n", fl.describe().c_str());
    printf("  \"config\": {\"fmt\": \"%s\", \"w\": %u, \"h\": %u, \"rate\": %.2f, \"seconds\": %.1f, \"render_ms_target\": %.2f, \"render_ms_measured\": %.3f, \"keepalive\": \"%s\", \"keepalive_us\": %.0f, \"verify_every\": %d, \"ramp_s\": %.1f, \"quiet_s\": %.1f},\n",
           fp16 ? "rgba16f" : "rgba8", W, H, rate, seconds, renderMs, measuredRender, ka.c_str(), kaUs, verifyEvery, rampS, quietS);
    printf("  \"frames_sent\": %llu, \"frames_counted\": %llu, \"frames_per_s\": %.2f, \"gbs\": %.3f,\n",
           (unsigned long long)n, (unsigned long long)counted, fps, fps * frameBytes / 1e9);
    printf("  \"verify\": {\"frames_checked\": %llu, \"bad_frames\": %llu, \"bad_pixels\": %llu, \"pass\": %s},\n",
           (unsigned long long)verified, (unsigned long long)badFrames, (unsigned long long)badPx,
           verified && !badFrames ? "true" : "false");
    printf("  \"gpu1_copy_ms\": %s,\n  \"gpu0_copy_ms\": %s,\n  \"handoff_ms\": %s,\n  \"e2e_ms\": %s,\n  \"send_to_landed_ms\": %s,\n",
           sj(stats(co)).c_str(), sj(stats(cin)).c_str(), sj(stats(ho)).c_str(), sj(stats(e2e)).c_str(), sj(stats(lat)).c_str());
    printf("  \"gpu1_copy_ms_by_gen\": {");
    bool first = true;
    for (int g = 1; g < 6; g++) if (!coAt[g].empty()) { printf("%s\"gen%d\": %s", first ? "" : ", ", g, sj(stats(coAt[g])).c_str()); first = false; }
    printf("},\n");
    printf("  \"frames_low_gen\": %llu, \"frames_slow_copy\": %llu, \"gpu1_gen_min_sampled\": %d,\n",
           (unsigned long long)lowGen, (unsigned long long)slow, genMin == 9 ? 0 : genMin);
    printf("  \"gpu1\": {\"util_avg\": %.1f, \"power_avg_w\": %.1f, \"pcie_tx_avg_mbs\": %.0f}, \"gpu0\": {\"util_avg\": %.1f, \"power_avg_w\": %.1f},\n",
           avg(1, 0), avg(1, 1), avg(1, 2), avg(0, 0), avg(0, 1));
    printf("  \"keepalive_submits\": %llu, \"cpu_pct_one_core\": %.1f\n}\n", (unsigned long long)(kaCount.load() + kaHelperSubmits),
           (c1 - c0) / ((tDone - t0) / 1e9) * 100);

    // cleanup: link stack in the library's order (link, quiet, KeepAlive last)
    {
        link::ShutdownConfig sdc;
        sdc.quietMs = quietS > 0 ? uint32_t(quietS * 1000) : 0;
        const link::ShutdownReport td = link::shutdownLinkStack(&fl, kaHelper.get(), sdc);
        fprintf(stderr, "teardown: %s%s%s\n", td.clean ? "clean" : "NOT clean", td.detail.empty() ? "" : ": ", td.detail.c_str());
        kaHelper.reset();
    }
    vkDeviceWaitIdle(g1.handle());
    vkDeviceWaitIdle(g0.handle());
    vkDestroySemaphore(g1.handle(), renderTl, nullptr);
    for (uint32_t i = 0; i < slots; i++) { link::destroy(g1, src[i]); link::destroy(g0, dst[i]); }
    core::destroy(g0, readback);
    core::destroy(g1, burnOut);
    if (kaHost.buffer) core::destroy(g1, kaHost);
    if (kaDev.buffer) core::destroy(g1, kaDev);
    destroyPipe(g1, pat);
    destroyPipe(g1, burn);
    return err.empty() && verified && !badFrames ? 0 : 5;
}

// tests/paired_test.cpp
int cmdPaired(const std::map<std::string, std::string>& kv);
int cmdMemlock(const std::map<std::string, std::string>& kv);
// tests/external_test.cpp (devices not made by core::Device)
int cmdStreamExt(const std::map<std::string, std::string>& kv);
int cmdExtCheck(const std::map<std::string, std::string>& kv);
// tests/present_test.cpp (Presenter on GPU0, headless surface or inside headless gamescope)
int cmdPresentExt(const std::map<std::string, std::string>& kv);
// tests/soak_test.cpp (long run + leak check)
int cmdSoakExt(const std::map<std::string, std::string>& kv);

int main(int argc, char** argv) {
    if (argc < 2) { fprintf(stderr, "usage: o2g_link_test stream|stream-ext|ext-check|present-ext|soak-ext|paired|memlock [--k=v...]\n"); return 1; }
    Args a;
    for (int i = 2; i < argc; i++) {
        std::string s = argv[i];
        if (s.rfind("--", 0)) continue;
        s = s.substr(2);
        auto e = s.find('=');
        a.kv[e == std::string::npos ? s : s.substr(0, e)] = e == std::string::npos ? "1" : s.substr(e + 1);
    }
    std::string cmd = argv[1];
    try {
        if (cmd == "stream") return cmdStream(a);
        if (cmd == "paired") return cmdPaired(a.kv);
        if (cmd == "memlock") return cmdMemlock(a.kv);
        if (cmd == "stream-ext") return cmdStreamExt(a.kv);
        if (cmd == "ext-check") return cmdExtCheck(a.kv);
        if (cmd == "present-ext") return cmdPresentExt(a.kv);
        if (cmd == "soak-ext") return cmdSoakExt(a.kv);
    } catch (const std::exception& e) {
        printf("{\"ok\": false, \"error\": \"%s\"}\n", e.what());
        return 2;
    }
    return 1;
}
