// Open2GPU P0 link test: host memory -> one GPU's own memory ("copy-in").
// SPDX-License-Identifier: MIT
//
// The upload a frame rendered on GPU1 needs: what the game writes in host
// memory (textures, vertex and constant data) copied into GPU1's memory over
// GPU1's own PCIe link. The P0 matrix measured GPU1's copy-out and GPU0's
// copy-in; this is the missing direction (host -> GPU1).
//
// One host region, imported into the device (VK_EXT_external_memory_host) as
// one buffer, holds `slots` upload slots and as many read-back slots. Each
// copy is one vkCmdCopyBuffer from an upload slot into a device-local buffer
// of that slot (memory the host cannot map), with up to `slots` copies in
// flight. Every `verifyEvery`-th copy writes a byte pattern into its upload
// slot first and copies the device buffer back into its read-back slot after
// the upload (in the same submit, timed apart), and the host checks it.
//
// Timing: GPU timestamps around the upload copy when the queue has them (the
// copy alone); always the wall time of the whole run (first submit to the
// last fence seen) and, per copy, submit to fence seen on the CPU. With a
// link reader, the GPU's link generation at each submit and when the copy is
// seen done.
//
// Output (copyInJson, copyInCsv): copyin.json (format o2g-copyin, version 1,
// direction host_to_gpu1) and copyin.csv (one row per copy: rep, size_bytes,
// copy_ms (GPU timestamps; empty without them), cpu_ms, gen_at_submit,
// gen_after_copy (empty: not read), checked, bad_bytes).
//
// Self-contained: Vulkan through a table of device functions (vkGetDeviceProcAddr),
// host memory from the caller, no other part of the link test. The link test
// runs it on GPU1 (linktest copyin); its fake-driver test runs it on the test
// driver (copyin_test.cpp).
#pragma once

#include <vulkan/vulkan.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace o2g::linktest {

struct CopyInVk {
    PFN_vkCreateBuffer CreateBuffer = nullptr;
    PFN_vkDestroyBuffer DestroyBuffer = nullptr;
    PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements = nullptr;
    PFN_vkAllocateMemory AllocateMemory = nullptr;
    PFN_vkFreeMemory FreeMemory = nullptr;
    PFN_vkBindBufferMemory BindBufferMemory = nullptr;
    PFN_vkGetMemoryHostPointerPropertiesEXT GetMemoryHostPointerPropertiesEXT = nullptr;
    PFN_vkCreateCommandPool CreateCommandPool = nullptr;
    PFN_vkDestroyCommandPool DestroyCommandPool = nullptr;
    PFN_vkAllocateCommandBuffers AllocateCommandBuffers = nullptr;
    PFN_vkBeginCommandBuffer BeginCommandBuffer = nullptr;
    PFN_vkEndCommandBuffer EndCommandBuffer = nullptr;
    PFN_vkCmdCopyBuffer CmdCopyBuffer = nullptr;
    PFN_vkCmdPipelineBarrier CmdPipelineBarrier = nullptr;
    PFN_vkCreateFence CreateFence = nullptr;
    PFN_vkDestroyFence DestroyFence = nullptr;
    PFN_vkWaitForFences WaitForFences = nullptr;
    PFN_vkResetFences ResetFences = nullptr;
    PFN_vkQueueSubmit QueueSubmit = nullptr;
    PFN_vkDeviceWaitIdle DeviceWaitIdle = nullptr;
    // GPU timing only (the queue has timestamps):
    PFN_vkCreateQueryPool CreateQueryPool = nullptr;
    PFN_vkDestroyQueryPool DestroyQueryPool = nullptr;
    PFN_vkCmdResetQueryPool CmdResetQueryPool = nullptr;
    PFN_vkCmdWriteTimestamp CmdWriteTimestamp = nullptr;
    PFN_vkGetQueryPoolResults GetQueryPoolResults = nullptr;

    bool timing() const {
        return CreateQueryPool && DestroyQueryPool && CmdResetQueryPool && CmdWriteTimestamp && GetQueryPoolResults;
    }
};

