// Open2GPU layer: what GPU1 needs to render a frame's real content (the
// "content" switch, OPEN2GPU_AFR_CONTENT=1, test driver only). Pure logic, no
// Vulkan calls: the twin objects that stand for the game's objects, how a
// game handle becomes the twin's, and which memory type the twin uses.
// SPDX-License-Identifier: MIT
//
// What the layer builds today (docs/p5-gpu1-frame-content.md, sections 10,
// 11 and 13):
// - images, buffers and device-local memory are mirrored when the game
//   creates them;
// - host memory the CPU reads or writes (host-visible, coherent, not
//   device-local) is shared: the layer allocates the pages itself and imports
//   them into both devices, so a CPU write reaches both GPUs at once;
// - barriers, clears, image and buffer copies, vkCmdUpdateBuffer and
//   vkCmdFillBuffer are recorded again on the twin's command buffer with
//   translated handles. A GPU write into shared host memory (a read-back)
//   blocks the twin: read-backs stay on GPU0 by design.
// Every other command the game records blocks the twin command buffer, and a
// blocked command buffer keeps its frame on GPU0 (the routing's fallback).
// Other host-visible memory (device-local + host-visible, non-coherent) gets
// no twin, and memory the game maps that is not shared is marked: images and
// buffers in either cannot be translated (the twin would not have the CPU's
// bytes).
#pragma once

#include <vulkan/vulkan.h>

#include <cstdint>
#include <string>
#include <unordered_map>

namespace o2g::layer {

// The twin's memory type for the game's `type`: the same property flags and
// a heap with the same flags; the same index when that one fits. -1: none.
inline int32_t twinMemoryType(const VkPhysicalDeviceMemoryProperties& game, uint32_t type,
                              const VkPhysicalDeviceMemoryProperties& twin) {
    if (type >= game.memoryTypeCount || type >= VK_MAX_MEMORY_TYPES) return -1;
    const VkMemoryType& g = game.memoryTypes[type];
    if (g.heapIndex >= game.memoryHeapCount) return -1;
    const VkMemoryHeapFlags gh = game.memoryHeaps[g.heapIndex].flags;
    auto fits = [&](uint32_t t) {
        if (t >= twin.memoryTypeCount || t >= VK_MAX_MEMORY_TYPES) return false;
        const VkMemoryType& w = twin.memoryTypes[t];
        return w.propertyFlags == g.propertyFlags && w.heapIndex < twin.memoryHeapCount &&
               twin.memoryHeaps[w.heapIndex].flags == gh;
    };
    if (fits(type)) return static_cast<int32_t>(type);
    for (uint32_t t = 0; t < twin.memoryTypeCount && t < VK_MAX_MEMORY_TYPES; ++t)
        if (fits(t)) return static_cast<int32_t>(t);
    return -1;
}

// Memory the layer shares between both devices (host pages imported into
// each): host-visible and coherent (no flush that only one device would see),
// not device-local (resizable-BAR memory is build-order step 7).
inline bool shareableType(const VkPhysicalDeviceMemoryProperties& game, uint32_t type) {
    if (type >= game.memoryTypeCount || type >= VK_MAX_MEMORY_TYPES) return false;
    const VkMemoryPropertyFlags f = game.memoryTypes[type].propertyFlags;
    return (f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) && (f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) &&
           !(f & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) && !(f & VK_MEMORY_PROPERTY_PROTECTED_BIT);
}

// The size of the host pages for a shared allocation: `size` rounded up to
// `align` (a power of two, the larger import alignment of the two devices).
// 0: no sharing (bad alignment, empty, or overflow).
inline VkDeviceSize hostShareSize(VkDeviceSize size, VkDeviceSize align) {
    if (!size || !align || (align & (align - 1))) return 0;
    if (size > ~VkDeviceSize(0) - (align - 1)) return 0;
    return (size + align - 1) & ~(align - 1);
}

// What a write of [off, off+size) does to a buffer of `bufSize` bytes:
// every byte (Write) or some (Modify). VK_WHOLE_SIZE runs to the end.
enum class BufWrite : uint8_t { Whole, Part };
inline BufWrite bufferWrite(VkDeviceSize bufSize, VkDeviceSize off, VkDeviceSize size) {
    if (off != 0) return BufWrite::Part;
    if (size == VK_WHOLE_SIZE) return BufWrite::Whole;
    return size >= bufSize ? BufWrite::Whole : BufWrite::Part;
}

// The content tracker's key for a buffer (src/frame_track.h keys images by
// their handle). Bit 63 is flipped: handles that are pointers or small IDs
// never have it set, so a buffer's key cannot equal an image's.
constexpr uint64_t kBufferKeyBit = 1ull << 63;
inline uint64_t bufferKey(uint64_t buffer) { return buffer ^ kBufferKeyBit; }
inline bool isBufferKey(uint64_t key) { return (key & kBufferKeyBit) != 0; }

// Game handles -> twin handles (all as uint64_t), and why a handle has none.
struct ContentBook {
    struct Image {
        uint64_t twin = 0;
        uint64_t memory = 0;  // the game memory it is bound to (0: not bound yet)
        bool bound = false;   // the twin image is bound to the twin memory
        uint32_t levels = 1, layers = 1;  // mip levels and array layers (a clear of all of them writes every texel)
    };
    struct Buffer {
        uint64_t twin = 0;
        uint64_t memory = 0;  // the game memory it is bound to (0: not bound yet)
        bool bound = false;   // the twin buffer is bound to the twin memory
        VkDeviceSize size = 0;
    };
    struct Memory {
        uint64_t twin = 0;
        VkDeviceSize size = 0;
        uint32_t type = 0;    // the twin's memory type
        bool mapped = false;  // the game mapped it: the twin's copy does not have the CPU's bytes (not shared)
        bool shared = false;  // host pages imported into both devices: the same bytes on both
        void* host = nullptr; // shared: the pages (the layer's), and their size
        VkDeviceSize hostSize = 0;
    };
    std::unordered_map<uint64_t, Image> images;     // game image -> twin (only images that have one)
    std::unordered_map<uint64_t, Buffer> buffers;   // game buffer -> twin (only buffers that have one)
    std::unordered_map<uint64_t, Memory> memory;    // game memory -> twin
    std::unordered_map<uint64_t, uint64_t> swap;    // game swapchain image -> the twin image that stands for it
    // counters (for the dump)
    uint64_t imagesMirrored = 0, imagesNotMirrored = 0, memoryMirrored = 0, memoryNotMirrored = 0, memoryShared = 0,
             buffersMirrored = 0, buffersNotMirrored = 0;

