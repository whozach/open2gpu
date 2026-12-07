// Open2GPU core/link: long run + leak check (L3d). SPDX-License-Identifier: MIT
//
//   o2g_link_test soak-ext [--seconds=120] [--paired-gib=3] [--cycles=20] [--keepalive=own-compute]
//   On one pair of plain VkDevices (as DXVK would make them):
//   1. paired chunks (same device address on both GPUs) up to --paired-gib
//      per GPU (cap: 4 GiB per GPU, team rule), every pair checked, then all
//      freed; a 1 GiB PairedHostHeap the same way;
//   2. the stream test for --seconds with KeepAlive (FrameLink, 82.5/s);
//   3. --cycles x create + use + destroy of the whole link stack (FrameLink,
//      KeepAlive, link images, PairedHostHeap, paired chunks).
//   Device-local usage of this process (VK_EXT_memory_budget) and host memory
//   (VmRSS, VmPin, mappings) are read before, between and after.
#include "link/keep_alive.h"
#include "link/paired_alloc.h"
#include "raw_vk.h"

#include <cstdlib>
#include <fstream>
#include <memory>

using namespace o2gt;

namespace {

struct Snap {
    std::string name;
    uint64_t vram0 = 0, vram1 = 0;  // MiB, this process, device-local heap
    uint64_t rssKiB = 0, pinKiB = 0, lckKiB = 0, maps = 0;
};

uint64_t budgetUsageMiB(VkPhysicalDevice pd) {
    VkPhysicalDeviceMemoryBudgetPropertiesEXT b{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2, &b};
    vkGetPhysicalDeviceMemoryProperties2(pd, &p);
    uint64_t u = 0;
    for (uint32_t h = 0; h < p.memoryProperties.memoryHeapCount; h++)
        if (p.memoryProperties.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) u += b.heapUsage[h];
    return u >> 20;
}

uint64_t statusKiB(const std::string& key) {
    std::ifstream f("/proc/self/status");
    std::string line;
    while (std::getline(f, line))
        if (line.rfind(key + ":", 0) == 0) return std::stoull(line.substr(key.size() + 1));
    return 0;
}

uint64_t mapCount() {
    std::ifstream f("/proc/self/maps");
    std::string line;
    uint64_t n = 0;
    while (std::getline(f, line)) n++;
    return n;
}

Snap snap(const std::string& name, RawDevice& g0, RawDevice& g1) {
    vkDeviceWaitIdle(g0.dev);
    vkDeviceWaitIdle(g1.dev);
    return {name, budgetUsageMiB(g0.phys), budgetUsageMiB(g1.phys), statusKiB("VmRSS"), statusKiB("VmPin"), statusKiB("VmLck"), mapCount()};
}

std::string sjSnap(const Snap& s) {
    char b[320];
    snprintf(b, sizeof b,
             "{\"at\": \"%s\", \"vram_mib_gpu0\": %llu, \"vram_mib_gpu1\": %llu, \"rss_mib\": %.1f, \"vmpin_kib\": %llu, \"vmlck_kib\": %llu, \"mappings\": %llu}",
             s.name.c_str(), (unsigned long long)s.vram0, (unsigned long long)s.vram1, s.rssKiB / 1024.0,
             (unsigned long long)s.pinKiB, (unsigned long long)s.lckKiB, (unsigned long long)s.maps);
    return b;
}

}  // namespace

