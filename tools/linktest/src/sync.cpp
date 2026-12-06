// M5: cross-device sync cost, same device address on both GPUs, and
// host-pointer coherency. SPDX-License-Identifier: MIT
#include "common.h"

#include <unistd.h>

#include <cstring>
#include <thread>

namespace lt {

using namespace o2g;

static const uint32_t kBdaSpv[] = {
#include "bda_read.comp.inc"
};

// ---------------------------------------------------------------- sync ----
// One tiny submit on GPU1's copy queue, then GPU0's copy queue must start
// after it. We time GPU1-done -> GPU0-start with calibrated timestamps.
int cmdSync(const Args& a) {
    J j = J::obj().set("test", "sync");
    std::string method = a.get("method", "cpu-timeline");
    int iters = int(std::min(2000.0, a.num("iters", 300)));
    j.set("method", method).set("iters", iters);
    Context ctx;
    std::string err;
    if (!createContext(ctx, a.get("gpu0"), a.get("gpu1"), err)) { j.set("ok", false).set("error", err); emit(a, j); return 2; }
    Gpu& S = ctx.gpus[1];
    Gpu& D = ctx.gpus[0];
    if (!S.calibrated || !D.calibrated) { j.set("ok", false).set("error", "calibrated timestamps unavailable"); emit(a, j); return 2; }

    // small real copy on each side so the queues do actual work
    // --work=N: GPU1 does N serialized 32 MiB VRAM copies (several ms), so a
    // missing wait on GPU0 would show as GPU0 starting before GPU1 ends.
    const int work = int(std::max(1.0, std::min(200.0, a.num("work", 1))));
    const VkDeviceSize half = work > 1 ? (32ull << 20) : (512ull << 10);
    j.set("gpu1_work_copies", work).set("gpu1_copy_bytes_each", (long long)half);
    Buffer s0 = createBuffer(S, 2 * half, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    Buffer d0 = createBuffer(D, 1 << 20, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkQueryPoolCreateInfo qci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0, VK_QUERY_TYPE_TIMESTAMP, 2};
    VkQueryPool qS, qD;
    O2G_VK(vkCreateQueryPool(S.dev, &qci, nullptr, &qS));
    O2G_VK(vkCreateQueryPool(D.dev, &qci, nullptr, &qD));
    VkCommandPool pS, pD;
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, S.xferFam};
    O2G_VK(vkCreateCommandPool(S.dev, &pci, nullptr, &pS));
    pci.queueFamilyIndex = D.xferFam;
    O2G_VK(vkCreateCommandPool(D.dev, &pci, nullptr, &pD));
    VkCommandBuffer cS, cD;
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pS, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    O2G_VK(vkAllocateCommandBuffers(S.dev, &cai, &cS));
    cai.commandPool = pD;
    O2G_VK(vkAllocateCommandBuffers(D.dev, &cai, &cD));
    auto rec = [](VkCommandBuffer cb, VkQueryPool qp, Buffer& b, VkDeviceSize h, int reps) {
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        vkBeginCommandBuffer(cb, &bi);
        vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp, 0);
        for (int r = 0; r < reps; r++) {
            VkBufferCopy c{(r & 1) ? h : 0, (r & 1) ? 0 : h, h};
            vkCmdCopyBuffer(cb, b.buf, b.buf, 1, &c);
            VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT,
                               VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT};
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        }
        vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, qp, 1);
        vkEndCommandBuffer(cb);
    };
    rec(cS, qS, s0, half, work);
    rec(cD, qD, d0, 512 << 10, 1);

    VkSemaphore tlS = createTimeline(S), tlD = createTimeline(D);
    VkFence fS, fD;
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    O2G_VK(vkCreateFence(S.dev, &fci, nullptr, &fS));
    O2G_VK(vkCreateFence(D.dev, &fci, nullptr, &fD));

    // external semaphore set-up
    VkExternalSemaphoreHandleTypeFlagBits ht = method == "syncfd" ? VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT
                                                                   : VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_FD_BIT;
    bool external = method == "syncfd" || method == "opaque-timeline";
    if (external) {
        auto caps = [&](Gpu& g, bool timeline) {
            VkSemaphoreTypeCreateInfo st{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr,
                                         timeline ? VK_SEMAPHORE_TYPE_TIMELINE : VK_SEMAPHORE_TYPE_BINARY, 0};
            VkPhysicalDeviceExternalSemaphoreInfo si{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO, &st, ht};
            VkExternalSemaphoreProperties ep{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
            vkGetPhysicalDeviceExternalSemaphoreProperties(g.phys, &si, &ep);
            return J::obj().set("exportable", bool(ep.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT))
                .set("importable", bool(ep.externalSemaphoreFeatures & VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT));
        };
        bool tl = method == "opaque-timeline";
        j.set("caps", J::obj().set("gpu1", caps(S, tl)).set("gpu0", caps(D, tl)));
    }

    std::vector<double> handoff, wake, rt, g1dur;
    int early = 0;
    std::string fail;
    VkSemaphore exS = VK_NULL_HANDLE, imD = VK_NULL_HANDLE;
    if (method == "opaque-timeline") {
        // one exportable timeline on GPU1, imported (permanently) into GPU0
        VkSemaphoreTypeCreateInfo st{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr, VK_SEMAPHORE_TYPE_TIMELINE, 0};
        VkExportSemaphoreCreateInfo es{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO, &st, VkExternalSemaphoreHandleTypeFlags(ht)};
        VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &es};
        O2G_VK(vkCreateSemaphore(S.dev, &sci, nullptr, &exS));
        int fd = -1;
        VkSemaphoreGetFdInfoKHR gi{VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR, nullptr, exS, ht};
        VkResult r = S.getSemaphoreFd(S.dev, &gi, &fd);
        j.set("export", vkResultStr(r));
        if (r == VK_SUCCESS) {
            VkSemaphoreTypeCreateInfo st2{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr, VK_SEMAPHORE_TYPE_TIMELINE, 0};
            VkSemaphoreCreateInfo sci2{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &st2};
            O2G_VK(vkCreateSemaphore(D.dev, &sci2, nullptr, &imD));
            VkImportSemaphoreFdInfoKHR ii{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR, nullptr, imD, 0, ht, fd};
            VkResult ir = D.importSemaphoreFd(D.dev, &ii);
            j.set("import", vkResultStr(ir));
            if (ir != VK_SUCCESS) { close(fd); fail = std::string("import ") + vkResultStr(ir); }
        } else fail = std::string("export ") + vkResultStr(r);
    }

    for (int i = 0; i < iters && fail.empty(); i++) {
        vkResetQueryPool(S.dev, qS, 0, 2);
        vkResetQueryPool(D.dev, qD, 0, 2);
        vkResetFences(S.dev, 1, &fS);
        vkResetFences(D.dev, 1, &fD);
        uint64_t v = uint64_t(i + 1);
        int64_t tSub = monoNs(), tW = 0;
        if (method == "cpu-fence") {
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cS};
            O2G_VK(vkQueueSubmit(S.xferQ, 1, &si, fS));
            if (vkWaitForFences(S.dev, 1, &fS, VK_TRUE, 2000000000ull) != VK_SUCCESS) { fail = "fence timeout"; break; }
            tW = monoNs();
            VkSubmitInfo sd{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cD};
            O2G_VK(vkQueueSubmit(D.xferQ, 1, &sd, fD));
        } else if (method == "cpu-timeline" || method == "cpu-spin") {
            VkTimelineSemaphoreSubmitInfo ts{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, nullptr, 0, nullptr, 1, &v};
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, &ts, 0, nullptr, nullptr, 1, &cS, 1, &tlS};
            O2G_VK(vkQueueSubmit(S.xferQ, 1, &si, VK_NULL_HANDLE));
            if (method == "cpu-spin") {
                uint64_t cur = 0;
                int64_t lim = monoNs() + 2000000000ll;
                while (vkGetSemaphoreCounterValue(S.dev, tlS, &cur) == VK_SUCCESS && cur < v && monoNs() < lim) {}
                if (cur < v) { fail = "spin timeout"; break; }
            } else if (waitTimeline(S, tlS, v, 2000000000ull) != VK_SUCCESS) { fail = "timeline timeout"; break; }
            tW = monoNs();
            VkSubmitInfo sd{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cD};
            O2G_VK(vkQueueSubmit(D.xferQ, 1, &sd, fD));
        } else if (method == "syncfd") {
            // fresh exportable binary semaphore per handoff (sync_fd has copy transference)
            VkExportSemaphoreCreateInfo es{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO, nullptr, VkExternalSemaphoreHandleTypeFlags(ht)};
            VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &es};
            VkSemaphore bs, bd;
            O2G_VK(vkCreateSemaphore(S.dev, &sci, nullptr, &bs));
            VkSemaphoreCreateInfo sci2{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            O2G_VK(vkCreateSemaphore(D.dev, &sci2, nullptr, &bd));
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cS, 1, &bs};
            O2G_VK(vkQueueSubmit(S.xferQ, 1, &si, fS));
            int fd = -1;
            VkSemaphoreGetFdInfoKHR gi{VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR, nullptr, bs, ht};
            VkResult r = S.getSemaphoreFd(S.dev, &gi, &fd);
            if (i == 0) j.set("export", vkResultStr(r));
            if (r != VK_SUCCESS) { fail = std::string("export ") + vkResultStr(r); vkWaitForFences(S.dev, 1, &fS, VK_TRUE, 2000000000ull); vkDestroySemaphore(S.dev, bs, nullptr); vkDestroySemaphore(D.dev, bd, nullptr); break; }
            VkImportSemaphoreFdInfoKHR ii{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR, nullptr, bd,
                                          VK_SEMAPHORE_IMPORT_TEMPORARY_BIT, ht, fd};
            VkResult ir = D.importSemaphoreFd(D.dev, &ii);
            if (i == 0) j.set("import", vkResultStr(ir));
            if (ir != VK_SUCCESS) { close(fd); fail = std::string("import ") + vkResultStr(ir); vkWaitForFences(S.dev, 1, &fS, VK_TRUE, 2000000000ull); vkDestroySemaphore(S.dev, bs, nullptr); vkDestroySemaphore(D.dev, bd, nullptr); break; }
            tW = monoNs();  // CPU no longer waits: GPU0 waits on the GPU1 fence
            VkPipelineStageFlags ws = VK_PIPELINE_STAGE_TRANSFER_BIT;
            VkSubmitInfo sd{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 1, &bd, &ws, 1, &cD};
            O2G_VK(vkQueueSubmit(D.xferQ, 1, &sd, fD));
            VkResult wr = vkWaitForFences(D.dev, 1, &fD, VK_TRUE, 2000000000ull);
            vkWaitForFences(S.dev, 1, &fS, VK_TRUE, 2000000000ull);
            vkDestroySemaphore(S.dev, bs, nullptr);
            vkDestroySemaphore(D.dev, bd, nullptr);
            if (wr != VK_SUCCESS) { fail = "GPU0 wait on imported sync_fd timed out"; break; }
        } else if (method == "opaque-timeline") {
            VkTimelineSemaphoreSubmitInfo ts{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, nullptr, 0, nullptr, 1, &v};
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, &ts, 0, nullptr, nullptr, 1, &cS, 1, &exS};
            O2G_VK(vkQueueSubmit(S.xferQ, 1, &si, fS));
            tW = monoNs();
            VkPipelineStageFlags ws = VK_PIPELINE_STAGE_TRANSFER_BIT;
            VkTimelineSemaphoreSubmitInfo td{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, nullptr, 1, &v, 0, nullptr};
            VkSubmitInfo sd{VK_STRUCTURE_TYPE_SUBMIT_INFO, &td, 1, &imD, &ws, 1, &cD};
            O2G_VK(vkQueueSubmit(D.xferQ, 1, &sd, fD));
            VkResult wr = vkWaitForFences(D.dev, 1, &fD, VK_TRUE, 2000000000ull);
            vkWaitForFences(S.dev, 1, &fS, VK_TRUE, 2000000000ull);
            if (wr != VK_SUCCESS) { fail = "GPU0 wait on imported timeline timed out"; break; }
        } else if (method == "none") {
            // negative control: no dependency at all
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cS};
            O2G_VK(vkQueueSubmit(S.xferQ, 1, &si, fS));
            tW = monoNs();
            VkSubmitInfo sd{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cD};
            O2G_VK(vkQueueSubmit(D.xferQ, 1, &sd, fD));
            vkWaitForFences(S.dev, 1, &fS, VK_TRUE, 2000000000ull);
        } else { fail = "unknown method"; break; }

        if (vkWaitForFences(D.dev, 1, &fD, VK_TRUE, 2000000000ull) != VK_SUCCESS) { fail = "GPU0 fence timeout"; break; }
        int64_t tEnd = monoNs();
        uint64_t q[2], p[2];
        vkGetQueryPoolResults(S.dev, qS, 0, 2, sizeof q, q, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
        vkGetQueryPoolResults(D.dev, qD, 0, 2, sizeof p, p, 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
        int64_t s1b = S.toMonoNs(q[0]), s1e = S.toMonoNs(q[1]), d0b = D.toMonoNs(p[0]);
        if (i >= 10) {  // skip warm-up
            handoff.push_back((d0b - s1e) / 1e6);
            g1dur.push_back((s1e - s1b) / 1e6);
            if (d0b < s1e - 20000) early++;  // >20 us before GPU1 end (beyond clock error)
            if (method.rfind("cpu", 0) == 0) wake.push_back((tW - s1e) / 1e6);
            rt.push_back((tEnd - tSub) / 1e6);
        }
        std::this_thread::sleep_for(std::chrono::microseconds(500));  // not back-to-back: like a frame loop
    }
    J res = J::obj();
    res.set("gpu1_done_to_gpu0_start_ms", statsJ(stats(handoff), 4));
    if (!wake.empty()) res.set("gpu1_done_to_cpu_wake_ms", statsJ(stats(wake), 4));
    res.set("round_trip_ms", statsJ(stats(rt), 4));
    res.set("gpu1_work_ms", statsJ(stats(g1dur), 4));
    res.set("gpu0_started_before_gpu1_done", early);
    res.set("gpu0_really_waited", early == 0);
    res.set("calibration_max_deviation_us", J::obj().set("gpu1", r3(S.calMaxDevNs / 1e3, 2)).set("gpu0", r3(D.calMaxDevNs / 1e3, 2)));
    j.set("result", res);
    j.set("pass", fail.empty());
    if (!fail.empty()) j.set("fail", fail);
    j.set("ok", true);
    vkDeviceWaitIdle(S.dev);
    vkDeviceWaitIdle(D.dev);
    if (exS) vkDestroySemaphore(S.dev, exS, nullptr);
    if (imD) vkDestroySemaphore(D.dev, imD, nullptr);
    vkDestroySemaphore(S.dev, tlS, nullptr);
    vkDestroySemaphore(D.dev, tlD, nullptr);
    vkDestroyFence(S.dev, fS, nullptr);
    vkDestroyFence(D.dev, fD, nullptr);
    vkDestroyCommandPool(S.dev, pS, nullptr);
    vkDestroyCommandPool(D.dev, pD, nullptr);
    vkDestroyQueryPool(S.dev, qS, nullptr);
    vkDestroyQueryPool(D.dev, qD, nullptr);
    destroyBuffer(S, s0);
    destroyBuffer(D, d0);
    emit(a, j);
    return 0;
}