// Loads the table; returns the first missing function the copy needs ("" when complete).
inline std::string loadCopyInVk(CopyInVk& v, PFN_vkGetDeviceProcAddr gdpa, VkDevice dev) {
    std::string missing;
#define O2G_CI_LOAD(name, required)                                                           \
    v.name = reinterpret_cast<PFN_vk##name>(gdpa(dev, "vk" #name));                          \
    if (!v.name && (required) && missing.empty()) missing = "vk" #name;
    O2G_CI_LOAD(CreateBuffer, true)
    O2G_CI_LOAD(DestroyBuffer, true)
    O2G_CI_LOAD(GetBufferMemoryRequirements, true)
    O2G_CI_LOAD(AllocateMemory, true)
    O2G_CI_LOAD(FreeMemory, true)
    O2G_CI_LOAD(BindBufferMemory, true)
    O2G_CI_LOAD(GetMemoryHostPointerPropertiesEXT, true)
    O2G_CI_LOAD(CreateCommandPool, true)
    O2G_CI_LOAD(DestroyCommandPool, true)
    O2G_CI_LOAD(AllocateCommandBuffers, true)
    O2G_CI_LOAD(BeginCommandBuffer, true)
    O2G_CI_LOAD(EndCommandBuffer, true)
    O2G_CI_LOAD(CmdCopyBuffer, true)
    O2G_CI_LOAD(CmdPipelineBarrier, true)
    O2G_CI_LOAD(CreateFence, true)
    O2G_CI_LOAD(DestroyFence, true)
    O2G_CI_LOAD(WaitForFences, true)
    O2G_CI_LOAD(ResetFences, true)
    O2G_CI_LOAD(QueueSubmit, true)
    O2G_CI_LOAD(DeviceWaitIdle, true)
    O2G_CI_LOAD(CreateQueryPool, false)
    O2G_CI_LOAD(DestroyQueryPool, false)
    O2G_CI_LOAD(CmdResetQueryPool, false)
    O2G_CI_LOAD(CmdWriteTimestamp, false)
    O2G_CI_LOAD(GetQueryPoolResults, false)
#undef O2G_CI_LOAD
    return missing;
}

struct CopyInOptions {
    uint64_t bytes = 2560ull * 1440 * 4;  // one copy (default: one 2560x1440 RGBA8 frame's worth)
    uint32_t slots = 2;                   // copies in flight (1..3)
    double seconds = 4;                   // run length (0 < s <= 20)
    uint32_t verifyEvery = 32;            // every Nth copy is checked (0: none)
    double rateHz = 0;                    // copies per second (0: back to back)
    uint64_t maxCopies = 0;               // stop after this many (0: no limit; tests)
    std::function<bool()> stop;           // asked before every 16th copy: true ends the run (not ok)
    std::function<int()> linkGen;         // the link generation now (1..5, 0: unknown); asked at each
                                          // submit and when each copy is seen done (none: not read)
};

// "" when the options are usable, else what is wrong.
inline std::string checkCopyInOptions(const CopyInOptions& o) {
    if (o.bytes < 4096 || o.bytes > (64ull << 20) || o.bytes % 4) return "bytes must be 4096..67108864 and a multiple of 4";
    if (o.slots < 1 || o.slots > 3) return "slots must be 1..3";
    if (!(o.seconds > 0) || o.seconds > 20) return "seconds must be above 0 and at most 20";
    if (o.verifyEvery > 1000000) return "verify-every must be 0..1000000";
    if (!(o.rateHz >= 0) || o.rateHz > 1000) return "rate must be 0..1000";
    return "";
}

// "65536,1048576,14745600" -> sizes (1..8 of them, each a valid --bytes); the
// whole run (seconds per size times the sizes) at most 20 s. "" when usable.
inline std::string parseCopyInSizes(const std::string& text, double secondsPerSize, std::vector<uint64_t>& out) {
    out.clear();
    size_t at = 0;
    while (at <= text.size()) {
        const size_t end = std::min(text.find(',', at), text.size());
        const std::string t = text.substr(at, end - at);
        if (t.empty() || t.size() > 9 || t.find_first_not_of("0123456789") != std::string::npos)
            return "sizes: \"" + t + "\" is not a whole number of bytes";
        CopyInOptions o;
        o.bytes = std::stoull(t);
        const std::string bad = checkCopyInOptions(o);
        if (!bad.empty()) return "sizes: " + bad;
        out.push_back(o.bytes);
        if (out.size() > 8) return "sizes: at most 8";
        at = end + 1;
    }
    if (out.empty()) return "sizes: none given";
    if (secondsPerSize * double(out.size()) > 20.0 + 1e-9) return "sizes x seconds must be at most 20 s";
    return "";
}

