// M2: cross-device import matrix. Each case is meant to run in a fresh
// process (see run_p0.sh). SPDX-License-Identifier: MIT
#include "common.h"

#include <sys/mman.h>
#include <unistd.h>

#include <cstring>

namespace lt {

using namespace o2g;

static const VkDeviceSize kSize = 16ull << 20;  // 16 MiB per test buffer

// Upload 'seed' pattern into dst (device buffer) through a host-visible staging buffer.
static void uploadPattern(Gpu& g, VkBuffer dst, VkDeviceSize dstOff, VkDeviceSize size, uint32_t seed) {
    Buffer st = createBuffer(g, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    fillPattern(st.map, size_t(size), seed);
    submitOnce(g, g.xferQ, g.xferFam, [&](VkCommandBuffer cb) {
        VkBufferCopy c{0, dstOff, size};
        vkCmdCopyBuffer(cb, st.buf, dst, 1, &c);
    });
    destroyBuffer(g, st);
}

static void copyBuf(Gpu& g, VkBuffer src, VkDeviceSize srcOff, VkBuffer dst, VkDeviceSize dstOff, VkDeviceSize size,
                    bool hostBarrier) {
    submitOnce(g, g.xferQ, g.xferFam, [&](VkCommandBuffer cb) {
        VkBufferCopy c{srcOff, dstOff, size};
        vkCmdCopyBuffer(cb, src, dst, 1, &c);
        if (hostBarrier) {
            VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT,
                               VK_ACCESS_HOST_READ_BIT};
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0,
                                 nullptr, 0, nullptr);
        }
    });
}

