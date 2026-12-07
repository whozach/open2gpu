// Open2GPU core/link: paired allocations. SPDX-License-Identifier: MIT
#include "link/paired_alloc.h"

#include "platform/host_memory.h"
#include "vk/device.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace o2g::link {

namespace {

template <class T>
void loadFn(T& fn, VkDevice dev, PFN_vkGetDeviceProcAddr gdpa, const char* name) {
    fn = reinterpret_cast<T>(gdpa(dev, name));
}

bool pickType(const VkPhysicalDeviceMemoryProperties& mp, uint32_t bits, VkMemoryPropertyFlags required,
              VkMemoryPropertyFlags avoid, uint32_t& out) {
    for (int pass = 0; pass < 2; ++pass)
        for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
            auto f = mp.memoryTypes[i].propertyFlags;
            if ((bits & (1u << i)) && (f & required) == required && (pass == 1 || !(f & avoid))) {
                out = i;
                return true;
            }
        }
    return false;
}

VkDeviceSize roundUp(VkDeviceSize v, VkDeviceSize a) { return (v + a - 1) / a * a; }

}  // namespace

PairDeviceFns PairDeviceFns::load(VkPhysicalDevice phys, VkDevice dev, PFN_vkGetDeviceProcAddr gdpa, std::string name) {
    PairDeviceFns f;
    f.device = dev;
    f.name = std::move(name);
    vkGetPhysicalDeviceMemoryProperties(phys, &f.memProps);
    VkPhysicalDeviceExternalMemoryHostPropertiesEXT hp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
    VkPhysicalDeviceProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &hp};
    vkGetPhysicalDeviceProperties2(phys, &p);
    f.hostImportAlignment = std::max<VkDeviceSize>(hp.minImportedHostPointerAlignment, 4096);
    loadFn(f.AllocateMemory, dev, gdpa, "vkAllocateMemory");
    loadFn(f.FreeMemory, dev, gdpa, "vkFreeMemory");
    loadFn(f.CreateBuffer, dev, gdpa, "vkCreateBuffer");
    loadFn(f.DestroyBuffer, dev, gdpa, "vkDestroyBuffer");
    loadFn(f.GetBufferMemoryRequirements, dev, gdpa, "vkGetBufferMemoryRequirements");
    loadFn(f.BindBufferMemory, dev, gdpa, "vkBindBufferMemory");
    loadFn(f.GetBufferDeviceAddress, dev, gdpa, "vkGetBufferDeviceAddress");
    loadFn(f.GetDeviceMemoryOpaqueCaptureAddress, dev, gdpa, "vkGetDeviceMemoryOpaqueCaptureAddress");
    loadFn(f.GetMemoryHostPointerPropertiesEXT, dev, gdpa, "vkGetMemoryHostPointerPropertiesEXT");
    return f;
}

PairDeviceFns pairDeviceFns(core::Device& d) { return PairDeviceFns::load(d.phys(), d.handle(), vkGetDeviceProcAddr, d.label()); }

// ---------------------------------------------------------------- chunks ----

namespace {

// Whole-chunk buffer, used to pick the memory type and to read the address.
VkResult chunkBuffer(const PairDeviceFns& f, const PairedChunkInfo& info, VkBuffer& b) {
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, kPairedBufferCreateFlags, info.size,
                           info.usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, VK_SHARING_MODE_EXCLUSIVE};
    return f.CreateBuffer(f.device, &bci, nullptr, &b);
}