// One slot's size in the host region (a copy rounded up to the import alignment).
inline uint64_t copyInStride(const CopyInOptions& o, uint64_t align) {
    align = std::max<uint64_t>(align, 4096);
    return (o.bytes + align - 1) / align * align;
}
// The host region the caller provides: `slots` upload slots, then `slots` read-back slots.
inline uint64_t copyInHostBytes(const CopyInOptions& o, uint64_t align) { return 2ull * o.slots * copyInStride(o, align); }

// The byte pattern of a checked copy (the link test's pattern: 32-bit words of a hash).
inline uint32_t copyInHash(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16;
    return x;
}
inline void copyInFill(void* dst, uint64_t bytes, uint32_t seed) {
    uint32_t* p = static_cast<uint32_t*>(dst);
    for (uint64_t i = 0; i < bytes / 4; i++) p[i] = copyInHash(uint32_t(i) ^ (seed * 0x85ebca6bU));
}
// Bad bytes (counted per 32-bit word: 4 each); first bad byte offset in *first (-1: none).
inline uint64_t copyInCheck(const void* src, uint64_t bytes, uint32_t seed, int64_t* first) {
    const uint32_t* p = static_cast<const uint32_t*>(src);
    uint64_t bad = 0;
    *first = -1;
    for (uint64_t i = 0; i < bytes / 4; i++)
        if (p[i] != copyInHash(uint32_t(i) ^ (seed * 0x85ebca6bU))) {
            if (*first < 0) *first = int64_t(i * 4);
            bad += 4;
        }
    return bad;
}