// ----------------------------------------------------------------- bda ----
struct BdaBuf {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkDeviceAddress addr = 0;
    uint64_t bufCap = 0, memCap = 0;
    VkResult r = VK_SUCCESS;
    std::string stage;
};

static BdaBuf makeBda(Gpu& g, VkDeviceSize size, uint64_t replayBuf, uint64_t replayMem, bool hostVisible) {
    BdaBuf b;
    VkBufferOpaqueCaptureAddressCreateInfo oc{VK_STRUCTURE_TYPE_BUFFER_OPAQUE_CAPTURE_ADDRESS_CREATE_INFO, nullptr, replayBuf};
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, replayBuf ? &oc : nullptr,
                           VK_BUFFER_CREATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT, size,
                           VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
                               VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                           VK_SHARING_MODE_EXCLUSIVE};
    b.r = vkCreateBuffer(g.dev, &bci, nullptr, &b.buf);
    if (b.r != VK_SUCCESS) { b.stage = "vkCreateBuffer"; b.buf = VK_NULL_HANDLE; return b; }
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(g.dev, b.buf, &mr);
    uint32_t t = hostVisible ? g.findMemType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
                             : g.findMemType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    VkMemoryOpaqueCaptureAddressAllocateInfo om{VK_STRUCTURE_TYPE_MEMORY_OPAQUE_CAPTURE_ADDRESS_ALLOCATE_INFO, nullptr, replayMem};
    VkMemoryAllocateFlagsInfo fl{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, replayMem ? &om : nullptr,
                                 VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT | VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT, 0};
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &fl, mr.size, t};
    b.r = vkAllocateMemory(g.dev, &mai, nullptr, &b.mem);
    if (b.r != VK_SUCCESS) { b.stage = "vkAllocateMemory"; b.mem = VK_NULL_HANDLE; return b; }
    b.r = vkBindBufferMemory(g.dev, b.buf, b.mem, 0);
    if (b.r != VK_SUCCESS) { b.stage = "vkBindBufferMemory"; return b; }
    VkBufferDeviceAddressInfo ai{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, nullptr, b.buf};
    b.addr = vkGetBufferDeviceAddress(g.dev, &ai);
    b.bufCap = vkGetBufferOpaqueCaptureAddress(g.dev, &ai);
    VkDeviceMemoryOpaqueCaptureAddressInfo mi{VK_STRUCTURE_TYPE_DEVICE_MEMORY_OPAQUE_CAPTURE_ADDRESS_INFO, nullptr, b.mem};
    b.memCap = vkGetDeviceMemoryOpaqueCaptureAddress(g.dev, &mi);
    return b;
}
static void freeBda(Gpu& g, BdaBuf& b) {
    if (b.buf) vkDestroyBuffer(g.dev, b.buf, nullptr);
    if (b.mem) vkFreeMemory(g.dev, b.mem, nullptr);
    b = BdaBuf{};
}