// Allocate one side. capture = 0: leader (any address), else replay.
VkResult allocSide(const PairDeviceFns& f, const PairedChunkInfo& info, uint64_t capture, VkDeviceMemory& mem,
                   uint32_t& type, VkDeviceAddress& addr, std::string& why) {
    VkBuffer b = VK_NULL_HANDLE;
    VkResult r = chunkBuffer(f, info, b);
    if (r != VK_SUCCESS) { why = f.name + ": vkCreateBuffer"; return r; }
    VkMemoryRequirements req;
    f.GetBufferMemoryRequirements(f.device, b, &req);
    if (!pickType(f.memProps, req.memoryTypeBits, info.required, info.avoid, type)) {
        f.DestroyBuffer(f.device, b, nullptr);
        why = f.name + ": no memory type with the required properties";
        return VK_ERROR_FEATURE_NOT_PRESENT;
    }
    VkMemoryOpaqueCaptureAddressAllocateInfo oc{VK_STRUCTURE_TYPE_MEMORY_OPAQUE_CAPTURE_ADDRESS_ALLOCATE_INFO, nullptr, capture};
    VkMemoryAllocateFlagsInfo fl{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, capture ? &oc : nullptr,
                                 VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT | VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT, 0};
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &fl, std::max(req.size, info.size), type};
    r = f.AllocateMemory(f.device, &ai, nullptr, &mem);
    if (r != VK_SUCCESS) {
        f.DestroyBuffer(f.device, b, nullptr);
        mem = VK_NULL_HANDLE;
        why = f.name + (capture ? ": replay allocation (address range taken?)" : ": allocation");
        return r;
    }
    r = f.BindBufferMemory(f.device, b, mem, 0);
    if (r == VK_SUCCESS) {
        VkBufferDeviceAddressInfo bi{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, nullptr, b};
        addr = f.GetBufferDeviceAddress(f.device, &bi);
    } else {
        why = f.name + ": vkBindBufferMemory";
    }
    f.DestroyBuffer(f.device, b, nullptr);
    if (r != VK_SUCCESS) {
        f.FreeMemory(f.device, mem, nullptr);
        mem = VK_NULL_HANDLE;
    }
    return r;
}

}  // namespace

VkResult allocatePairedChunk(const PairDeviceFns& leader, const PairDeviceFns& follower, const PairedChunkInfo& info,
                             PairedChunk& out, std::string* whyOut) {
    out = PairedChunk{};
    std::string why;
    auto fail = [&](VkResult r) {
        if (whyOut) *whyOut = why;
        return r;
    };
    if (info.size == 0) { why = "size 0"; return fail(VK_ERROR_INITIALIZATION_FAILED); }
    if (!leader.GetDeviceMemoryOpaqueCaptureAddress || !follower.GetDeviceMemoryOpaqueCaptureAddress) {
        why = "vkGetDeviceMemoryOpaqueCaptureAddress missing (Vulkan 1.2 / bufferDeviceAddress)";
        return fail(VK_ERROR_FEATURE_NOT_PRESENT);
    }
    VkDeviceAddress a0 = 0, a1 = 0;
    VkResult r = allocSide(leader, info, 0, out.memory[0], out.memoryType[0], a0, why);
    if (r != VK_SUCCESS) return fail(r);
    VkDeviceMemoryOpaqueCaptureAddressInfo ci{VK_STRUCTURE_TYPE_DEVICE_MEMORY_OPAQUE_CAPTURE_ADDRESS_INFO, nullptr, out.memory[0]};
    out.opaqueCapture = leader.GetDeviceMemoryOpaqueCaptureAddress(leader.device, &ci);
    if (out.opaqueCapture == 0) {
        why = leader.name + ": opaque capture address is 0 (bufferDeviceAddressCaptureReplay not enabled?)";
        leader.FreeMemory(leader.device, out.memory[0], nullptr);
        out = PairedChunk{};
        return fail(VK_ERROR_FEATURE_NOT_PRESENT);
    }
    r = allocSide(follower, info, out.opaqueCapture, out.memory[1], out.memoryType[1], a1, why);
    if (r == VK_SUCCESS && a0 != a1) {
        why = "replayed address differs";
        follower.FreeMemory(follower.device, out.memory[1], nullptr);
        r = VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS;
    }
    if (r != VK_SUCCESS) {
        leader.FreeMemory(leader.device, out.memory[0], nullptr);
        out = PairedChunk{};
        return fail(r);
    }
    out.size = info.size;
    out.address = a0;
    return VK_SUCCESS;
}

void freePairedChunk(const PairDeviceFns& leader, const PairDeviceFns& follower, PairedChunk& c) {
    if (c.memory[1]) follower.FreeMemory(follower.device, c.memory[1], nullptr);
    if (c.memory[0]) leader.FreeMemory(leader.device, c.memory[0], nullptr);
    c = PairedChunk{};
}

// ------------------------------------------------------------- host heap ----