    // The twin's image for a game image, or 0 and `why`.
    uint64_t image(uint64_t game, std::string& why) const {
        if (!game) {
            why = "a null image";
            return 0;
        }
        auto s = swap.find(game);
        if (s != swap.end()) return s->second;
        auto it = images.find(game);
        if (it == images.end()) {
            why = "an image without a twin";
            return 0;
        }
        if (!it->second.bound) {
            why = "an image whose twin is not bound to memory";
            return 0;
        }
        auto m = memory.find(it->second.memory);
        if (m == memory.end()) {
            why = "an image in memory without a twin";
            return 0;
        }
        if (m->second.shared) {
            why = "an image in host memory";
            return 0;
        }
        if (m->second.mapped) {
            why = "an image in memory the CPU writes (mapped)";
            return 0;
        }
        return it->second.twin;
    }

    // The twin's buffer for a game buffer, or 0 and `why`. A buffer in shared
    // host memory has a twin (both GPUs read the same bytes).
    uint64_t buffer(uint64_t game, std::string& why) const {
        if (!game) {
            why = "a null buffer";
            return 0;
        }
        auto it = buffers.find(game);
        if (it == buffers.end()) {
            why = "a buffer without a twin";
            return 0;
        }
        if (!it->second.bound) {
            why = "a buffer whose twin is not bound to memory";
            return 0;
        }
        auto m = memory.find(it->second.memory);
        if (m == memory.end()) {
            why = "a buffer in memory without a twin";
            return 0;
        }
        if (m->second.mapped && !m->second.shared) {
            why = "a buffer in memory the CPU writes (mapped)";
            return 0;
        }
        return it->second.twin;
    }

    // The game buffer is bound to shared host memory (a GPU write there is a read-back).
    bool inHostMemory(uint64_t game) const {
        auto it = buffers.find(game);
        if (it == buffers.end()) return false;
        auto m = memory.find(it->second.memory);
        return m != memory.end() && m->second.shared;
    }
    // The game buffer has a twin in device memory: its contents are followed per GPU.
    bool tracked(uint64_t game) const {
        auto it = buffers.find(game);
        if (it == buffers.end() || !it->second.memory) return false;
        auto m = memory.find(it->second.memory);
        return m != memory.end() && !m->second.shared;
    }
    VkDeviceSize bufferSize(uint64_t game) const {
        auto it = buffers.find(game);
        return it == buffers.end() ? 0 : it->second.size;
    }
};

}  // namespace o2g::layer
