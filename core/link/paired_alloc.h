// Open2GPU core/link: paired allocations for resources mirrored on two GPUs.
// SPDX-License-Identifier: MIT
//
// Two tools, both on raw VkDevice + function pointers, so they work with any
// loader (DXVK's vk::DeviceFn, or core::Device through pairDeviceFns()):
//
//  1. allocatePairedChunk(): one device memory block on EACH GPU at the SAME
//     GPU virtual address (buffer device address capture/replay). Bind buffers
//     at the same offset on both sides and they get the same device address,
//     so shaders and descriptors that hold raw addresses work on either GPU.
//     Rules (docs/P0-RESULTS.md M5, re-tested in the 'paired' test):
//       * both devices need the bufferDeviceAddress AND
//         bufferDeviceAddressCaptureReplay features enabled;
//       * every allocation with VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT
//         must go through here, on both GPUs. If the follower makes capture/
//         replay allocations of its own, the replay finds the address taken
//         and fails with OUT_OF_DEVICE_MEMORY, and after that failure EVERY
//         allocation on the follower device fails (OOM) until the
//         conflicting allocations are freed ('paired' test, case G;
//         driver 620.85.02). Never let a replay fail.
//       * Ordinary allocations do not get in the way: images, plain memory
//         and plain DEVICE_ADDRESS memory (without the capture/replay flag)
//         on the follower, made before or between pairs (cases C, D).
//       * if the replay fails, the pair fails: nothing is left allocated.
//
//  2. PairedHostHeap: one anonymous read-write mmap of our own, imported into
//     both devices (VK_EXT_external_memory_host) as one VkDeviceMemory each,
//     then sub-allocated. A block has the same offset in both imports and one
//     CPU pointer. Freed on both devices before the pages are unmapped.
//     Pinned host imports do NOT count against RLIMIT_MEMLOCK (ulimit -l,
//     8 MiB here): 4 GiB imports into both GPUs worked ('memlock' test).
#pragma once

#include <vulkan/vulkan.h>

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace o2g::core {
class Device;
}

namespace o2g::link {

// The device functions the paired allocators use. Fill from your own loader,
// or with load() / pairDeviceFns().
struct PairDeviceFns {
    VkDevice device = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memProps{};  // vkGetPhysicalDeviceMemoryProperties
    VkDeviceSize hostImportAlignment = 4096;      // minImportedHostPointerAlignment (>= page size)
    std::string name;                             // for error messages

    PFN_vkAllocateMemory AllocateMemory = nullptr;
    PFN_vkFreeMemory FreeMemory = nullptr;
    PFN_vkCreateBuffer CreateBuffer = nullptr;
    PFN_vkDestroyBuffer DestroyBuffer = nullptr;
    PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements = nullptr;
    PFN_vkBindBufferMemory BindBufferMemory = nullptr;
    PFN_vkGetBufferDeviceAddress GetBufferDeviceAddress = nullptr;
    PFN_vkGetDeviceMemoryOpaqueCaptureAddress GetDeviceMemoryOpaqueCaptureAddress = nullptr;
    PFN_vkGetMemoryHostPointerPropertiesEXT GetMemoryHostPointerPropertiesEXT = nullptr;  // host heap only

    // Load the pointers with vkGetDeviceProcAddr and query the physical-device
    // properties (needs the instance-level functions of the default loader).
    static PairDeviceFns load(VkPhysicalDevice phys, VkDevice dev, PFN_vkGetDeviceProcAddr gdpa, std::string name = {});
};

// For devices made by core::Device. Note: core::Device does not enable
// bufferDeviceAddressCaptureReplay (yet), so with it only PairedHostHeap works.
PairDeviceFns pairDeviceFns(core::Device& d);

// ---- 1. same device address on both GPUs ---------------------------------
struct PairedChunk {
    VkDeviceMemory memory[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};  // [0] leader, [1] follower
    uint32_t memoryType[2] = {0, 0};
    VkDeviceSize size = 0;
    VkDeviceAddress address = 0;  // device address of offset 0, equal on both GPUs
    uint64_t opaqueCapture = 0;   // leader's capture value (debugging)
};

struct PairedChunkInfo {
    VkDeviceSize size = 0;
    VkMemoryPropertyFlags required = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    VkMemoryPropertyFlags avoid = 0;
    // Usage the chunk's buffers will need; used to pick memory types that
    // allow them. SHADER_DEVICE_ADDRESS is always added.
    VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                               VK_BUFFER_USAGE_TRANSFER_DST_BIT;
};

// Allocate on the leader (address captured), then on the follower at the same
// address (replay). Returns VK_SUCCESS or the failing VkResult (both sides freed).
// 'why' (optional) gets a short reason on failure.
VkResult allocatePairedChunk(const PairDeviceFns& leader, const PairDeviceFns& follower,
                             const PairedChunkInfo& info, PairedChunk& out, std::string* why = nullptr);
void freePairedChunk(const PairDeviceFns& leader, const PairDeviceFns& follower, PairedChunk& c);

// Buffer flags for buffers bound into a paired chunk.
constexpr VkBufferCreateFlags kPairedBufferCreateFlags = VK_BUFFER_CREATE_DEVICE_ADDRESS_CAPTURE_REPLAY_BIT;

// ---- 2. host memory imported into both GPUs --------------------------------
class PairedHostHeap {
public:
    struct Block {
        VkDeviceSize offset = 0, size = 0;  // same offset in memory(0) and memory(1)
        void* cpu = nullptr;                // CPU pointer (HOST_COHERENT on both GPUs)
        explicit operator bool() const { return cpu != nullptr; }
    };

    // bytes is rounded up to the import alignment. Throws on failure.
    PairedHostHeap(const PairDeviceFns& a, const PairDeviceFns& b, size_t bytes);
    ~PairedHostHeap();  // every buffer bound to memory(0/1) must be destroyed first
    PairedHostHeap(const PairedHostHeap&) = delete;
    PairedHostHeap& operator=(const PairedHostHeap&) = delete;

    // First fit; thread-safe. Returns an empty Block when full.
    Block alloc(VkDeviceSize size, VkDeviceSize alignment = 256);
    void free(const Block& b);

    VkDeviceMemory memory(int device) const { return mem_[device]; }
    uint32_t memoryType(int device) const { return type_[device]; }
    void* base() const { return base_; }
    size_t bytes() const { return bytes_; }
    size_t bytesUsed() const;

private:
    PairDeviceFns dev_[2];
    void* base_ = nullptr;
    size_t bytes_ = 0;
    VkDeviceMemory mem_[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    uint32_t type_[2] = {0, 0};
    mutable std::mutex mu_;
    struct Range {
        VkDeviceSize offset, size;
    };
    std::vector<Range> free_;  // sorted by offset, coalesced
    size_t used_ = 0;
    void release();
};

}  // namespace o2g::link
