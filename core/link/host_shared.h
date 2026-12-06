// Open2GPU - core/link: one pinned host allocation shared by several GPUs
// through VK_EXT_external_memory_host. SPDX-License-Identifier: MIT
#pragma once

#include "link/link_vk.h"

namespace o2g {

struct HostRegion {
    void* ptr = nullptr;
    size_t size = 0;
    bool locked = false;  // mlock succeeded (optional; driver pins anyway)
};
// Anonymous mmap, size rounded up to 'align'. Returns ptr=nullptr on failure.
HostRegion allocHostRegion(size_t size, size_t align, bool tryLock);
void freeHostRegion(HostRegion& r);

struct ImportedHost {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    uint32_t memType = ~0u;
    VkMemoryPropertyFlags flags = 0;
    uint32_t typeBits = 0;   // from vkGetMemoryHostPointerPropertiesEXT
    VkResult result = VK_SUCCESS;
    std::string stage;       // which call failed
    bool ok() const { return result == VK_SUCCESS && mem; }
};
// Imports [ptr, ptr+size) into device g as one VkBuffer. Never throws.
ImportedHost importHost(Gpu& g, void* ptr, size_t size, VkBufferUsageFlags usage);
void destroyImported(Gpu& g, ImportedHost& h);

}  // namespace o2g