int cmdBda(const Args& a) {
    J j = J::obj().set("test", "bda");
    Context ctx;
    std::string err;
    if (!createContext(ctx, a.get("gpu0"), a.get("gpu1"), err)) { j.set("ok", false).set("error", err); emit(a, j); return 2; }
    Gpu& S = ctx.gpus[1];
    Gpu& D = ctx.gpus[0];
    const VkDeviceSize sizes[] = {1 << 20, 64 << 10, 4 << 20, 256 << 10, 16 << 20, 1 << 20, 2 << 20, 128 << 10};
    const int N = 8;
    J list = J::arr();
    int same = 0, replayOk = 0;
    std::vector<BdaBuf> on1(N), on0(N);
    // Optional: GPU0 already holds normal (non-replay) device-address buffers,
    // like a real app would, before the replayed ones are created.
    const int pre = int(a.num("prealloc", 0));
    std::vector<BdaBuf> preBufs;
    for (int i = 0; i < pre; i++) preBufs.push_back(makeBda(D, 4 << 20, 0, 0, false));
    j.set("gpu0_prealloc_buffers", pre);
    // capture on GPU1, replay the same opaque addresses on GPU0, in the same order
    for (int i = 0; i < N; i++) {
        on1[i] = makeBda(S, sizes[i], 0, 0, false);
        if (on1[i].r != VK_SUCCESS) { list.push(J::obj().set("i", i).set("gpu1", vkResultStr(on1[i].r)).set("stage", on1[i].stage)); continue; }
        on0[i] = makeBda(D, sizes[i], on1[i].bufCap, on1[i].memCap, false);
        bool eq = on0[i].r == VK_SUCCESS && on0[i].addr == on1[i].addr;
        if (on0[i].r == VK_SUCCESS) replayOk++;
        if (eq) same++;
        char b1[24], b0[24];
        snprintf(b1, sizeof b1, "0x%llx", (unsigned long long)on1[i].addr);
        snprintf(b0, sizeof b0, "0x%llx", (unsigned long long)on0[i].addr);
        list.push(J::obj().set("i", i).set("bytes", (long long)sizes[i]).set("gpu0_replay", vkResultStr(on0[i].r))
                      .set("same_address", eq).set("buf_capture_equals_address", on1[i].bufCap == on1[i].addr)
                      .set("addr_low_bits_gpu1", std::string(b1).substr(std::max<int>(0, int(strlen(b1)) - 6)))
                      .set("addr_low_bits_gpu0", std::string(b0).substr(std::max<int>(0, int(strlen(b0)) - 6))));
    }
    j.set("buffers", list).set("replayed_ok", replayOk).set("same_address", same).set("of", N);

    // Shader proof: each device fills its buffer with its own value; one shader
    // per device reads through the SAME numeric address.
    bool shaderPass = false;
    J sj = J::obj();
    if (same > 0 && ctx.gpus[0].dev) {
        int k = -1;
        for (int i = 0; i < N; i++) if (on0[i].r == VK_SUCCESS && on0[i].addr == on1[i].addr) { k = i; break; }
        VkDeviceAddress addr = on1[k].addr;
        uint32_t count = 16384;
        bool okBoth = true;
        for (Gpu* g : {&S, &D}) {
            BdaBuf& src = g == &S ? on1[k] : on0[k];
            uint32_t val = g == &S ? 0x11111111u : 0x22222222u;
            ComputePipe p = createComputePipe(*g, kBdaSpv, sizeof kBdaSpv, {}, 20, 0);
            BdaBuf outB = makeBda(*g, count * 4, 0, 0, true);
            void* map = nullptr;
            vkMapMemory(g->dev, outB.mem, 0, VK_WHOLE_SIZE, 0, &map);
            memset(map, 0, count * 4);
            submitOnce(*g, g->gfxQ, g->gfxFam, [&](VkCommandBuffer cb) {
                vkCmdFillBuffer(cb, src.buf, 0, VK_WHOLE_SIZE, val);
                VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT};
                vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
                vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, p.pipe);
                struct { uint64_t s, d; uint32_t n; } pc{addr, outB.addr, count};
                vkCmdPushConstants(cb, p.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 20, &pc);
                vkCmdDispatch(cb, (count + 63) / 64, 1, 1);
                VkMemoryBarrier hb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
                vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb, 0, nullptr, 0, nullptr);
            });
            uint32_t* o = (uint32_t*)map;
            uint32_t bad = 0;
            for (uint32_t i = 0; i < count; i++) if (o[i] != (val ^ 0xA5A5A5A5u)) bad++;
            sj.set("gpu" + std::to_string(g->index), J::obj().set("words", count).set("bad", bad));
            if (bad) okBoth = false;
            vkUnmapMemory(g->dev, outB.mem);
            freeBda(*g, outB);
            destroyComputePipe(*g, p);
        }
        shaderPass = okBoth;
    }
    sj.set("pass", shaderPass);
    j.set("shader_read_same_address", sj);
    for (int i = 0; i < N; i++) { freeBda(S, on1[i]); freeBda(D, on0[i]); }
    for (auto& b : preBufs) freeBda(D, b);

    // control: capture + free + replay on the same device (GPU0)
    BdaBuf c1 = makeBda(D, 1 << 20, 0, 0, false);
    VkDeviceAddress ca = c1.addr;
    uint64_t cb = c1.bufCap, cm = c1.memCap;
    freeBda(D, c1);
    BdaBuf c2 = makeBda(D, 1 << 20, cb, cm, false);
    j.set("control_same_device_replay", J::obj().set("result", vkResultStr(c2.r)).set("same_address", c2.r == VK_SUCCESS && c2.addr == ca));
    freeBda(D, c2);
    j.set("pass", same == N && shaderPass);
    j.set("ok", true);
    emit(a, j);
    return 0;
}

