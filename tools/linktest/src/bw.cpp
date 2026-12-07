// M3/M4: frame transfer GPU1 -> shared host memory -> GPU0, idle and under
// load. SPDX-License-Identifier: MIT
#include "common.h"

#include <dirent.h>
#include <sys/resource.h>

#include <atomic>
#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>

namespace lt {

using namespace o2g;

static const uint32_t kPatternSpv[] = {
#include "pattern.comp.inc"
};
static const uint32_t kBurnSpv[] = {
#include "burn.comp.inc"
};

static double cpuSeconds() {
    rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    return ru.ru_utime.tv_sec + ru.ru_utime.tv_usec * 1e-6 + ru.ru_stime.tv_sec + ru.ru_stime.tv_usec * 1e-6;
}

static void sleepUntil(int64_t t) {
    for (;;) {
        int64_t now = monoNs();
        if (now >= t) return;
        int64_t d = t - now;
        if (d > 300000) std::this_thread::sleep_for(std::chrono::nanoseconds(d - 200000));
        else std::this_thread::yield();
    }
}

// ---- load generator ------------------------------------------------------
struct Burn {
    Gpu* g = nullptr;
    ComputePipe p;
    Buffer out;
    VkDescriptorSet ds = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cb[2]{};
    VkFence f[2]{};
    uint32_t iters = 1024, groups = 4096;
    int perSubmit = 4;
    double dispatchMs = 0;
    std::atomic<bool> stop{false};
    std::thread th;
    std::mutex mu;
    std::vector<int64_t> doneAt;  // CPU time each submit was seen complete

    void record(VkCommandBuffer c, int n) {
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        vkBeginCommandBuffer(c, &bi);
        vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipe);
        vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, p.layout, 0, 1, &ds, 0, nullptr);
        vkCmdPushConstants(c, p.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &iters);
        for (int i = 0; i < n; i++) vkCmdDispatch(c, groups, 1, 1);
        vkEndCommandBuffer(c);
    }
    void init(Gpu& gpu, double targetMs) {
        g = &gpu;
        p = createComputePipe(gpu, kBurnSpv, sizeof kBurnSpv, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER}, 4, 1);
        out = createBuffer(gpu, 65536 * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, p.pool, 1, &p.dsl};
        O2G_VK(vkAllocateDescriptorSets(gpu.dev, &dai, &ds));
        VkDescriptorBufferInfo dbi{out.buf, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, ds, 0, 0, 1,
                               VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &dbi, nullptr};
        vkUpdateDescriptorSets(gpu.dev, 1, &w, 0, nullptr);
        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                                    VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, gpu.gfxFam};
        O2G_VK(vkCreateCommandPool(gpu.dev, &pci, nullptr, &pool));
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool,
                                        VK_COMMAND_BUFFER_LEVEL_PRIMARY, 2};
        O2G_VK(vkAllocateCommandBuffers(gpu.dev, &cai, cb));
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, VK_FENCE_CREATE_SIGNALED_BIT};
        for (auto& x : f) O2G_VK(vkCreateFence(gpu.dev, &fci, nullptr, &x));
        // calibrate one dispatch to ~targetMs (min of 3)
        for (int pass = 0; pass < 3; pass++) {
            double best = 1e9;
            for (int k = 0; k < 3; k++) {
                record(cb[0], 1);
                vkResetFences(gpu.dev, 1, &f[0]);
                VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cb[0]};
                int64_t t0 = monoNs();
                O2G_VK(vkQueueSubmit(gpu.gfxQ2, 1, &si, f[0]));
                O2G_VK(vkWaitForFences(gpu.dev, 1, &f[0], VK_TRUE, 5000000000ull));
                best = std::min(best, (monoNs() - t0) / 1e6);
            }
            dispatchMs = best;
            double scale = targetMs / std::max(best, 0.01);
            if (scale > 0.8 && scale < 1.25) break;
            iters = uint32_t(std::min(1e6, std::max(16.0, iters * scale)));
        }
        record(cb[0], perSubmit);
        record(cb[1], perSubmit);
    }
    void start() {
        stop = false;
        th = std::thread([this] {
            int k = 0;
            bool pending[2] = {false, false};
            while (!stop) {
                if (pending[k]) {
                    vkWaitForFences(g->dev, 1, &f[k], VK_TRUE, 5000000000ull);
                    std::lock_guard<std::mutex> lk(mu);
                    doneAt.push_back(monoNs());
                }
                vkResetFences(g->dev, 1, &f[k]);
                VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cb[k]};
                if (vkQueueSubmit(g->gfxQ2, 1, &si, f[k]) != VK_SUCCESS) break;
                pending[k] = true;
                k ^= 1;
            }
            for (int i = 0; i < 2; i++)
                if (pending[i]) vkWaitForFences(g->dev, 1, &f[i], VK_TRUE, 5000000000ull);
        });
    }
    void halt() {
        stop = true;
        if (th.joinable()) th.join();
    }
    // dispatches per second completed in [a, b)
    double rate(int64_t a, int64_t b) {
        std::lock_guard<std::mutex> lk(mu);
        int n = 0;
        for (auto t : doneAt) if (t >= a && t < b) n++;
        return n * perSubmit / ((b - a) / 1e9);
    }
    void destroy() {
        halt();
        if (!g) return;
        for (auto& x : f) if (x) vkDestroyFence(g->dev, x, nullptr);
        if (pool) vkDestroyCommandPool(g->dev, pool, nullptr);
        destroyBuffer(*g, out);
        destroyComputePipe(*g, p);
        g = nullptr;
    }
    ~Burn() { destroy(); }
};