// Device-local buffer readback into a fresh host buffer, then compare.
static J readAndCheck(Gpu& g, VkBuffer src, VkDeviceSize size, uint32_t seed) {
    Buffer rb = createBuffer(g, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    copyBuf(g, src, 0, rb.buf, 0, size, true);
    invalidate(g, rb);
    int64_t first = -1;
    uint64_t bad = checkPattern(rb.map, size_t(size), seed, &first);
    destroyBuffer(g, rb);
    return J::obj().set("bytes", (long long)size).set("bad_words", (long long)bad).set("first_bad_byte", (long long)first)
        .set("match", bad == 0);
}

// After a case, can both devices still allocate normally?
static J laterAllocs(Context& ctx) {
    J j = J::obj();
    for (auto& g : ctx.gpus) {
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, 64ull << 20,
                                 g.findMemType(~0u, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
        VkDeviceMemory m = VK_NULL_HANDLE;
        VkResult r = vkAllocateMemory(g.dev, &mai, nullptr, &m);
        if (m) vkFreeMemory(g.dev, m, nullptr);
        // and a fresh small host-pointer import
        HostRegion hr = allocHostRegion(4 << 20, g.minHostAlign, false);
        ImportedHost ih = importHost(g, hr.ptr, hr.size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
        VkResult r2 = ih.result;
        destroyImported(g, ih);
        freeHostRegion(hr);
        j.set("gpu" + std::to_string(g.index),
              J::obj().set("alloc_64mib_vram", vkResultStr(r)).set("host_import_4mib", vkResultStr(r2)));
    }
    return j;
}

static J importJ(const ImportedHost& h) {
    J j = J::obj().set("result", vkResultStr(h.result));
    if (!h.stage.empty()) j.set("failed_at", h.stage);
    if (h.ok()) j.set("mem_type", h.memType).set("mem_flags", memFlagsStr(h.flags));
    if (h.typeBits) { char b[16]; snprintf(b, sizeof b, "0x%x", h.typeBits); j.set("host_ptr_type_bits", b); }
    return j;
}

// (a) one host allocation imported into BOTH devices.
static J caseHost(Context& ctx, bool refuseFirst, int refuseOn) {
    Gpu& g0 = ctx.gpus[0];
    Gpu& g1 = ctx.gpus[1];
    J j = J::obj();
    if (refuseFirst) {
        // A read-only mapping: the driver should refuse to pin it for GPU writes.
        size_t sz = 4 << 20;
        void* ro = mmap(nullptr, sz, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
        J rj = J::obj();
        for (Gpu* g : {&g1, &g0}) {
            if (refuseOn >= 0 && g->index != refuseOn) continue;
            ImportedHost h = importHost(*g, ro, sz, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
            rj.set("gpu" + std::to_string(g->index), importJ(h).set("refused", !h.ok()));
            destroyImported(*g, h);
        }
        munmap(ro, sz);
        j.set("readonly_import", rj);
        j.set("allocations_right_after_refusal", laterAllocs(ctx));
    }
    HostRegion hr = allocHostRegion(2 * kSize, std::max(g0.minHostAlign, g1.minHostAlign), true);
    if (!hr.ptr) { j.set("pass", false).set("error", "mmap failed"); return j; }
    j.set("host_bytes", (long long)hr.size).set("mlock", hr.locked);
    VkBufferUsageFlags u = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    ImportedHost h1 = importHost(g1, hr.ptr, hr.size, u);
    ImportedHost h0 = importHost(g0, hr.ptr, hr.size, u);
    j.set("import_gpu1", importJ(h1)).set("import_gpu0", importJ(h0));
    bool pass = h1.ok() && h0.ok();
    if (pass) {
        uint8_t* base = (uint8_t*)hr.ptr;
        // 1) GPU1 writes (staging -> VRAM -> shared host), CPU reads.
        Buffer v1 = createBuffer(g1, kSize, u, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
        uploadPattern(g1, v1.buf, 0, kSize, 1);
        copyBuf(g1, v1.buf, 0, h1.buf, 0, kSize, true);
        int64_t fb;
        uint64_t bad1 = checkPattern(base, kSize, 1, &fb);
        j.set("gpu1_write_cpu_read", J::obj().set("bytes", (long long)kSize).set("bad_words", (long long)bad1).set("match", bad1 == 0));
        // 2) GPU0 reads the half GPU1 wrote, into its VRAM, then writes it to the other half.
        Buffer v0 = createBuffer(g0, kSize, u, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
        copyBuf(g0, h0.buf, 0, v0.buf, 0, kSize, false);
        J vr = readAndCheck(g0, v0.buf, kSize, 1);
        j.set("gpu1_write_gpu0_read_vram", vr);
        copyBuf(g0, v0.buf, 0, h0.buf, kSize, kSize, true);
        uint64_t bad2 = checkPattern(base + kSize, kSize, 1, &fb);
        j.set("gpu0_write_cpu_read", J::obj().set("bytes", (long long)kSize).set("bad_words", (long long)bad2).set("match", bad2 == 0));
        // 3) CPU writes a new pattern (no flush call), GPU0 and GPU1 both read it.
        fillPattern(base, kSize, 2);
        copyBuf(g0, h0.buf, 0, v0.buf, 0, kSize, false);
        J c0 = readAndCheck(g0, v0.buf, kSize, 2);
        copyBuf(g1, h1.buf, 0, v1.buf, 0, kSize, false);
        J c1 = readAndCheck(g1, v1.buf, kSize, 2);
        j.set("cpu_write_gpu0_read", c0).set("cpu_write_gpu1_read", c1);
        pass = bad1 == 0 && bad2 == 0 && vr.o[3].second.b && c0.o[3].second.b && c1.o[3].second.b;
        destroyBuffer(g1, v1);
        destroyBuffer(g0, v0);
    }
    destroyImported(g1, h1);
    destroyImported(g0, h0);
    freeHostRegion(hr);
    j.set("later_allocations", laterAllocs(ctx));
    j.set("pass", pass);
    return j;
}

// (b)/(c) export memory from E as fd (opaque or dma-buf), import into I.
static J caseFd(Context& ctx, Gpu& E, Gpu& I, VkExternalMemoryHandleTypeFlagBits ht, bool sysmem) {
    J j = J::obj();
    VkBufferUsageFlags u = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    auto props = [&](Gpu& g) {
        VkPhysicalDeviceExternalBufferInfo bi{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO, nullptr, 0, u, ht};
        VkExternalBufferProperties ep{VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES};
        vkGetPhysicalDeviceExternalBufferProperties(g.phys, &bi, &ep);
        auto f = ep.externalMemoryProperties.externalMemoryFeatures;
        return J::obj().set("exportable", bool(f & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT))
            .set("importable", bool(f & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT))
            .set("dedicated_only", bool(f & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT));
    };
    J pe = props(E), pi = props(I);
    j.set("exporter_caps", pe).set("importer_caps", pi);
    bool dedicated = pe.o[2].second.b || pi.o[2].second.b;

    VkMemoryPropertyFlags req = sysmem ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    VkMemoryPropertyFlags avoid = sysmem ? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT : VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;

    // --- export side
    VkExternalMemoryBufferCreateInfo eb{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, nullptr, VkExternalMemoryHandleTypeFlags(ht)};
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &eb, 0, kSize, u, VK_SHARING_MODE_EXCLUSIVE};
    VkBuffer eBuf = VK_NULL_HANDLE;
    O2G_VK(vkCreateBuffer(E.dev, &bci, nullptr, &eBuf));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(E.dev, eBuf, &mr);
    uint32_t et = E.findMemType(mr.memoryTypeBits, req, avoid);
    if (et == ~0u) et = E.findMemType(mr.memoryTypeBits, req);
    VkMemoryDedicatedAllocateInfo ded{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, nullptr, VK_NULL_HANDLE, eBuf};
    VkExportMemoryAllocateInfo ex{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO, dedicated ? &ded : nullptr,
                                  VkExternalMemoryHandleTypeFlags(ht)};
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &ex, mr.size, et};
    VkDeviceMemory eMem = VK_NULL_HANDLE;
    VkResult r = et == ~0u ? VK_ERROR_FEATURE_NOT_PRESENT : vkAllocateMemory(E.dev, &mai, nullptr, &eMem);
    j.set("export_alloc", J::obj().set("result", vkResultStr(r)).set("mem_flags", et == ~0u ? "none" : memFlagsStr(E.memProps.memoryTypes[et].propertyFlags))
                                 .set("bytes", (long long)mr.size));
    if (r != VK_SUCCESS) { vkDestroyBuffer(E.dev, eBuf, nullptr); j.set("pass", false); j.set("later_allocations", laterAllocs(ctx)); return j; }
    O2G_VK(vkBindBufferMemory(E.dev, eBuf, eMem, 0));
    uploadPattern(E, eBuf, 0, kSize, 7);

    int fd = -1;
    VkMemoryGetFdInfoKHR gfi{VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, nullptr, eMem, ht};
    r = E.getMemoryFd ? E.getMemoryFd(E.dev, &gfi, &fd) : VK_ERROR_EXTENSION_NOT_PRESENT;
    j.set("export_fd", vkResultStr(r));
    bool pass = false;
    VkBuffer iBuf = VK_NULL_HANDLE;
    VkDeviceMemory iMem = VK_NULL_HANDLE;
    if (r == VK_SUCCESS) {
        uint32_t fdBits = ~0u;
        if (ht == VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT) {
            VkMemoryFdPropertiesKHR fp{VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
            VkResult pr = I.getMemoryFdProps ? I.getMemoryFdProps(I.dev, ht, fd, &fp) : VK_ERROR_EXTENSION_NOT_PRESENT;
            char b[16];
            snprintf(b, sizeof b, "0x%x", fp.memoryTypeBits);
            j.set("importer_fd_props", J::obj().set("result", vkResultStr(pr)).set("type_bits", b));
            fdBits = pr == VK_SUCCESS ? fp.memoryTypeBits : 0;
        }
        O2G_VK(vkCreateBuffer(I.dev, &bci, nullptr, &iBuf));
        VkMemoryRequirements imr;
        vkGetBufferMemoryRequirements(I.dev, iBuf, &imr);
        uint32_t bits = imr.memoryTypeBits & fdBits;
        uint32_t it = I.findMemType(bits, req, avoid);
        if (it == ~0u) it = I.findMemType(bits, 0);
        if (ht == VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT && (bits & (1u << et))) it = et;  // opaque: same index
        VkMemoryDedicatedAllocateInfo ided{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, nullptr, VK_NULL_HANDLE, iBuf};
        VkImportMemoryFdInfoKHR imp{VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, dedicated ? &ided : nullptr, ht, fd};
        VkMemoryAllocateInfo imai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp, mr.size, it};
        VkResult ir = it == ~0u ? VK_ERROR_INVALID_EXTERNAL_HANDLE : vkAllocateMemory(I.dev, &imai, nullptr, &iMem);
        J ij = J::obj().set("result", vkResultStr(ir));
        if (it == ~0u) ij.set("note", "no usable memory type on importer");
        else ij.set("mem_flags", memFlagsStr(I.memProps.memoryTypes[it].propertyFlags));
        if (ir != VK_SUCCESS) { close(fd); iMem = VK_NULL_HANDLE; }
        else {
            O2G_VK(vkBindBufferMemory(I.dev, iBuf, iMem, 0));
            J c1 = readAndCheck(I, iBuf, kSize, 7);
            ij.set("data_first_write", c1);
            // live sharing: exporter writes again, importer must see it
            uploadPattern(E, eBuf, 0, kSize, 8);
            J c2 = readAndCheck(I, iBuf, kSize, 8);
            ij.set("data_after_rewrite", c2);
            pass = c1.o[3].second.b && c2.o[3].second.b;
        }
        j.set("import", ij);
    }
    if (iMem) vkFreeMemory(I.dev, iMem, nullptr);
    if (iBuf) vkDestroyBuffer(I.dev, iBuf, nullptr);
    vkFreeMemory(E.dev, eMem, nullptr);
    vkDestroyBuffer(E.dev, eBuf, nullptr);
    j.set("later_allocations", laterAllocs(ctx));
    j.set("pass", pass);
    return j;
}

int cmdImport(const Args& a) {
    Context ctx;
    std::string err;
    std::string cs = a.get("case", "host");
    std::string dir = a.get("dir", "10");
    bool same = a.flag("same");
    J j = J::obj().set("test", "import").set("case", cs);
    if (!createContext(ctx, a.get("gpu0"), a.get("gpu1"), err)) {
        j.set("ok", false).set("error", err);
        emit(a, j);
        return 2;
    }
    std::string msg;
    if (!checkVram(ctx, 128, 128, msg, a.flag("nvml-at-start"))) { j.set("ok", false).set("error", msg); emit(a, j); return 3; }
    J res;
    if (cs == "host" || cs == "host-refused") {
        int refuseOn = a.get("refuse-on", "both") == "both" ? -1 : int(a.num("refuse-on", -1));
        if (cs == "host-refused") j.set("refuse_on", a.get("refuse-on", "both"));
        res = caseHost(ctx, cs == "host-refused", refuseOn);
        if (cs == "host-refused") {
            // does a brand-new VkInstance + VkDevices in the same process recover?
            for (auto& g : ctx.gpus) if (g.dev) { vkDestroyDevice(g.dev, nullptr); g.dev = VK_NULL_HANDLE; }
            vkDestroyInstance(ctx.inst, nullptr);
            ctx.inst = VK_NULL_HANDLE;
            ctx.gpus.clear();
            Context ctx2;
            std::string e2;
            if (createContext(ctx2, a.get("gpu0"), a.get("gpu1"), e2)) res.set("allocations_after_new_instance", laterAllocs(ctx2));
            else res.set("allocations_after_new_instance", e2);
        }
    } else {
        VkExternalMemoryHandleTypeFlagBits ht;
        if (cs.rfind("opaque", 0) == 0) ht = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
        else if (cs.rfind("dmabuf", 0) == 0) ht = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
        else { j.set("ok", false).set("error", "unknown case"); emit(a, j); return 1; }
        bool sysmem = cs.find("sysmem") != std::string::npos;
        int e = dir[0] == '0' ? 0 : 1, i = dir.size() > 1 && dir[1] == '1' ? 1 : 0;
        if (same) i = e;
        j.set("exporter", "GPU" + std::to_string(e)).set("importer", "GPU" + std::to_string(i));
        res = caseFd(ctx, ctx.gpus[e], ctx.gpus[i], ht, sysmem);
    }
    j.set("same_device_control", same);
    for (auto& kv : res.o) j.set(kv.first, kv.second);
    j.set("ok", true);
    emit(a, j);
    return 0;
}

}  // namespace lt