// The device buffers' memory type: device-local that the host cannot map (the
// GPU's own VRAM, not its BAR window) when there is one, else any device-local
// one; ~0u: none.
inline uint32_t copyInDeviceMemType(const VkPhysicalDeviceMemoryProperties& mem, uint32_t bits) {
    for (int pass = 0; pass < 2; pass++)
        for (uint32_t t = 0; t < mem.memoryTypeCount && t < 32; t++) {
            const VkMemoryPropertyFlags f = mem.memoryTypes[t].propertyFlags;
            if (!(bits & (1u << t)) || !(f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) continue;
            if (pass == 0 && (f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) continue;
            return t;
        }
    return ~0u;
}

struct CopyInDevice {
    VkDevice dev = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkPhysicalDeviceMemoryProperties mem{};
    uint32_t timestampValidBits = 0;  // of the queue's family (0: no GPU timing)
    double timestampPeriodNs = 1.0;
};

// One finished copy.
struct CopyInRec {
    uint64_t rep = 0;         // its number in the run
    double gpuMs = NAN;       // the upload copy alone (GPU timestamps; NaN: none)
    double cpuMs = 0;         // submit to fence seen
    int genAtSubmit = 0;      // link generation (0: not read)
    int genAfter = 0;
    bool checked = false;
    uint64_t badBytes = 0;
};

struct CopyInResult {
    bool ok = false;
    std::string error;          // what failed (a Vulkan call and its result, or a refused option)
    uint32_t hostMemType = ~0u, deviceMemType = ~0u;
    VkMemoryPropertyFlags hostMemFlags = 0, deviceMemFlags = 0;
    uint64_t copies = 0;        // finished copies
    uint64_t verified = 0;      // checked copies
    uint64_t badCopies = 0, badBytes = 0;
    int64_t firstBadCopy = -1, firstBadOffset = -1;
    bool stopped = false;       // `stop` said so: the run ended early
    double wallSeconds = 0;     // first submit to the last fence seen
    double wallGBps = 0;        // copies * bytes / wallSeconds (10^9 bytes per second)
    bool gpuTimed = false;      // the queue has timestamps
    uint64_t gpuMissing = 0;    // copies whose timestamps were not available
    std::vector<double> gpuMs;  // per copy: the upload copy alone (GPU timestamps)
    std::vector<double> cpuMs;  // per copy: submit to fence seen (with the read-back on checked copies)
    std::vector<CopyInRec> recs;  // per copy, in finishing order
};

// Runs the copies. `host` is the caller's region of copyInHostBytes(o, align)
// bytes, `align`-aligned (align: the device's minImportedHostPointerAlignment,
// at least 4096). The table must be complete (loadCopyInVk returned "").
// Never throws; frees everything it made.
inline CopyInResult runCopyIn(const CopyInVk& v, const CopyInDevice& d, const CopyInOptions& o, void* host,
                              uint64_t align) {
    CopyInResult r;
    r.error = checkCopyInOptions(o);
    if (!r.error.empty()) return r;
    align = std::max<uint64_t>(align, 4096);
    if (!host || reinterpret_cast<uintptr_t>(host) % align) {
        r.error = "host region missing or not aligned";
        return r;
    }
    const uint64_t stride = copyInStride(o, align), hostBytes = copyInHostBytes(o, align);
    const uint32_t S = o.slots;
    auto fail = [&](const char* what, VkResult res) {
        if (r.error.empty()) r.error = std::string(what) + " -> " + std::to_string(int(res));
    };

    VkBuffer hostBuf = VK_NULL_HANDLE;
    VkDeviceMemory hostMem = VK_NULL_HANDLE;
    std::vector<VkBuffer> devBuf(S, VK_NULL_HANDLE);
    std::vector<VkDeviceMemory> devMem(S, VK_NULL_HANDLE);
    VkCommandPool pool = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer> cb(S, VK_NULL_HANDLE);
    std::vector<VkFence> fence(S, VK_NULL_HANDLE);
    std::vector<VkQueryPool> qp(S, VK_NULL_HANDLE);
    const bool timed = d.timestampValidBits > 0 && v.timing();
    r.gpuTimed = timed;

    auto run = [&]() -> bool {
        VkResult res;
        // the host region as one buffer
        VkExternalMemoryBufferCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, nullptr,
                                             VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &ext, 0, hostBytes,
                              VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                              VK_SHARING_MODE_EXCLUSIVE, 0, nullptr};
        if ((res = v.CreateBuffer(d.dev, &bi, nullptr, &hostBuf)) != VK_SUCCESS) return fail("vkCreateBuffer(host)", res), false;
        VkMemoryHostPointerPropertiesEXT hp{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
        if ((res = v.GetMemoryHostPointerPropertiesEXT(d.dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT,
                                                       host, &hp)) != VK_SUCCESS)
            return fail("vkGetMemoryHostPointerPropertiesEXT", res), false;
        VkMemoryRequirements req{};
        v.GetBufferMemoryRequirements(d.dev, hostBuf, &req);
        const uint32_t hostBits = hp.memoryTypeBits & req.memoryTypeBits;
        for (uint32_t t = 0; t < d.mem.memoryTypeCount; t++)
            if (hostBits & (1u << t)) { r.hostMemType = t; break; }
        if (r.hostMemType == ~0u) return r.error = "no memory type for the host import", false;
        r.hostMemFlags = d.mem.memoryTypes[r.hostMemType].propertyFlags;
        VkImportMemoryHostPointerInfoEXT imp{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, nullptr,
                                             VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, host};
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp, hostBytes, r.hostMemType};
        if ((res = v.AllocateMemory(d.dev, &ai, nullptr, &hostMem)) != VK_SUCCESS) return fail("vkAllocateMemory(host import)", res), false;
        if ((res = v.BindBufferMemory(d.dev, hostBuf, hostMem, 0)) != VK_SUCCESS) return fail("vkBindBufferMemory(host)", res), false;

        // the device-local buffers (preferably memory the host cannot map: the GPU's own VRAM)
        for (uint32_t k = 0; k < S; k++) {
            VkBufferCreateInfo di{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, o.bytes,
                                  VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                  VK_SHARING_MODE_EXCLUSIVE, 0, nullptr};
            if ((res = v.CreateBuffer(d.dev, &di, nullptr, &devBuf[k])) != VK_SUCCESS) return fail("vkCreateBuffer(device)", res), false;
            VkMemoryRequirements dr{};
            v.GetBufferMemoryRequirements(d.dev, devBuf[k], &dr);
            if (r.deviceMemType == ~0u) {
                r.deviceMemType = copyInDeviceMemType(d.mem, dr.memoryTypeBits);
                if (r.deviceMemType == ~0u) return r.error = "no device-local memory type", false;
                r.deviceMemFlags = d.mem.memoryTypes[r.deviceMemType].propertyFlags;
            }
            VkMemoryAllocateInfo da{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, dr.size, r.deviceMemType};
            if ((res = v.AllocateMemory(d.dev, &da, nullptr, &devMem[k])) != VK_SUCCESS) return fail("vkAllocateMemory(device)", res), false;
            if ((res = v.BindBufferMemory(d.dev, devBuf[k], devMem[k], 0)) != VK_SUCCESS) return fail("vkBindBufferMemory(device)", res), false;
        }

        VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                                    VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, d.family};
        if ((res = v.CreateCommandPool(d.dev, &pci, nullptr, &pool)) != VK_SUCCESS) return fail("vkCreateCommandPool", res), false;
        VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool,
                                        VK_COMMAND_BUFFER_LEVEL_PRIMARY, S};
        if ((res = v.AllocateCommandBuffers(d.dev, &cai, cb.data())) != VK_SUCCESS) return fail("vkAllocateCommandBuffers", res), false;
        VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
        for (uint32_t k = 0; k < S; k++)
            if ((res = v.CreateFence(d.dev, &fci, nullptr, &fence[k])) != VK_SUCCESS) return fail("vkCreateFence", res), false;
        if (timed)
            for (uint32_t k = 0; k < S; k++) {
                VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0, VK_QUERY_TYPE_TIMESTAMP, 2, 0};
                if ((res = v.CreateQueryPool(d.dev, &qi, nullptr, &qp[k])) != VK_SUCCESS) return fail("vkCreateQueryPool", res), false;
            }

        using Clock = std::chrono::steady_clock;
        auto secSince = [](Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double>(b - a).count(); };
        std::vector<bool> pending(S, false), checkIt(S, false);
        std::vector<uint64_t> copyNo(S, 0);
        std::vector<Clock::time_point> submitAt(S);
        std::vector<int> genAt(S, 0);
        const uint64_t mask = d.timestampValidBits >= 64 ? ~0ull : ((1ull << d.timestampValidBits) - 1);
        Clock::time_point lastSeen;
        // a finished copy: times, and the check of a checked one
        auto collect = [&](uint32_t k) -> bool {
            VkResult w = v.WaitForFences(d.dev, 1, &fence[k], VK_TRUE, 5000000000ull);
            if (w != VK_SUCCESS) return fail("vkWaitForFences", w), false;
            lastSeen = Clock::now();
            pending[k] = false;
            r.copies++;
            CopyInRec rec;
            rec.rep = copyNo[k];
            rec.genAtSubmit = genAt[k];
            rec.genAfter = o.linkGen ? o.linkGen() : 0;
            rec.cpuMs = secSince(submitAt[k], lastSeen) * 1e3;
            r.cpuMs.push_back(rec.cpuMs);
            if (timed) {
                uint64_t ts[2] = {0, 0};
                if (v.GetQueryPoolResults(d.dev, qp[k], 0, 2, sizeof ts, ts, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
                    rec.gpuMs = double((ts[1] - ts[0]) & mask) * d.timestampPeriodNs / 1e6;
                    r.gpuMs.push_back(rec.gpuMs);
                } else {
                    r.gpuMissing++;
                }
            }
            rec.checked = checkIt[k];
            if (checkIt[k]) {
                int64_t first = -1;
                const uint64_t bad = copyInCheck(static_cast<uint8_t*>(host) + (S + k) * stride, o.bytes,
                                                 uint32_t(copyNo[k]), &first);
                rec.badBytes = bad;
                r.verified++;
                if (bad) {
                    r.badCopies++;
                    r.badBytes += bad;
                    if (r.firstBadCopy < 0) r.firstBadCopy = int64_t(copyNo[k]), r.firstBadOffset = first;
                }
            }
            r.recs.push_back(rec);
            return true;
        };

        const Clock::time_point t0 = Clock::now();
        lastSeen = t0;
        for (uint64_t i = 0;; i++) {
            if (o.maxCopies && i >= o.maxCopies) break;
            if (i > 0 && secSince(t0, Clock::now()) >= o.seconds) break;
            if (o.stop && i % 16 == 0 && o.stop()) {
                r.stopped = true;
                break;
            }
            const uint32_t k = uint32_t(i % S);
            if (pending[k] && !collect(k)) return false;
            if (o.rateHz > 0) {
                const Clock::time_point due = t0 + std::chrono::duration_cast<Clock::duration>(
                                                       std::chrono::duration<double>(double(i) / o.rateHz));
                std::this_thread::sleep_until(due);
            }
            const bool check = o.verifyEvery && i % o.verifyEvery == 0;
            uint8_t* up = static_cast<uint8_t*>(host) + k * stride;
            if (check)
                copyInFill(up, o.bytes, uint32_t(i));
            else
                std::memcpy(up, &i, sizeof i);  // the host writes every upload (a little)
            if ((res = v.ResetFences(d.dev, 1, &fence[k])) != VK_SUCCESS) return fail("vkResetFences", res), false;
            VkCommandBufferBeginInfo bb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                        VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
            if ((res = v.BeginCommandBuffer(cb[k], &bb)) != VK_SUCCESS) return fail("vkBeginCommandBuffer", res), false;
            if (timed) {
                v.CmdResetQueryPool(cb[k], qp[k], 0, 2);
                v.CmdWriteTimestamp(cb[k], VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, qp[k], 0);
            }
            VkBufferCopy in{k * stride, 0, o.bytes};
            v.CmdCopyBuffer(cb[k], hostBuf, devBuf[k], 1, &in);
            if (timed) v.CmdWriteTimestamp(cb[k], VK_PIPELINE_STAGE_TRANSFER_BIT, qp[k], 1);
            if (check) {  // device buffer -> read-back slot, then visible to the host
                VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT,
                                   VK_ACCESS_TRANSFER_READ_BIT};
                v.CmdPipelineBarrier(cb[k], VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb,
                                     0, nullptr, 0, nullptr);
                VkBufferCopy back{0, (S + k) * stride, o.bytes};
                v.CmdCopyBuffer(cb[k], devBuf[k], hostBuf, 1, &back);
                VkMemoryBarrier hb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT,
                                   VK_ACCESS_HOST_READ_BIT};
                v.CmdPipelineBarrier(cb[k], VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &hb, 0,
                                     nullptr, 0, nullptr);
            }
            if ((res = v.EndCommandBuffer(cb[k])) != VK_SUCCESS) return fail("vkEndCommandBuffer", res), false;
            VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cb[k], 0, nullptr};
            genAt[k] = o.linkGen ? o.linkGen() : 0;
            submitAt[k] = Clock::now();
            if ((res = v.QueueSubmit(d.queue, 1, &si, fence[k])) != VK_SUCCESS) return fail("vkQueueSubmit", res), false;
            pending[k] = true;
            checkIt[k] = check;
            copyNo[k] = i;
        }
        // the copies still in flight, oldest first
        uint64_t oldest = ~0ull;
        uint32_t first = 0;
        for (uint32_t k = 0; k < S; k++)
            if (pending[k] && copyNo[k] < oldest) oldest = copyNo[k], first = k;
        for (uint32_t n = 0; n < S; n++) {
            const uint32_t k = (first + n) % S;
            if (pending[k] && !collect(k)) return false;
        }
        r.wallSeconds = secSince(t0, lastSeen);
        r.wallGBps = r.wallSeconds > 0 ? double(r.copies) * double(o.bytes) / r.wallSeconds / 1e9 : 0;
        return true;
    };

    const bool ran = run();
    if (v.DeviceWaitIdle) v.DeviceWaitIdle(d.dev);
    for (uint32_t k = 0; k < S; k++) {
        if (qp[k]) v.DestroyQueryPool(d.dev, qp[k], nullptr);
        if (fence[k]) v.DestroyFence(d.dev, fence[k], nullptr);
        if (devBuf[k]) v.DestroyBuffer(d.dev, devBuf[k], nullptr);
        if (devMem[k]) v.FreeMemory(d.dev, devMem[k], nullptr);
    }
    if (pool) v.DestroyCommandPool(d.dev, pool, nullptr);
    if (hostBuf) v.DestroyBuffer(d.dev, hostBuf, nullptr);
    if (hostMem) v.FreeMemory(d.dev, hostMem, nullptr);
    if (ran && r.stopped && r.error.empty()) r.error = "stopped (the stop check said so)";
    r.ok = ran && r.error.empty() && r.badCopies == 0 && r.copies > 0;
    if (ran && r.badCopies && r.error.empty())
        r.error = "copy check failed: " + std::to_string(r.badCopies) + " of " + std::to_string(r.verified) + " checked copies";
    return r;
}


