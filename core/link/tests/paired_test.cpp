// Open2GPU core/link tests: 'paired' (same device address on both GPUs, paired
// host heap) and 'memlock' (pinned host imports vs RLIMIT_MEMLOCK).
// SPDX-License-Identifier: MIT
//
// Uses its own raw VkDevices (like DXVK would), created per test case, so a
// failure in one case cannot affect the next one.
#include "link/paired_alloc.h"
#include "vk/check.h"
#include "vk/clock.h"
#include "vk/instance.h"

#include <sys/mman.h>
#include <sys/resource.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

using namespace o2g;
using KV = std::map<std::string, std::string>;

namespace {

struct RawDev {
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue q = VK_NULL_HANDLE;
    uint32_t fam = 0;
    VkCommandPool pool = VK_NULL_HANDLE;
    link::PairDeviceFns f;
    std::string name;

    RawDev(const core::Instance& inst, const char* sel, bool captureReplay) {
        const core::GpuInfo& g = inst.select(sel);
        phys = g.phys;
        name = sel;
        uint32_t n = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(phys, &n, nullptr);
        std::vector<VkQueueFamilyProperties> fp(n);
        vkGetPhysicalDeviceQueueFamilyProperties(phys, &n, fp.data());
        for (uint32_t i = 0; i < n; ++i)
            if (fp[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { fam = i; break; }
        VkPhysicalDeviceVulkan12Features have{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        VkPhysicalDeviceFeatures2 hf{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &have};
        vkGetPhysicalDeviceFeatures2(phys, &hf);
        if (!have.bufferDeviceAddress || (captureReplay && !have.bufferDeviceAddressCaptureReplay))
            throw std::runtime_error(name + ": bufferDeviceAddress(CaptureReplay) not supported");
        VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        f12.bufferDeviceAddress = VK_TRUE;
        f12.bufferDeviceAddressCaptureReplay = captureReplay ? VK_TRUE : VK_FALSE;
        float prio = 1.0f;
        VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, fam, 1, &prio};
        const char* ext[] = {VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME};
        VkDeviceCreateInfo ci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f12};
        ci.queueCreateInfoCount = 1;
        ci.pQueueCreateInfos = &qi;
        ci.enabledExtensionCount = 1;
        ci.ppEnabledExtensionNames = ext;
        O2G_CHECK(vkCreateDevice(phys, &ci, nullptr, &dev));
        vkGetDeviceQueue(dev, fam, 0, &q);
        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, fam};
        O2G_CHECK(vkCreateCommandPool(dev, &pci, nullptr, &pool));
        f = link::PairDeviceFns::load(phys, dev, vkGetDeviceProcAddr, name);
    }
    ~RawDev() {
        if (dev) {
            vkDeviceWaitIdle(dev);
            vkDestroyCommandPool(dev, pool, nullptr);
            vkDestroyDevice(dev, nullptr);
        }
    }
    RawDev(const RawDev&) = delete;
    RawDev& operator=(const RawDev&) = delete;