int cmdSoakExt(const KV& kv) {
    const double pairedGiB = std::min(3.5, num(kv, "paired-gib", 3));  // stay under 4 GiB per GPU
    const int cycles = int(num(kv, "cycles", 20));
    // Soft edges: quiet gaps around big allocations and between phases/cycles,
    // allocations paced, no new VkDevice per cycle.
    const double gapS = std::clamp(num(kv, "gap-s", 2), 0.0, 10.0);
    auto pause = [](double s) { if (s > 0) std::this_thread::sleep_for(std::chrono::milliseconds(int64_t(s * 1000))); };
    KV skv = kv;
    if (!skv.count("seconds")) skv["seconds"] = "120";
    if (!skv.count("keepalive")) skv["keepalive"] = "own-compute";
    if (!skv.count("keepalive-us")) skv["keepalive-us"] = "2000";

    RawInstance ri;
    RawDevice::Opt o;
    o.bda = true;
    o.extraExts = {VK_EXT_MEMORY_BUDGET_EXTENSION_NAME};
    RawDevice g0(ri.gpus[0], "gpu0", o), g1(ri.gpus[1], "gpu1", o);
    link::PairDeviceFns p0 = link::PairDeviceFns::load(g0.phys, g0.dev, vkGetDeviceProcAddr, "gpu0");
    link::PairDeviceFns p1 = link::PairDeviceFns::load(g1.phys, g1.dev, vkGetDeviceProcAddr, "gpu1");
    std::vector<Snap> snaps;
    std::string err;
    bool ok = true;
    printf("{\n  \"test\": \"soak-ext\",\n");

    snaps.push_back(snap("start", g0, g1));
    pause(gapS);
    // ---- 1. paired chunks up to the cap, then free
    int pairedOk = 0, pairedTried = 0;
    std::string pairErr;
    {
        std::vector<link::PairedChunk> chunks;
        const VkDeviceSize chunk = 256ull << 20;
        const int want = int(pairedGiB * 4);
        for (int i = 0; i < want; i++) {
            link::PairedChunkInfo info;
            info.size = chunk;
            link::PairedChunk c;
            std::string why;
            pairedTried++;
            VkResult r = link::allocatePairedChunk(p1, p0, info, c, &why);  // GPU1 leads, GPU0 replays
            if (r != VK_SUCCESS) {
                pairErr = why.empty() ? std::to_string(int(r)) : why;
                break;
            }
            pairedOk++;
            chunks.push_back(c);
            pause(0.2);  // pace the 256 MiB allocations
        }
        snaps.push_back(snap("paired_peak", g0, g1));
        pause(1);
        for (auto& c : chunks) {
            link::freePairedChunk(p1, p0, c);
            pause(0.1);
        }
    }
    snaps.push_back(snap("paired_freed", g0, g1));
    pause(gapS);
    {
        link::PairedHostHeap heap(p0, p1, size_t(1) << 30);
        auto blk = heap.alloc(512ull << 20);
        if (blk) memset(blk.cpu, 0x5a, size_t(blk.size));
        snaps.push_back(snap("host_heap_1gib_live", g0, g1));
        heap.free(blk);
    }
    snaps.push_back(snap("host_heap_freed", g0, g1));
    pause(gapS);
    if (pairedOk != pairedTried) ok = false;
    printf("  \"paired\": {\"chunk_mib\": 256, \"tried\": %d, \"paired_same_address\": %d, \"first_error\": %s},\n", pairedTried,
           pairedOk, jsonStr(pairErr).c_str());

    // ---- 2. long stream with KeepAlive
    printf("  \"stream\": ");
    fflush(stdout);
    StreamSummary ss;
    streamOn(ri, g0, g1, skv, &ss);
    printf(",\n");
    snaps.push_back(snap("after_stream", g0, g1));
    if (!ss.pass || ss.slow || ss.lowGen) ok = false;

    // ---- 3. create / use / destroy cycles
    std::mutex kaMu;  // nothing else submits to GPU1's graphics queue during the cycles
    auto oneCycle = [&] {
        link::ExternalDevice e0 = g0.ext(ri.inst, false), e1 = g1.ext(ri.inst, false);
        link::FrameLinkConfig cfg;
        cfg.slotBytes = 2560 * 1440 * 4;
        link::FrameLink fl(e1, e0, cfg);
        link::KeepAliveConfig kc;
        kc.where = link::KeepAliveConfig::Where::SharedGraphicsQueue;  // no new VkDevice per cycle
        kc.graphicsQueueLock = &kaMu;
        link::KeepAlive keep(e1, kc);
        link::LinkDevice l0(e0), l1(e1);
        link::LinkImage a = link::createLinkImage(l1, {2560, 1440}, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT);
        link::LinkImage b = link::createLinkImage(l0, {2560, 1440}, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT);
        {  // source image into GENERAL once (content does not matter here)
            VkCommandBuffer cb = allocCb(g1);
            VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
            vkBeginCommandBuffer(cb, &bi);
            VkImageMemoryBarrier2 ib{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
            ib.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            ib.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT;
            ib.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            ib.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            ib.srcQueueFamilyIndex = ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            ib.image = a.image;
            ib.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            di.imageMemoryBarrierCount = 1;
            di.pImageMemoryBarriers = &ib;
            vkCmdPipelineBarrier2(cb, &di);
            vkEndCommandBuffer(cb);
            {
                std::lock_guard<std::mutex> lk(kaMu);  // KeepAlive shares this queue
                submitWait(g1, cb, nullptr);
            }
            vkFreeCommandBuffers(g1.dev, g1.gfxPool, 1, &cb);
        }
        for (int k = 0; k < 6; k++) {
            link::Ticket t = fl.send(a.image, VK_IMAGE_LAYOUT_GENERAL, VK_NULL_HANDLE, 0, b.image,
                                     VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, {2560, 1440}, VK_FORMAT_R8G8B8A8_UNORM);
            if (fl.wait(t.id) != VK_SUCCESS) throw std::runtime_error("cycle transfer timeout");
        }
        link::PairedHostHeap heap(p0, p1, size_t(256) << 20);
        std::vector<link::PairedChunk> ch(4);
        for (auto& x : ch) {
            link::PairedChunkInfo info;
            info.size = 64ull << 20;
            if (link::allocatePairedChunk(p1, p0, info, x) != VK_SUCCESS) throw std::runtime_error("cycle paired chunk failed");
        }
        for (auto& x : ch) link::freePairedChunk(p1, p0, x);
        fl.waitIdle();
        link::destroy(l1, a);
        link::destroy(l0, b);
        // library order: link down first, KeepAlive last (gaps between cycles do the quiet part)
        const link::ShutdownReport td = link::shutdownLinkStack(&fl, &keep);
        if (!td.clean) throw std::runtime_error("cycle teardown: " + td.detail);
    };
    int cyclesDone = 0;
    try {
        for (int c = 0; c < cycles; c++) {
            oneCycle();
            cyclesDone++;
            pause(1);
            if (c == 0) snaps.push_back(snap("after_cycle_1", g0, g1));
        }
    } catch (const std::exception& e) {
        err = e.what();
        ok = false;
    }
    snaps.push_back(snap("after_cycles", g0, g1));
    pause(gapS);

    // verdict: back to where we started after stream + cycles
    const Snap& s0 = snaps.front();
    const Snap& s1 = snaps.back();
    const int64_t dv0 = int64_t(s1.vram0) - int64_t(s0.vram0), dv1 = int64_t(s1.vram1) - int64_t(s0.vram1);
    const double dRss = (int64_t(s1.rssKiB) - int64_t(s0.rssKiB)) / 1024.0;
    const int64_t dMaps = int64_t(s1.maps) - int64_t(s0.maps);
    // growth from cycle 1 to cycle N (first-use allocations of the driver excluded)
    const Snap* c1 = nullptr;
    for (auto& s : snaps) if (s.name == "after_cycle_1") c1 = &s;
    const double dRssCycles = c1 ? (int64_t(s1.rssKiB) - int64_t(c1->rssKiB)) / 1024.0 : 0;
    const int64_t dVramCycles0 = c1 ? int64_t(s1.vram0) - int64_t(c1->vram0) : 0;
    const int64_t dVramCycles1 = c1 ? int64_t(s1.vram1) - int64_t(c1->vram1) : 0;
    const bool noLeak = std::llabs(dv0) <= 8 && std::llabs(dv1) <= 8 && dRssCycles < 16 && std::llabs(dVramCycles0) <= 2 &&
                        std::llabs(dVramCycles1) <= 2;
    if (!noLeak) ok = false;
    printf("  \"cycles\": {\"asked\": %d, \"done\": %d, \"keepalive\": \"shared graphics queue (no new VkDevice per cycle)\", \"gap_s\": %.1f, \"error\": %s},\n", cycles, cyclesDone, gapS, jsonStr(err).c_str());
    printf("  \"memory\": [\n");
    for (size_t i = 0; i < snaps.size(); i++) printf("    %s%s\n", sjSnap(snaps[i]).c_str(), i + 1 < snaps.size() ? "," : "");
    printf("  ],\n");
    printf("  \"delta_end_vs_start\": {\"vram_mib_gpu0\": %lld, \"vram_mib_gpu1\": %lld, \"rss_mib\": %.1f, \"mappings\": %lld},\n",
           (long long)dv0, (long long)dv1, dRss, (long long)dMaps);
    printf("  \"delta_cycle_n_vs_cycle_1\": {\"vram_mib_gpu0\": %lld, \"vram_mib_gpu1\": %lld, \"rss_mib\": %.1f},\n",
           (long long)dVramCycles0, (long long)dVramCycles1, dRssCycles);
    printf("  \"pass\": %s\n}\n", ok ? "true" : "false");
    return ok ? 0 : 5;
}