// ---- output: copyin.json and copyin.csv ------------------------------------

// One run: one or more copy sizes, one after the other.
struct CopyInRun {
    std::vector<uint64_t> sizes;          // bytes per copy, in run order
    std::vector<CopyInResult> results;    // one per size that ran
    CopyInOptions options;                // slots, seconds (per size), rate, checks
    std::string queue = "copy";           // copy | gfx
    bool linkRead = false;                // link generation read per copy
    uint64_t linkReads = 0;               // sysfs files opened for it
    int linkWidth = 0;                    // the link's width at the start (0: unknown)
    std::string linkSource;               // where the generations came from ("" when not read)
    bool simulated = false;               // the test driver (not a GPU)
    std::string refusal;                  // the run was refused before it started (why)
    std::string error;                    // a failure outside the copies (opening the GPU, ...)
};

// --stop-file: one file or several, comma-separated (the GPU stop flag, and
// the flag that the second GPU is handed to a virtual machine). Empty names
// are skipped.
inline std::vector<std::string> splitCopyInStopFiles(const std::string& text) {
    std::vector<std::string> out;
    size_t p = 0;
    while (p <= text.size()) {
        size_t q = text.find(',', p);
        if (q == std::string::npos) q = text.size();
        if (q > p) out.push_back(text.substr(p, q - p));
        p = q + 1;
    }
    return out;
}