static J linkSummary(const std::vector<GpuSample>& ss, int gpu, int64_t a, int64_t b) {
    int n = 0, gmin = 99, gmax = 0, wmin = 99, wmax = 0;
    double util = 0, tx = 0, rx = 0, pw = 0;
    int nu = 0, nt = 0, np = 0;
    for (auto& s : ss) {
        if (s.gpu != gpu || s.t_ns < a || s.t_ns >= b) continue;
        n++;
        if (s.gen) { gmin = std::min(gmin, s.gen); gmax = std::max(gmax, s.gen); }
        if (s.width) { wmin = std::min(wmin, s.width); wmax = std::max(wmax, s.width); }
        if (s.util >= 0) { util += s.util; nu++; }
        if (s.txKBs >= 0) { tx += s.txKBs; rx += s.rxKBs; nt++; }
        if (s.powerW >= 0) { pw += s.powerW; np++; }
    }
    J j = J::obj().set("samples", n);
    if (!n) return j;
    j.set("pcie_gen_min", gmin).set("pcie_gen_max", gmax).set("pcie_width_min", wmin).set("pcie_width_max", wmax);
    if (nu) j.set("util_avg", r3(util / nu, 1));
    if (nt) j.set("pcie_tx_avg_mbs", r3(tx / nt / 1000.0, 1)).set("pcie_rx_avg_mbs", r3(rx / nt / 1000.0, 1));
    if (np) j.set("power_avg_w", r3(pw / np, 1));
    return j;
}

