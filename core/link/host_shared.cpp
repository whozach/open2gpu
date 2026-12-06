// Open2GPU - core/link host-pointer import. SPDX-License-Identifier: MIT
#include "link/host_shared.h"

#include <sys/mman.h>

namespace o2g {

HostRegion allocHostRegion(size_t size, size_t align, bool tryLock) {
    HostRegion r;
    if (align < 4096) align = 4096;
    r.size = (size + align - 1) / align * align;
    void* p = mmap(nullptr, r.size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    if (p == MAP_FAILED) { r.size = 0; return r; }
    r.ptr = p;
    if (tryLock) r.locked = mlock(p, r.size) == 0;
    return r;
}

void freeHostRegion(HostRegion& r) {
    if (r.ptr) {
        if (r.locked) munlock(r.ptr, r.size);
        munmap(r.ptr, r.size);
    }
    r = HostRegion{};
}

ImportedHost importHost(Gpu& g, void* ptr, size_t size, VkBufferUsageFlags usage) {
    ImportedHost h;
    if (!g.getHostPtrProps) { h.result = VK_ERROR_EXTENSION_NOT_PRESENT; h.stage = "extension"; return h; }
    VkMemoryHostPointerPropertiesEXT hp{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    h.result = g.getHostPtrProps(g.dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, ptr, &hp);
    if (h.result != VK_SUCCESS) { h.stage = "vkGetMemoryHostPointerPropertiesEXT"; return h; }
    h.typeBits = hp.memoryTypeBits;
    VkExternalMemoryBufferCreateInfo eb{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, nullptr,
                                        VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &eb, 0, size, usage, VK_SHARING_MODE_EXCLUSIVE};
    h.result = vkCreateBuffer(g.dev, &bci, nullptr, &h.buf);
    if (h.result != VK_SUCCESS) { h.stage = "vkCreateBuffer"; h.buf = VK_NULL_HANDLE; return h; }
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(g.dev, h.buf, &mr);
    uint32_t bits = mr.memoryTypeBits & hp.memoryTypeBits;
    // prefer host-visible + coherent, then anything allowed
    uint32_t t = g.findMemType(bits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (t == ~0u) t = g.findMemType(bits, 0);
    if (t == ~0u) {
        h.result = VK_ERROR_FEATURE_NOT_PRESENT;
        h.stage = "no common memory type (buffer & host-pointer)";
        vkDestroyBuffer(g.dev, h.buf, nullptr); h.buf = VK_NULL_HANDLE;
        return h;
    }
    VkImportMemoryHostPointerInfoEXT imp{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, nullptr,
                                         VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, ptr};
    VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp, size, t};
    h.result = vkAllocateMemory(g.dev, &mai, nullptr, &h.mem);
    if (h.result != VK_SUCCESS) {
        h.stage = "vkAllocateMemory(import host pointer)";
        h.mem = VK_NULL_HANDLE;
        vkDestroyBuffer(g.dev, h.buf, nullptr); h.buf = VK_NULL_HANDLE;
        return h;
    }
    h.result = vkBindBufferMemory(g.dev, h.buf, h.mem, 0);
    if (h.result != VK_SUCCESS) { h.stage = "vkBindBufferMemory"; return h; }
    h.memType = t;
    h.flags = g.memProps.memoryTypes[t].propertyFlags;
    return h;
}

void destroyImported(Gpu& g, ImportedHost& h) {
    if (h.buf) vkDestroyBuffer(g.dev, h.buf, nullptr);
    if (h.mem) vkFreeMemory(g.dev, h.mem, nullptr);
    h = ImportedHost{};
}

}  // namespace o2g