// The first of those files that exists ("" when none does).
inline std::string firstCopyInStopFile(const std::vector<std::string>& files,
                                       const std::function<bool(const std::string&)>& exists) {
    for (const std::string& f : files)
        if (exists(f)) return f;
    return "";
}

// The GPU list has fewer than two GPUs (the context's "need 2 GPUs" error):
// copyin copies into the second GPU, so the run is refused, not failed. ""
// for any other error.
inline std::string copyInGpuCountRefusal(const std::string& contextError) {
    if (contextError.rfind("need 2 GPUs", 0) != 0) return "";
    return "refused: copyin copies into the second GPU and fewer than two are visible (" + contextError + ")";
}

inline bool copyInRunOk(const CopyInRun& run) {
    if (!run.refusal.empty() || !run.error.empty() || run.results.size() != run.sizes.size() || run.sizes.empty())
        return false;
    for (const CopyInResult& r : run.results)
        if (!r.ok) return false;
    return true;
}

inline std::string copyInMemFlags(VkMemoryPropertyFlags f) {
    std::string s;
    auto add = [&](VkMemoryPropertyFlags b, const char* n) {
        if (f & b) s += (s.empty() ? "" : "|") + std::string(n);
    };
    add(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, "DEVICE_LOCAL");
    add(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, "HOST_VISIBLE");
    add(VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, "HOST_COHERENT");
    add(VK_MEMORY_PROPERTY_HOST_CACHED_BIT, "HOST_CACHED");
    return s;
}