PairedHostHeap::PairedHostHeap(const PairDeviceFns& a, const PairDeviceFns& b, size_t bytes) : dev_{a, b} {
    const VkDeviceSize align = std::max(a.hostImportAlignment, b.hostImportAlignment);
    bytes_ = size_t(roundUp(std::max<size_t>(bytes, 1), align));
    // Our own anonymous read-write mapping: an import of it is never refused
    // (a refused import breaks the whole VkDevice, docs/P0-RESULTS.md).
    std::string err;
    core::platform::HostMemory hm = core::platform::allocHostMemory(bytes_, false, &err);
    if (!hm) throw std::runtime_error("PairedHostHeap: " + err);
    base_ = hm.base;
    try {
        for (int i = 0; i < 2; ++i) {
            const PairDeviceFns& f = dev_[i];
            if (!f.GetMemoryHostPointerPropertiesEXT)
                throw std::runtime_error(f.name + ": VK_EXT_external_memory_host not enabled");
            VkMemoryHostPointerPropertiesEXT hp{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
            VkResult r = f.GetMemoryHostPointerPropertiesEXT(f.device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, base_, &hp);
            if (r != VK_SUCCESS) throw std::runtime_error(f.name + ": vkGetMemoryHostPointerPropertiesEXT failed (" + std::to_string(r) + ")");
            // memory types a host-allocation buffer may use
            VkExternalMemoryBufferCreateInfo eb{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, nullptr,
                                                VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};
            VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &eb, 0, bytes_,
                                   VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                                       VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                                       VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                                   VK_SHARING_MODE_EXCLUSIVE};
            VkBuffer probe = VK_NULL_HANDLE;
            r = f.CreateBuffer(f.device, &bci, nullptr, &probe);
            if (r != VK_SUCCESS) throw std::runtime_error(f.name + ": probe buffer failed");
            VkMemoryRequirements req;
            f.GetBufferMemoryRequirements(f.device, probe, &req);
            f.DestroyBuffer(f.device, probe, nullptr);
            if (!pickType(f.memProps, req.memoryTypeBits & hp.memoryTypeBits,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0, type_[i]))
                throw std::runtime_error(f.name + ": no host-visible memory type for the import");
            VkImportMemoryHostPointerInfoEXT imp{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, nullptr,
                                                 VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, base_};
            VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp, bytes_, type_[i]};
            r = f.AllocateMemory(f.device, &ai, nullptr, &mem_[i]);
            if (r != VK_SUCCESS) {
                mem_[i] = VK_NULL_HANDLE;
                throw std::runtime_error(f.name + ": host import of " + std::to_string(bytes_ >> 20) + " MiB failed (" +
                                         std::to_string(r) + ")");
            }
        }
    } catch (...) {
        release();
        throw;
    }
    free_.push_back({0, bytes_});
}

PairedHostHeap::~PairedHostHeap() { release(); }

void PairedHostHeap::release() {
    // free on both devices BEFORE the pages go away
    for (int i = 0; i < 2; ++i)
        if (mem_[i]) {
            dev_[i].FreeMemory(dev_[i].device, mem_[i], nullptr);
            mem_[i] = VK_NULL_HANDLE;
        }
    if (base_) {
        core::platform::HostMemory hm;
        hm.base = base_;
        hm.bytes = bytes_;
        core::platform::freeHostMemory(hm);
    }
    base_ = nullptr;
}

PairedHostHeap::Block PairedHostHeap::alloc(VkDeviceSize size, VkDeviceSize alignment) {
    if (size == 0) return {};
    alignment = std::max<VkDeviceSize>(alignment, 1);
    std::lock_guard<std::mutex> lk(mu_);
    for (size_t i = 0; i < free_.size(); ++i) {
        Range& f = free_[i];
        VkDeviceSize start = roundUp(f.offset, alignment);
        if (start + size > f.offset + f.size) continue;
        Range before{f.offset, start - f.offset};
        Range after{start + size, f.offset + f.size - (start + size)};
        free_.erase(free_.begin() + i);
        if (after.size) free_.insert(free_.begin() + i, after);
        if (before.size) free_.insert(free_.begin() + i, before);
        used_ += size;
        return Block{start, size, static_cast<char*>(base_) + start};
    }
    return {};
}

void PairedHostHeap::free(const Block& b) {
    if (!b.size) return;
    std::lock_guard<std::mutex> lk(mu_);
    auto it = std::lower_bound(free_.begin(), free_.end(), b.offset,
                               [](const Range& r, VkDeviceSize off) { return r.offset < off; });
    it = free_.insert(it, Range{b.offset, b.size});
    used_ -= b.size;
    // coalesce with next, then previous
    if (it + 1 != free_.end() && it->offset + it->size == (it + 1)->offset) {
        it->size += (it + 1)->size;
        free_.erase(it + 1);
    }
    if (it != free_.begin() && (it - 1)->offset + (it - 1)->size == it->offset) {
        (it - 1)->size += it->size;
        free_.erase(it);
    }
}

size_t PairedHostHeap::bytesUsed() const {
    std::lock_guard<std::mutex> lk(mu_);
    return used_;
}

}  // namespace o2g::link