int cmdBw(const Args& a) {
    J j = J::obj().set("test", "bw");
    const uint32_t W = uint32_t(a.num("w", 2560)), H = uint32_t(a.num("h", 1440));
    const bool fp16 = a.get("fmt", "rgba8") == "rgba16f";
    const VkFormat fmt = fp16 ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
    const uint32_t bpp = fp16 ? 8 : 4;
    const bool pipelined = a.get("mode", "pipelined") == "pipelined";
    const bool memcpyPath = a.get("path", "hostptr") == "memcpy";
    const double seconds = std::min(20.0, a.num("seconds", 4));
    const double rate = a.num("rate", 0);
    const uint32_t slots = pipelined ? uint32_t(std::max(2.0, std::min(8.0, a.num("slots", 3)))) : 1;
    const std::string load = a.get("load", "none");
    const int verifyEvery = int(a.num("verify-every", 32));
    const double warmup = a.num("warmup", 0.5);
    j.set("config", J::obj().set("width", W).set("height", H).set("format", fp16 ? "RGBA16F" : "RGBA8")
                        .set("mode", pipelined ? "pipelined" : "serial").set("path", memcpyPath ? "memcpy" : "hostptr")
                        .set("seconds", seconds).set("rate_target", rate).set("slots", slots).set("load", load)
                        .set("verify_every", verifyEvery));

    // GPU link state before any Vulkan device is opened (opening wakes the link)
    J pre = preVulkanLinks();
    Context ctx;
    std::string err;
    if (!createContext(ctx, a.get("gpu0"), a.get("gpu1"), err)) { j.set("ok", false).set("error", err); emit(a, j); return 2; }
    Gpu& S = ctx.gpus[1];  // source: renders + sends
    Gpu& D = ctx.gpus[0];  // destination: display GPU
    const VkDeviceSize frameBytes = VkDeviceSize(W) * H * bpp;
    const VkDeviceSize align = std::max<VkDeviceSize>(std::max(S.minHostAlign, D.minHostAlign), 4096);
    const VkDeviceSize stride = (frameBytes + align - 1) / align * align;
    const uint64_t needMiB = (slots * frameBytes + 64 * 1048576ull) >> 20;
    std::string msg;
    if (!checkVram(ctx, needMiB, needMiB, msg, a.flag("nvml-at-start"))) { j.set("ok", false).set("error", msg); emit(a, j); return 3; }
    j.set("frame_bytes", (long long)frameBytes);
    for (auto& kv : pre.o)
        if (kv.first == S.pci.str()) j.set("gpu1_link_before_vulkan", kv.second);
        else if (kv.first == D.pci.str()) j.set("gpu0_link_before_vulkan", kv.second);
    o2g::LinkState opened;
    readLink(S.pci.str(), opened);
    j.set("gpu1_link_after_device_open", "Gen" + std::to_string(opened.curGen) + " x" + std::to_string(opened.curWidth));

    // the sampler: link state from the port above each GPU once a second, no
    // NVML unless asked per GPU (docs/link-aer-risks.md items 1 and 3)
    const MonitorOptions monOpt = monitorOptions(a);
    GpuMonitor mon;
    std::string monErr;
    if (!mon.start({D.pci.str(), S.pci.str()}, monOpt, &monErr)) {
        j.set("ok", false).set("error", "GPU sampler: " + monErr);
        emit(a, j);
        return 2;
    }

    // ---- shared / staging host memory
    HostRegion hr;
    ImportedHost hS, hD;
    Buffer sBuf, dBuf;  // memcpy path
    VkBuffer srcHost = VK_NULL_HANDLE, dstHost = VK_NULL_HANDLE;
    if (!memcpyPath) {
        hr = allocHostRegion(slots * stride, align, false);
        if (!hr.ptr) throw std::runtime_error("mmap failed");
        hS = importHost(S, hr.ptr, hr.size, VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        hD = importHost(D, hr.ptr, hr.size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        if (!hS.ok() || !hD.ok()) {
            j.set("ok", false).set("error", std::string("host import failed: GPU1 ") + vkResultStr(hS.result) + ", GPU0 " + vkResultStr(hD.result));
            mon.stop();
            emit(a, j);
            return 4;
        }
        srcHost = hS.buf;
        dstHost = hD.buf;
        j.set("host_mem_flags", J::obj().set("gpu1", memFlagsStr(hS.flags)).set("gpu0", memFlagsStr(hD.flags)));
    } else {
        sBuf = createBuffer(S, slots * stride, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        dBuf = createBuffer(D, slots * stride, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        srcHost = sBuf.buf;
        dstHost = dBuf.buf;
        j.set("host_mem_flags", J::obj().set("gpu1", memFlagsStr(sBuf.flags)).set("gpu0", memFlagsStr(dBuf.flags)));
    }

    // ---- GPU1: frame images + pattern ("render") + copy-out
    ComputePipe pat = createComputePipe(S, kPatternSpv, sizeof kPatternSpv, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE}, 16, slots);
    std::vector<Image> srcImg(slots), dstImg(slots);
    std::vector<VkDescriptorSet> sets(slots);
    for (uint32_t s = 0; s < slots; s++) {
        srcImg[s] = createImage(S, W, H, fmt, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, {S.gfxFam, S.xferFam});
        VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pat.pool, 1, &pat.dsl};
        O2G_VK(vkAllocateDescriptorSets(S.dev, &dai, &sets[s]));
        VkDescriptorImageInfo dii{VK_NULL_HANDLE, srcImg[s].view, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, sets[s], 0, 0, 1,
                               VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &dii, nullptr, nullptr};
        vkUpdateDescriptorSets(S.dev, 1, &w, 0, nullptr);
        dstImg[s] = createImage(D, W, H, fmt, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, {D.xferFam});
    }
    auto toGeneral = [&](Gpu& g, VkQueue q, uint32_t fam, std::vector<Image>& imgs) {
        submitOnce(g, q, fam, [&](VkCommandBuffer cb) {
            for (auto& im : imgs) {
                VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
                b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
                b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
                b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                b.image = im.img;
                b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
                vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0,
                                     nullptr, 0, nullptr, 1, &b);
            }
        });
    };
    toGeneral(S, S.gfxQ, S.gfxFam, srcImg);
    toGeneral(D, D.xferQ, D.xferFam, dstImg);

    auto makePool = [](Gpu& g, uint32_t fam) {
        VkCommandPool p;
        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                                    VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, fam};
        O2G_VK(vkCreateCommandPool(g.dev, &pci, nullptr, &p));
        return p;
    };
    auto allocCbs = [](Gpu& g, VkCommandPool p, uint32_t n) {
        std::vector<VkCommandBuffer> v(n);
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, p,
                                        VK_COMMAND_BUFFER_LEVEL_PRIMARY, n};
        O2G_VK(vkAllocateCommandBuffers(g.dev, &cai, v.data()));
        return v;
    };
    VkCommandPool sGfxPool = makePool(S, S.gfxFam), sXferPool = makePool(S, S.xferFam), dXferPool = makePool(D, D.xferFam);
    auto stampCb = allocCbs(S, sGfxPool, slots), copy1Cb = allocCbs(S, sXferPool, slots), copy0Cb = allocCbs(D, dXferPool, slots);
    VkSemaphore T1g = createTimeline(S), T1x = createTimeline(S), T0 = createTimeline(D);
    auto makeQp = [&](Gpu& g) {
        VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0, VK_QUERY_TYPE_TIMESTAMP, 2 * slots};
        VkQueryPool p;
        O2G_VK(vkCreateQueryPool(g.dev, &q, nullptr, &p));
        vkResetQueryPool(g.dev, p, 0, 2 * slots);
        return p;
    };
    VkQueryPool qp1 = makeQp(S), qp0 = makeQp(D);
    Buffer readback = createBuffer(D, frameBytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                   VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    std::mutex dQueueMu;  // D.xferQ is used by two threads

    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {W, H, 1};
    auto beginCb = [](VkCommandBuffer cb) {
        vkResetCommandBuffer(cb, 0);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        vkBeginCommandBuffer(cb, &bi);
    };

    // submit "render" + copy-out of frame n on GPU1
    auto submitGpu1 = [&](uint64_t n) {
        uint32_t s = uint32_t(n % slots);
        vkResetQueryPool(S.dev, qp1, 2 * s, 2);
        vkResetQueryPool(D.dev, qp0, 2 * s, 2);
        VkCommandBuffer cb = stampCb[s];
        beginCb(cb);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pat.pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pat.layout, 0, 1, &sets[s], 0, nullptr);
        uint32_t pc[4] = {uint32_t(n), W, H, fp16 ? 1u : 0u};
        vkCmdPushConstants(cb, pat.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 16, pc);
        vkCmdDispatch(cb, (W + 15) / 16, (H + 15) / 16, 1);
        vkEndCommandBuffer(cb);
        uint64_t sig = n + 1;
        VkTimelineSemaphoreSubmitInfo ts{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, nullptr, 0, nullptr, 1, &sig};
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, &ts, 0, nullptr, nullptr, 1, &cb, 1, &T1g};
        O2G_VK(vkQueueSubmit(S.gfxQ, 1, &si, VK_NULL_HANDLE));

        VkCommandBuffer xc = copy1Cb[s];
        beginCb(xc);
        vkCmdWriteTimestamp(xc, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp1, 2 * s);
        VkBufferImageCopy r = region;
        r.bufferOffset = s * stride;
        vkCmdCopyImageToBuffer(xc, srcImg[s].img, VK_IMAGE_LAYOUT_GENERAL, srcHost, 1, &r);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(xc, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        vkCmdWriteTimestamp(xc, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp1, 2 * s + 1);
        vkEndCommandBuffer(xc);
        uint64_t wv = n + 1, sv = n + 1;
        VkPipelineStageFlags ws = VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkTimelineSemaphoreSubmitInfo ts2{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, nullptr, 1, &wv, 1, &sv};
        VkSubmitInfo si2{VK_STRUCTURE_TYPE_SUBMIT_INFO, &ts2, 1, &T1g, &ws, 1, &xc, 1, &T1x};
        O2G_VK(vkQueueSubmit(S.xferQ, 1, &si2, VK_NULL_HANDLE));
    };
    // copy-in of frame m on GPU0 (after CPU saw GPU1 finish)
    auto submitGpu0 = [&](uint64_t m) {
        uint32_t s = uint32_t(m % slots);
        if (memcpyPath) {
            invalidate(S, sBuf);
            memcpy((uint8_t*)dBuf.map + s * stride, (uint8_t*)sBuf.map + s * stride, size_t(frameBytes));
            flush(D, dBuf);
        }
        VkCommandBuffer cb = copy0Cb[s];
        beginCb(cb);
        vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp0, 2 * s);
        VkBufferImageCopy r = region;
        r.bufferOffset = s * stride;
        vkCmdCopyBufferToImage(cb, dstHost, dstImg[s].img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp0, 2 * s + 1);
        vkEndCommandBuffer(cb);
        uint64_t sv = m + 1;
        VkTimelineSemaphoreSubmitInfo ts{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, nullptr, 0, nullptr, 1, &sv};
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, &ts, 0, nullptr, nullptr, 1, &cb, 1, &T0};
        std::lock_guard<std::mutex> lk(dQueueMu);
        O2G_VK(vkQueueSubmit(D.xferQ, 1, &si, VK_NULL_HANDLE));
    };

    // per-frame records
    const size_t maxFrames = size_t(seconds * (rate > 0 ? rate * 1.2 : 3000) + slots + 64);
    std::vector<int64_t> tSub(maxFrames), tWake(maxFrames), g1b(maxFrames), g1e(maxFrames), g0b(maxFrames), g0e(maxFrames);
    std::vector<int8_t> genAtSub(maxFrames), genAfter(maxFrames);
    // per-frame link reads (from the port above GPU1) only when asked
    const bool perFrameLink = a.flag("copy-csv") && a.flag("per-frame-link");
    const std::string sPci = S.pci.str();
    LinkReader linkAtSub(0), linkAfter(0);  // one per thread: the maximum read once, the current every call
    uint64_t verified = 0, badFrames = 0, badPixels = 0;
    J badList = J::arr();
    auto retire = [&](uint64_t m) {
        uint32_t s = uint32_t(m % slots);
        uint64_t q[2];
        vkGetQueryPoolResults(S.dev, qp1, 2 * s, 2, sizeof q, q, 8, VK_QUERY_RESULT_64_BIT);
        g1b[m] = S.toMonoNs(q[0]); g1e[m] = S.toMonoNs(q[1]);
        vkGetQueryPoolResults(D.dev, qp0, 2 * s, 2, sizeof q, q, 8, VK_QUERY_RESULT_64_BIT);
        g0b[m] = D.toMonoNs(q[0]); g0e[m] = D.toMonoNs(q[1]);
        if (verifyEvery > 0 && m % uint64_t(verifyEvery) == 0) {
            {
                std::lock_guard<std::mutex> lk(dQueueMu);
                submitOnce(D, D.xferQ, D.xferFam, [&](VkCommandBuffer cb) {
                    vkCmdCopyImageToBuffer(cb, dstImg[s].img, VK_IMAGE_LAYOUT_GENERAL, readback.buf, 1, &region);
                    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
                    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
                });
            }
            invalidate(D, readback);
            int64_t first;
            uint64_t bad = checkFrame(readback.map, W, H, fp16, uint32_t(m), &first);
            verified++;
            if (bad) { badFrames++; badPixels += bad; if (badList.a.size() < 8) badList.push(J::obj().set("frame", (long long)m).set("bad_px", (long long)bad).set("first", (long long)first)); }
        }
    };

    // ---- optional load
    Burn burn;
    double burnAlone = NAN;
    if (load == "gpu0" || load == "gpu1") {
        Gpu& lg = load == "gpu0" ? D : S;
        burn.init(lg, 2.0);
        burn.start();
        int64_t b0 = monoNs();
        std::this_thread::sleep_for(std::chrono::milliseconds(1500));
        burnAlone = burn.rate(b0 + 300000000, monoNs());
        j.set("load_gen", J::obj().set("gpu", load).set("dispatch_ms", r3(burn.dispatchMs)).set("iters", burn.iters)
                              .set("dispatches_per_s_alone", r3(burnAlone, 1)));
    }

    // ---- run
    const int64_t tStart = monoNs();
    const int64_t tEnd = tStart + int64_t(seconds * 1e9);
    const double cpu0 = cpuSeconds();
    uint64_t n = 0;
    std::string runErr;
    if (pipelined) {
        std::atomic<uint64_t> submitted{0};
        std::atomic<bool> producerDone{false};
        std::thread handoff([&] {
            for (uint64_t m = 0;; m++) {
                // host wait-before-signal is legal for timelines: no spinning
                int64_t lim = monoNs() + 3000000000ll;
                for (;;) {
                    if (producerDone.load() && submitted.load() <= m) return;
                    if (waitTimeline(S, T1x, m + 1, 20000000ull) == VK_SUCCESS) break;
                    if (monoNs() > lim) { runErr = "GPU1 copy timeout"; return; }
                }
                tWake[m] = monoNs();
                if (perFrameLink) { o2g::LinkState l; linkAfter.read(sPci, l); genAfter[m] = int8_t(l.curGen); }
                submitGpu0(m);
            }
        });
        try {
            while (n < maxFrames) {
                if (rate > 0) sleepUntil(tStart + int64_t(n * 1e9 / rate));
                if (monoNs() >= tEnd) break;
                if (n >= slots) {
                    uint64_t m = n - slots;
                    if (waitTimeline(D, T0, m + 1, 3000000000ull) != VK_SUCCESS) { runErr = "GPU0 copy timeout"; break; }
                    retire(m);
                }
                if (perFrameLink) { o2g::LinkState l; linkAtSub.read(sPci, l); genAtSub[n] = int8_t(l.curGen); }
                tSub[n] = monoNs();
                submitGpu1(n);
                n++;
                submitted = n;
            }
        } catch (const std::exception& e) { runErr = e.what(); }
        producerDone = true;
        handoff.join();
        if (runErr.empty() && waitTimeline(D, T0, n, 3000000000ull) != VK_SUCCESS) runErr = "drain timeout";
        if (runErr.empty())
            for (uint64_t m = n > slots ? n - slots : 0; m < n; m++) retire(m);
    } else {
        while (n < maxFrames) {
            if (rate > 0) sleepUntil(tStart + int64_t(n * 1e9 / rate));
            if (monoNs() >= tEnd) break;
            tSub[n] = monoNs();
            submitGpu1(n);
            if (waitTimeline(S, T1x, n + 1, 3000000000ull) != VK_SUCCESS) { runErr = "GPU1 copy timeout"; break; }
            tWake[n] = monoNs();
            submitGpu0(n);
            if (waitTimeline(D, T0, n + 1, 3000000000ull) != VK_SUCCESS) { runErr = "GPU0 copy timeout"; break; }
            retire(n);
            n++;
        }
    }
    const int64_t tDone = monoNs();
    const double cpu1 = cpuSeconds();
    double burnDuring = NAN;
    if (burn.g) {
        burnDuring = burn.rate(tStart, tEnd);
        burn.halt();
    }
    mon.stop();
    // clock drift check: map a fresh calibration pair with the old one
    {
        Gpu s2 = S, d2 = D;
        s2.calibrate();
        d2.calibrate();
        j.set("clock_drift_us", J::obj().set("gpu1", r3((S.toMonoNs(s2.calGpuTicks) - s2.calMonoNs) / 1e3, 1))
                                    .set("gpu0", r3((D.toMonoNs(d2.calGpuTicks) - d2.calMonoNs) / 1e3, 1)));
    }

    // ---- stats (drop warm-up frames)
    std::vector<double> c1, c0, ho, e2e, lat, wake;
    uint64_t counted = 0;
    int64_t firstT = 0, lastT = 0;
    for (uint64_t m = 0; m < n; m++) {
        if (tSub[m] < tStart + int64_t(warmup * 1e9) && seconds > 2 * warmup) continue;
        c1.push_back((g1e[m] - g1b[m]) / 1e6);
        c0.push_back((g0e[m] - g0b[m]) / 1e6);
        ho.push_back((g0b[m] - g1e[m]) / 1e6);
        e2e.push_back((g0e[m] - g1b[m]) / 1e6);
        lat.push_back((g0e[m] - tSub[m]) / 1e6);
        wake.push_back((tWake[m] - g1e[m]) / 1e6);
        if (!counted) firstT = g0e[m];
        lastT = g0e[m];
        counted++;
    }
    double span = counted > 1 ? (lastT - firstT) / 1e9 : NAN;
    double fps = counted > 1 ? (counted - 1) / span : NAN;
    double gbs = fps * frameBytes / 1e9;
    Stats s1 = stats(c1), s0 = stats(c0);
    J res = J::obj();
    res.set("frames_total", (long long)n).set("frames_counted", (long long)counted).set("wall_s", r3((tDone - tStart) / 1e9));
    res.set("copies_per_s", r3(fps, 2)).set("throughput_gbs", r3(gbs, 3));
    res.set("meets_82_5", fps >= 82.5 * 0.98);
    res.set("gpu1_copy_out_ms", statsJ(s1)).set("gpu0_copy_in_ms", statsJ(s0));
    res.set("gpu1_copy_out_gbs_p50", r3(frameBytes / (s1.p50 * 1e6), 3)).set("gpu0_copy_in_gbs_p50", r3(frameBytes / (s0.p50 * 1e6), 3));
    res.set("handoff_ms", statsJ(stats(ho))).set("cpu_wake_ms", statsJ(stats(wake)));
    res.set("copy_e2e_ms", statsJ(stats(e2e))).set("submit_to_gpu0_done_ms", statsJ(stats(lat)));
    res.set("cpu_pct_one_core", r3((cpu1 - cpu0) / ((tDone - tStart) / 1e9) * 100.0, 1));
    res.set("verify", J::obj().set("frames_checked", (long long)verified).set("bad_frames", (long long)badFrames)
                          .set("bad_pixels", (long long)badPixels).set("bad_list", badList).set("pass", verified > 0 && badFrames == 0));
    j.set("result", res);
    if (burn.g || !std::isnan(burnAlone)) {
        j.set("load_effect", J::obj().set("dispatches_per_s_alone", r3(burnAlone, 1)).set("dispatches_per_s_during_copy", r3(burnDuring, 1))
                                 .set("load_slowdown_pct", r3((1 - burnDuring / burnAlone) * 100, 1)));
    }
    auto ss = mon.samples();
    j.set("monitor", monitorJ(monOpt, mon).set("per_frame_link", perFrameLink)
                         .set("gpu0", linkSummary(ss, 0, tStart, tEnd)).set("gpu1", linkSummary(ss, 1, tStart, tEnd)));
    std::string csv = a.get("csv");
    if (!csv.empty()) mon.writeCsv(csv);
    std::string fcsv = a.get("frames-csv");
    if (!fcsv.empty()) {
        if (FILE* f = fopen(fcsv.c_str(), "w")) {
            fprintf(f, "frame,present_ns,gpu\n");
            for (uint64_t m = 0; m < n; m++) fprintf(f, "%llu,%lld,1\n", (unsigned long long)m, (long long)g0e[m]);
            fclose(f);
        }
    }
    if (a.flag("copy-csv")) {  // the link columns are 0 without --per-frame-link
        if (FILE* f = fopen(a.get("copy-csv").c_str(), "w")) {
            fprintf(f, "frame,submit_ns,gpu1_copy_ms,gpu0_copy_ms,handoff_ms,gpu1_gen_at_submit,gpu1_gen_after_copy\n");
            for (uint64_t m = 0; m < n; m++)
                fprintf(f, "%llu,%lld,%.4f,%.4f,%.4f,%d,%d\n", (unsigned long long)m, (long long)tSub[m], (g1e[m] - g1b[m]) / 1e6,
                        (g0e[m] - g0b[m]) / 1e6, (g0b[m] - g1e[m]) / 1e6, genAtSub[m], genAfter[m]);
            fclose(f);
        }
    }
    if (perFrameLink) {
        // copy time grouped by the link generation seen at submit
        J byGen = J::obj();
        for (int gsel = 1; gsel <= 5; gsel++) {
            std::vector<double> v;
            for (uint64_t m = 0; m < n; m++) if (genAtSub[m] == gsel) v.push_back((g1e[m] - g1b[m]) / 1e6);
            if (!v.empty()) byGen.set("gen" + std::to_string(gsel), statsJ(stats(v)));
        }
        j.set("gpu1_copy_ms_by_link_gen_at_submit", byGen);
    }
    if (!runErr.empty()) j.set("run_error", runErr);
    j.set("ok", runErr.empty());

    // ---- cleanup
    burn.destroy();
    vkDeviceWaitIdle(S.dev);
    vkDeviceWaitIdle(D.dev);
    destroyBuffer(D, readback);
    vkDestroyQueryPool(S.dev, qp1, nullptr);
    vkDestroyQueryPool(D.dev, qp0, nullptr);
    vkDestroySemaphore(S.dev, T1g, nullptr);
    vkDestroySemaphore(S.dev, T1x, nullptr);
    vkDestroySemaphore(D.dev, T0, nullptr);
    vkDestroyCommandPool(S.dev, sGfxPool, nullptr);
    vkDestroyCommandPool(S.dev, sXferPool, nullptr);
    vkDestroyCommandPool(D.dev, dXferPool, nullptr);
    for (uint32_t s = 0; s < slots; s++) { destroyImage(S, srcImg[s]); destroyImage(D, dstImg[s]); }
    destroyComputePipe(S, pat);
    destroyImported(S, hS);
    destroyImported(D, hD);
    freeHostRegion(hr);
    destroyBuffer(S, sBuf);
    destroyBuffer(D, dBuf);
    emit(a, j);
    return runErr.empty() ? 0 : 5;
}

}  // namespace lt