namespace copyin_detail {
inline std::string num(double v, const char* fmt = "%.6g") {
    if (!std::isfinite(v)) return "null";
    char b[64];
    std::snprintf(b, sizeof b, fmt, v);
    return b;
}
inline std::string str(const std::string& v) {
    std::string o = "\"";
    for (char c : v) {
        if (c == '"' || c == '\\') o += '\\', o += c;
        else if (c == '\n') o += "\\n";
        else if (static_cast<unsigned char>(c) < 0x20) o += ' ';
        else o += c;
    }
    return o + "\"";
}
inline double pct(std::vector<double> v, double q) {
    if (v.empty()) return NAN;
    std::sort(v.begin(), v.end());
    const double idx = q * double(v.size() - 1);
    const size_t lo = size_t(idx), hi = std::min(lo + 1, v.size() - 1);
    return v[lo] + (v[hi] - v[lo]) * (idx - double(lo));
}
}  // namespace copyin_detail

// copyin.json (format o2g-copyin, version 1).
inline std::string copyInJson(const CopyInRun& run) {
    using namespace copyin_detail;
    const CopyInOptions& o = run.options;
    uint64_t copies = 0, bad = 0, verified = 0;
    bool stopped = false;
    for (const CopyInResult& r : run.results) copies += r.copies, bad += r.badCopies, verified += r.verified, stopped |= r.stopped;
    std::string refusal = run.refusal;
    if (refusal.empty() && stopped) refusal = "stopped during the run (the stop file appeared)";
    std::string j = "{\n";
    j += "  \"format\": \"o2g-copyin\",\n  \"version\": 1,\n  \"direction\": \"host_to_gpu1\",\n";
    j += std::string("  \"simulated\": ") + (run.simulated ? "true" : "false") + ",\n";
    j += std::string("  \"ok\": ") + (copyInRunOk(run) ? "true" : "false") + ",\n";
    std::string err = run.error;
    for (const CopyInResult& r : run.results)
        if (err.empty() && !r.error.empty()) err = r.error;
    if (err.empty() && !run.refusal.empty()) err = run.refusal;
    j += "  \"error\": " + (err.empty() ? std::string("null") : str(err)) + ",\n";
    j += std::string("  \"safety\": {\"ok\": ") + (refusal.empty() ? "true" : "false") + ", \"refusal\": " + str(refusal) + "},\n";
    j += "  \"nvml\": {\"gpu1_interval_ms\": 0, \"calls\": 0},\n";
    j += "  \"link\": {\"width\": " + (run.linkWidth > 0 ? std::to_string(run.linkWidth) : std::string("null")) +
         ", \"per_copy\": " + (run.linkRead ? "true" : "false") + ", \"reads\": " + std::to_string(run.linkReads) +
         ", \"source\": " + (run.linkSource.empty() ? std::string("null") : str(run.linkSource)) + "},\n";
    j += "  \"config\": {\"sizes\": [";
    for (size_t i = 0; i < run.sizes.size(); i++) j += (i ? ", " : "") + std::to_string(run.sizes[i]);
    j += "], \"seconds_per_size\": " + num(o.seconds) + ", \"slots\": " + std::to_string(o.slots) +
         ", \"rate_target\": " + num(o.rateHz) + ", \"verify_every\": " + std::to_string(o.verifyEvery) +
         ", \"queue\": " + str(run.queue) + "},\n";
    bool timed = false;
    for (const CopyInResult& r : run.results) timed |= r.gpuTimed;
    j += std::string("  \"timing\": ") + (timed ? "\"gpu\"" : "\"cpu\"") + ",\n";
    j += "  \"copies\": " + std::to_string(copies) + ",\n  \"verified\": " + std::to_string(verified) +
         ",\n  \"bad_copies\": " + std::to_string(bad) + ",\n";
    j += std::string("  \"stopped\": ") + (stopped ? "true" : "false") + ",\n";
    j += "  \"per_size\": [";
    for (size_t i = 0; i < run.results.size(); i++) {
        const CopyInResult& r = run.results[i];
        const double size = double(run.sizes[i]);
        const double g50 = pct(r.gpuMs, 0.5);
        j += std::string(i ? "," : "") + "\n    {\"bytes\": " + std::to_string(run.sizes[i]) +
             ", \"ok\": " + (r.ok ? "true" : "false") + ", \"copies\": " + std::to_string(r.copies) +
             ", \"verified\": " + std::to_string(r.verified) + ", \"bad_copies\": " + std::to_string(r.badCopies) +
             ", \"bad_bytes\": " + std::to_string(r.badBytes) + ", \"wall_s\": " + num(r.wallSeconds) +
             ", \"wall_gbps\": " + num(r.wallGBps) + ", \"gpu_ms_p50\": " + num(g50) +
             ", \"gpu_ms_p95\": " + num(pct(r.gpuMs, 0.95)) + ", \"gpu_ms_max\": " + num(pct(r.gpuMs, 1.0)) +
             ", \"gpu_gbps_p50\": " + num(g50 > 0 ? size / (g50 * 1e6) : NAN) +
             ", \"gpu_timestamps_missing\": " + std::to_string(r.gpuMissing) +
             ", \"cpu_ms_p50\": " + num(pct(r.cpuMs, 0.5)) + ", \"cpu_ms_p95\": " + num(pct(r.cpuMs, 0.95)) +
             ", \"host_mem_flags\": " + str(copyInMemFlags(r.hostMemFlags)) +
             ", \"device_mem_flags\": " + str(copyInMemFlags(r.deviceMemFlags)) +
             ", \"error\": " + (r.error.empty() ? std::string("null") : str(r.error)) + "}";
    }
    j += run.results.empty() ? "]\n}\n" : "\n  ]\n}\n";
    return j;
}

// copyin.csv: one row per copy, every size of the run.
inline std::string copyInCsv(const CopyInRun& run) {
    using copyin_detail::num;
    std::string c = "rep,size_bytes,copy_ms,cpu_ms,gen_at_submit,gen_after_copy,checked,bad_bytes\n";
    for (size_t i = 0; i < run.results.size(); i++)
        for (const CopyInRec& r : run.results[i].recs) {
            c += std::to_string(r.rep) + "," + std::to_string(run.sizes[i]) + ",";
            c += (std::isfinite(r.gpuMs) ? num(r.gpuMs, "%.9g") : std::string()) + ",";
            c += num(r.cpuMs, "%.9g") + ",";
            c += (r.genAtSubmit > 0 ? std::to_string(r.genAtSubmit) : std::string()) + ",";
            c += (r.genAfter > 0 ? std::to_string(r.genAfter) : std::string()) + ",";
            c += std::string(r.checked ? "1" : "0") + "," + std::to_string(r.badBytes) + "\n";
        }
    return c;
}

}  // namespace o2g::linktest