    void run(const std::function<void(VkCommandBuffer)>& rec) {
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VkCommandBuffer cb;
        O2G_CHECK(vkAllocateCommandBuffers(dev, &ai, &cb));
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        O2G_CHECK(vkBeginCommandBuffer(cb, &bi));
        rec(cb);
        O2G_CHECK(vkEndCommandBuffer(cb));
        VkFence fe;
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        O2G_CHECK(vkCreateFence(dev, &fci, nullptr, &fe));
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cb};
        O2G_CHECK(vkQueueSubmit(q, 1, &si, fe));
        O2G_CHECK(vkWaitForFences(dev, 1, &fe, VK_TRUE, 5'000'000'000ull));
        vkDestroyFence(dev, fe, nullptr);
        vkFreeCommandBuffers(dev, pool, 1, &cb);
    }

    // buffer bound into existing memory at 'offset'
    VkBuffer bind(VkDeviceMemory mem, VkDeviceSize offset, VkDeviceSize size, VkBufferCreateFlags flags, bool hostImport,
                  VkBufferUsageFlags usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) {
        VkExternalMemoryBufferCreateInfo eb{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, nullptr,
                                            VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, hostImport ? &eb : nullptr, flags, size, usage,
                               VK_SHARING_MODE_EXCLUSIVE};
        VkBuffer b;
        O2G_CHECK(vkCreateBuffer(dev, &bci, nullptr, &b));
        O2G_CHECK(vkBindBufferMemory(dev, b, mem, offset));
        return b;
    }
    VkDeviceAddress addr(VkBuffer b) {
        VkBufferDeviceAddressInfo i{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, nullptr, b};
        return vkGetBufferDeviceAddress(dev, &i);
    }
    // plain allocation (optionally with the device-address flag), for interference cases
    // flags: 0, DEVICE_ADDRESS, or DEVICE_ADDRESS|CAPTURE_REPLAY (not replayed)
    VkDeviceMemory plainAlloc(VkDeviceSize size, VkMemoryAllocateFlags flags, VkResult* res = nullptr) {
        uint32_t type = ~0u;
        for (uint32_t i = 0; i < f.memProps.memoryTypeCount; ++i)
            if (f.memProps.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) { type = i; break; }
        VkMemoryAllocateFlagsInfo fl{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, nullptr, flags, 0};
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, flags ? &fl : nullptr, size, type};
        VkDeviceMemory m = VK_NULL_HANDLE;
        VkResult r = vkAllocateMemory(dev, &ai, nullptr, &m);
        if (res) *res = r;
        return r == VK_SUCCESS ? m : VK_NULL_HANDLE;
    }
    VkImage plainImage(uint32_t w, uint32_t h, VkDeviceMemory& mem) {
        VkImageCreateInfo ic{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ic.imageType = VK_IMAGE_TYPE_2D;
        ic.format = VK_FORMAT_R8G8B8A8_UNORM;
        ic.extent = {w, h, 1};
        ic.mipLevels = ic.arrayLayers = 1;
        ic.samples = VK_SAMPLE_COUNT_1_BIT;
        ic.tiling = VK_IMAGE_TILING_OPTIMAL;
        ic.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        VkImage img;
        O2G_CHECK(vkCreateImage(dev, &ic, nullptr, &img));
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(dev, img, &req);
        uint32_t type = ~0u;
        for (uint32_t i = 0; i < f.memProps.memoryTypeCount; ++i)
            if ((req.memoryTypeBits & (1u << i)) && (f.memProps.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) { type = i; break; }
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, type};
        O2G_CHECK(vkAllocateMemory(dev, &ai, nullptr, &mem));
        O2G_CHECK(vkBindImageMemory(dev, img, mem, 0));
        return img;
    }
};

const char* vkr(VkResult r) {
    switch (r) {
    case VK_SUCCESS: return "VK_SUCCESS";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
    case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
    case VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS: return "VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS";
    case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
    default: return "other";
    }
}

std::string procField(const char* file, const char* key) {
    std::ifstream in(file);
    std::string line;
    while (std::getline(in, line))
        if (line.rfind(key, 0) == 0) {
            auto p = line.find_first_not_of(" \t", strlen(key));
            return p == std::string::npos ? "" : line.substr(p);
        }
    return "?";
}

// One case: pair a few chunks, bind buffers at the same offsets on both GPUs,
// compare addresses. Returns number of chunks whose every buffer address matched.
struct PairResult {
    int chunks = 0, ok = 0, addrChecks = 0, addrSame = 0;
    std::string firstError;
};
PairResult pairChunks(RawDev& L, RawDev& F, const std::vector<VkDeviceSize>& sizes, bool keep,
                      std::vector<link::PairedChunk>* kept = nullptr) {
    PairResult pr;
    for (VkDeviceSize sz : sizes) {
        pr.chunks++;
        link::PairedChunk c;
        link::PairedChunkInfo ci;
        ci.size = sz;
        std::string why;
        VkResult r = link::allocatePairedChunk(L.f, F.f, ci, c, &why);
        if (r != VK_SUCCESS) {
            if (pr.firstError.empty()) pr.firstError = std::string(vkr(r)) + " (" + why + ")";
            continue;
        }
        bool all = true;
        const VkDeviceSize offs[] = {0, 256, sz / 2, sz - 65536};
        for (VkDeviceSize off : offs)
            for (VkBufferCreateFlags fl : {link::kPairedBufferCreateFlags, VkBufferCreateFlags(0)}) {
                VkBufferUsageFlags u = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
                VkBuffer bl = L.bind(c.memory[0], off, 65536, fl, false, u);
                VkBuffer bf = F.bind(c.memory[1], off, 65536, fl, false, u);
                VkDeviceAddress al = L.addr(bl), af = F.addr(bf);
                pr.addrChecks++;
                bool same = al == af && al == c.address + off;
                pr.addrSame += same;
                all &= same;
                vkDestroyBuffer(L.dev, bl, nullptr);
                vkDestroyBuffer(F.dev, bf, nullptr);
            }
        pr.ok += all;
        if (keep && kept) kept->push_back(c);
        else link::freePairedChunk(L.f, F.f, c);
    }
    return pr;
}

void printPair(const char* name, const PairResult& r, bool expectOk, bool& pass, bool comma = true) {
    bool good = expectOk ? (r.ok == r.chunks && r.addrSame == r.addrChecks) : (r.ok < r.chunks);
    pass &= good;
    printf("    \"%s\": {\"chunks\": %d, \"paired_ok\": %d, \"buffer_address_checks\": %d, \"same_address\": %d, "
           "\"first_error\": \"%s\", \"expected\": \"%s\", \"as_expected\": %s}%s\n",
           name, r.chunks, r.ok, r.addrChecks, r.addrSame, r.firstError.c_str(), expectOk ? "all paired" : "some fail",
           good ? "true" : "false", comma ? "," : "");
}

}  // namespace

int cmdPaired(const KV&) {
    core::Instance inst{core::Instance::Options{}};
    bool pass = true;
    const std::vector<VkDeviceSize> sizes = {64ull << 20, 8ull << 20, 256ull << 20, 1ull << 20, 32ull << 20, 128ull << 20};
    printf("{\n  \"test\": \"paired\",\n  \"vram_chunks\": {\n");
    {   // A: plain case, leader GPU1 -> follower GPU0
        RawDev g1(inst, "gpu1", true), g0(inst, "gpu0", true);
        printPair("A_gpu1_leads", pairChunks(g1, g0, sizes, false), true, pass);
    }
    {   // F: reverse direction
        RawDev g1(inst, "gpu1", true), g0(inst, "gpu0", true);
        printPair("F_gpu0_leads", pairChunks(g0, g1, sizes, false), true, pass);
    }
    {   // C: follower already holds images and plain (no device-address) memory
        RawDev g1(inst, "gpu1", true), g0(inst, "gpu0", true);
        std::vector<VkDeviceMemory> mems;
        std::vector<VkImage> imgs;
        for (int i = 0; i < 16; i++) mems.push_back(g0.plainAlloc(4 << 20, 0));
        for (int i = 0; i < 8; i++) {
            VkDeviceMemory m;
            imgs.push_back(g0.plainImage(1024, 1024, m));
            mems.push_back(m);
        }
        printPair("C_follower_has_images_and_plain_memory", pairChunks(g1, g0, sizes, false), true, pass);
        for (auto i : imgs) vkDestroyImage(g0.dev, i, nullptr);
        for (auto m : mems) vkFreeMemory(g0.dev, m, nullptr);
    }
    {   // D: follower holds ordinary DEVICE_ADDRESS memory (no capture/replay flag),
        //    16 x 4 MiB first, then one more 16 MiB before every pair -> expected to work
        RawDev g1(inst, "gpu1", true), g0(inst, "gpu0", true);
        std::vector<VkDeviceMemory> mems;
        for (int i = 0; i < 16; i++) mems.push_back(g0.plainAlloc(4 << 20, VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT));
        PairResult d;
        for (VkDeviceSize sz : sizes) {
            mems.push_back(g0.plainAlloc(16 << 20, VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT));
            PairResult one = pairChunks(g1, g0, {sz}, false);
            d.chunks += one.chunks; d.ok += one.ok; d.addrChecks += one.addrChecks; d.addrSame += one.addrSame;
            if (d.firstError.empty()) d.firstError = one.firstError;
        }
        printPair("D_follower_has_plain_device_address_memory_interleaved", d, true, pass);
        for (auto m : mems) if (m) vkFreeMemory(g0.dev, m, nullptr);
    }
    {   // G: follower holds its OWN capture/replay allocations (not replayed from the
        //    leader) = P0's failing case -> expected to fail; device must stay usable
        RawDev g1(inst, "gpu1", true), g0(inst, "gpu0", true);
        std::vector<VkDeviceMemory> mems;
        for (int i = 0; i < 16; i++)
            mems.push_back(g0.plainAlloc(4 << 20, VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT |
                                                      VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT));
        auto probe = [&]() {  // plain 4 MiB allocation on gpu0 (no flags)
            VkResult r;
            VkDeviceMemory m = g0.plainAlloc(4 << 20, 0, &r);
            if (m) vkFreeMemory(g0.dev, m, nullptr);
            return r;
        };
        VkResult before = probe();
        PairResult g = pairChunks(g1, g0, sizes, false);
        printPair("G_follower_has_own_capture_replay_memory", g, false, pass);
        VkResult afterFail = probe();
        VkResult afterFail2 = probe();
        for (auto m : mems) if (m) vkFreeMemory(g0.dev, m, nullptr);
        VkResult afterFree = probe();
        PairResult g2 = pairChunks(g1, g0, sizes, false);
        // the device must be usable again once the conflicting allocations are gone
        pass &= afterFree == VK_SUCCESS;
        printf("    \"G_plain_alloc_before_replay\": \"%s\", \"G_plain_alloc_after_failed_replay\": \"%s\", "
               "\"G_again\": \"%s\", \"G_plain_alloc_after_freeing\": \"%s\",\n",
               vkr(before), vkr(afterFail), vkr(afterFail2), vkr(afterFree));
        printPair("G_after_freeing_them", g2, true, pass);
    }
    {   // E: churn, up to 8 live pairs, 60 random allocs/frees, sizes 1-64 MiB
        RawDev g1(inst, "gpu1", true), g0(inst, "gpu0", true);
        std::mt19937 rng(1234);
        std::vector<link::PairedChunk> live;
        int tries = 0, ok = 0;
        std::string err;
        for (int i = 0; i < 60; i++) {
            if (live.size() >= 8 || (live.size() && rng() % 3 == 0)) {
                size_t k = rng() % live.size();
                link::freePairedChunk(g1.f, g0.f, live[k]);
                live.erase(live.begin() + k);
                continue;
            }
            link::PairedChunk c;
            link::PairedChunkInfo ci;
            ci.size = VkDeviceSize(1 + rng() % 64) << 20;
            std::string why;
            tries++;
            VkResult r = link::allocatePairedChunk(g1.f, g0.f, ci, c, &why);
            if (r == VK_SUCCESS) { ok++; live.push_back(c); }
            else if (err.empty()) err = std::string(vkr(r)) + " (" + why + ")";
        }
        for (auto& c : live) link::freePairedChunk(g1.f, g0.f, c);
        pass &= ok == tries;
        printf("    \"E_churn\": {\"allocs\": %d, \"paired_ok\": %d, \"first_error\": \"%s\"}\n  },\n", tries, ok, err.c_str());
    }

    // host heap: one mmap imported into both, sub-allocated; GPU1 writes, GPU0 copies, CPU checks
    {
        RawDev g1(inst, "gpu1", false), g0(inst, "gpu0", false);
        link::PairedHostHeap heap(g1.f, g0.f, 64ull << 20);
        auto A = heap.alloc(3 * (1 << 20) + 17, 256);
        auto B = heap.alloc(3 * (1 << 20) + 17, 256);
        auto C = heap.alloc(8 << 20, 65536);
        bool allocOk = A && B && C && B.offset >= A.offset + A.size && C.offset % 65536 == 0;
        const VkDeviceSize n = (A.size / 4) * 4;
        memset(B.cpu, 0, B.size);
        VkBuffer a1 = g1.bind(heap.memory(0), A.offset, n, 0, true);
        g1.run([&](VkCommandBuffer cb) { vkCmdFillBuffer(cb, a1, 0, n, 0xA1B2C3D4u); });
        VkBuffer a0 = g0.bind(heap.memory(1), A.offset, n, 0, true);
        VkBuffer b0 = g0.bind(heap.memory(1), B.offset, n, 0, true);
        g0.run([&](VkCommandBuffer cb) {
            VkBufferCopy c{0, 0, n};
            vkCmdCopyBuffer(cb, a0, b0, 1, &c);
        });
        uint64_t bad = 0;
        const uint32_t* pb = static_cast<const uint32_t*>(B.cpu);
        for (VkDeviceSize i = 0; i < n / 4; i++) bad += pb[i] != 0xA1B2C3D4u;
        vkDestroyBuffer(g1.dev, a1, nullptr);
        vkDestroyBuffer(g0.dev, a0, nullptr);
        vkDestroyBuffer(g0.dev, b0, nullptr);
        size_t used = heap.bytesUsed();
        heap.free(B);
        heap.free(A);
        heap.free(C);
        auto whole = heap.alloc(heap.bytes(), 1);  // free list fully coalesced?
        bool coalesced = bool(whole) && whole.offset == 0;
        heap.free(whole);
        bool ok = allocOk && bad == 0 && coalesced && heap.bytesUsed() == 0;
        pass &= ok;
        printf("  \"host_heap\": {\"bytes\": %zu, \"blocks\": 3, \"used_bytes\": %zu, \"gpu1_write_gpu0_copy_cpu_check_bad_words\": %llu, "
               "\"words\": %llu, \"coalesced_after_free\": %s, \"memory_type_gpu1\": %u, \"memory_type_gpu0\": %u, \"ok\": %s},\n",
               heap.bytes(), used, (unsigned long long)bad, (unsigned long long)(n / 4), coalesced ? "true" : "false",
               heap.memoryType(0), heap.memoryType(1), ok ? "true" : "false");
    }
    printf("  \"ok\": %s\n}\n", pass ? "true" : "false");
    return pass ? 0 : 3;
}

int cmdMemlock(const KV& kv) {
    core::Instance inst{core::Instance::Options{}};
    std::vector<size_t> mibs;
    {
        std::string s = kv.count("mib") ? kv.at("mib") : "16,64,256,1024,4096";
        size_t p = 0;
        while (p < s.size()) {
            size_t e = s.find(',', p);
            mibs.push_back(std::stoull(s.substr(p, e == std::string::npos ? std::string::npos : e - p)));
            if (e == std::string::npos) break;
            p = e + 1;
        }
    }
    rlimit rl{};
    getrlimit(RLIMIT_MEMLOCK, &rl);
    printf("{\n  \"test\": \"memlock\",\n  \"rlimit_memlock_soft_bytes\": %llu,\n  \"rlimit_memlock_hard_bytes\": %llu,\n",
           (unsigned long long)rl.rlim_cur, (unsigned long long)rl.rlim_max);

    // control: mlock() of 64 MiB of our own memory (expected to fail with an 8 MiB limit)
    {
        size_t sz = 64ull << 20;
        void* p = mmap(nullptr, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        int r = mlock(p, sz);
        int err = r ? errno : 0;
        if (!r) munlock(p, sz);
        munmap(p, sz);
        printf("  \"control_mlock_64MiB\": \"%s\",\n", r ? strerror(err) : "ok");
    }
    bool pass = true;
    printf("  \"imports\": [\n");
    for (size_t i = 0; i < mibs.size(); i++) {
        size_t mib = mibs[i];
        std::string err, vmPin = "?", vmLck = "?", mlocked = "?";
        double ms = 0;
        uint64_t bad = 0;
        bool ok = false;
        try {
            RawDev g1(inst, "gpu1", false), g0(inst, "gpu0", false);
            int64_t t0 = core::monotonicNs();
            link::PairedHostHeap heap(g1.f, g0.f, mib << 20);
            ms = (core::monotonicNs() - t0) / 1e6;
            vmPin = procField("/proc/self/status", "VmPin:");
            vmLck = procField("/proc/self/status", "VmLck:");
            mlocked = procField("/proc/meminfo", "Mlocked:");
            // use the LAST MiB: GPU1 fills it, GPU0 copies it to the first MiB, CPU checks
            const VkDeviceSize n = 1 << 20, last = heap.bytes() - n;
            memset(heap.base(), 0, n);
            VkBuffer f1 = g1.bind(heap.memory(0), last, n, 0, true);
            g1.run([&](VkCommandBuffer cb) { vkCmdFillBuffer(cb, f1, 0, n, 0x5A5A0000u + uint32_t(mib)); });
            VkBuffer s0 = g0.bind(heap.memory(1), last, n, 0, true);
            VkBuffer d0 = g0.bind(heap.memory(1), 0, n, 0, true);
            g0.run([&](VkCommandBuffer cb) {
                VkBufferCopy c{0, 0, n};
                vkCmdCopyBuffer(cb, s0, d0, 1, &c);
            });
            const uint32_t* p = static_cast<const uint32_t*>(heap.base());
            for (VkDeviceSize k = 0; k < n / 4; k++) bad += p[k] != 0x5A5A0000u + uint32_t(mib);
            vkDestroyBuffer(g1.dev, f1, nullptr);
            vkDestroyBuffer(g0.dev, s0, nullptr);
            vkDestroyBuffer(g0.dev, d0, nullptr);
            ok = bad == 0;
        } catch (const std::exception& e) {
            err = e.what();
        }
        pass &= ok;
        printf("    {\"mib\": %zu, \"imported_into_both\": %s, \"import_ms_both\": %.1f, \"bad_words\": %llu, \"VmPin\": \"%s\", "
               "\"VmLck\": \"%s\", \"meminfo_Mlocked\": \"%s\", \"error\": \"%s\"}%s\n",
               mib, ok ? "true" : "false", ms, (unsigned long long)bad, vmPin.c_str(), vmLck.c_str(), mlocked.c_str(),
               err.c_str(), i + 1 < mibs.size() ? "," : "");
    }
    printf("  ],\n  \"ok\": %s\n}\n", pass ? "true" : "false");
    return pass ? 0 : 3;
}