// ----------------------------------------------------------- coherency ----
int cmdCoherency(const Args& a) {
    J j = J::obj().set("test", "coherency");
    int rounds = int(std::min(1000.0, a.num("rounds", 200)));
    Context ctx;
    std::string err;
    if (!createContext(ctx, a.get("gpu0"), a.get("gpu1"), err)) { j.set("ok", false).set("error", err); emit(a, j); return 2; }
    Gpu& S = ctx.gpus[1];
    Gpu& D = ctx.gpus[0];
    const size_t size = 8 << 20;
    HostRegion hr = allocHostRegion(size, 4096, false);
    VkBufferUsageFlags u = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    ImportedHost hS = importHost(S, hr.ptr, size, u), hD = importHost(D, hr.ptr, size, u);
    if (!hS.ok() || !hD.ok()) { j.set("ok", false).set("error", "host import failed"); emit(a, j); return 4; }
    j.set("mem_flags", J::obj().set("gpu1", memFlagsStr(hS.flags)).set("gpu0", memFlagsStr(hD.flags)));
    Buffer v0 = createBuffer(D, size, u, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    Buffer rb = createBuffer(D, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    uint32_t* host = (uint32_t*)hr.ptr;
    uint64_t badA = 0, badB = 0, badC = 0;
    int roundsBadA = 0, roundsBadB = 0, roundsBadC = 0;
    for (int r = 0; r < rounds; r++) {
        uint32_t va = 0x10000000u + uint32_t(r), vb = 0x20000000u + uint32_t(r);
        // A) GPU1 writes (fill, no HOST barrier on purpose? no: keep the spec-required
        //    barrier, the question is whether vkInvalidate is needed) -> CPU reads directly
        submitOnce(S, S.xferQ, S.xferFam, [&](VkCommandBuffer cb) {
            vkCmdFillBuffer(cb, hS.buf, 0, size, va);
            VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        });
        uint64_t b = 0;
        for (size_t i = 0; i < size / 4; i++) if (host[i] != va) b++;
        badA += b; roundsBadA += b ? 1 : 0;
        // B) GPU0 reads what GPU1 wrote (no CPU in between except the fence wait)
        submitOnce(D, D.xferQ, D.xferFam, [&](VkCommandBuffer cb) {
            VkBufferCopy c{0, 0, size};
            vkCmdCopyBuffer(cb, hD.buf, rb.buf, 1, &c);
            VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        });
        const uint32_t* o = (const uint32_t*)rb.map;
        b = 0;
        for (size_t i = 0; i < size / 4; i++) if (o[i] != va) b++;
        badB += b; roundsBadB += b ? 1 : 0;
        // C) CPU writes with plain stores, no flush call -> GPU0 reads
        for (size_t i = 0; i < size / 4; i++) host[i] = vb ^ uint32_t(i);
        submitOnce(D, D.xferQ, D.xferFam, [&](VkCommandBuffer cb) {
            VkBufferCopy c{0, 0, size};
            vkCmdCopyBuffer(cb, hD.buf, rb.buf, 1, &c);
            VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        });
        b = 0;
        for (size_t i = 0; i < size / 4; i++) if (o[i] != (vb ^ uint32_t(i))) b++;
        badC += b; roundsBadC += b ? 1 : 0;
    }
    j.set("rounds", rounds).set("bytes_per_round", (long long)size);
    j.set("gpu1_write_cpu_read", J::obj().set("bad_words", (long long)badA).set("bad_rounds", roundsBadA));
    j.set("gpu1_write_gpu0_read", J::obj().set("bad_words", (long long)badB).set("bad_rounds", roundsBadB));
    j.set("cpu_write_gpu0_read", J::obj().set("bad_words", (long long)badC).set("bad_rounds", roundsBadC));
    j.set("pass", badA == 0 && badB == 0 && badC == 0);
    j.set("ok", true);
    destroyBuffer(D, v0);
    destroyBuffer(D, rb);
    destroyImported(S, hS);
    destroyImported(D, hD);
    freeHostRegion(hr);
    emit(a, j);
    return 0;
}

}  // namespace lt
