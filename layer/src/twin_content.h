// Open2GPU layer: what GPU1 needs to render a frame's real content (the
// "content" switch, OPEN2GPU_AFR_CONTENT=1, test driver only). Pure logic, no
// Vulkan calls: the twin objects that stand for the game's objects, how a
// game handle becomes the twin's, and which memory type the twin uses.
// SPDX-License-Identifier: MIT
//
// The slice the layer builds today (docs/p5-gpu1-frame-content.md, "First
// slice"): images and their memory are mirrored when the game creates them;
// vkCmdPipelineBarrier(2), vkCmdClearColorImage and vkCmdCopyImage are
// recorded again on the twin's command buffer with translated handles. Every
// other command the game records blocks the twin command buffer, and a
// blocked command buffer keeps its frame on GPU0 (the routing's fallback).
// Host-visible memory gets no twin, and memory the game maps is marked:
// images in either cannot be translated (the twin would not have the CPU's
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

// Game handles -> twin handles (all as uint64_t), and why a handle has none.
struct ContentBook {
    struct Image {
        uint64_t twin = 0;
        uint64_t memory = 0;  // the game memory it is bound to (0: not bound yet)
        bool bound = false;   // the twin image is bound to the twin memory
        uint32_t levels = 1, layers = 1;  // mip levels and array layers (a clear of all of them writes every texel)
    };
    struct Memory {
        uint64_t twin = 0;
        VkDeviceSize size = 0;
        uint32_t type = 0;    // the twin's memory type
        bool mapped = false;  // the game mapped it: the twin's copy does not have the CPU's bytes
    };
    std::unordered_map<uint64_t, Image> images;     // game image -> twin (only images that have one)
    std::unordered_map<uint64_t, Memory> memory;    // game memory -> twin
    std::unordered_map<uint64_t, uint64_t> swap;    // game swapchain image -> the twin image that stands for it
    // counters (for the dump)
    uint64_t imagesMirrored = 0, imagesNotMirrored = 0, memoryMirrored = 0, memoryNotMirrored = 0;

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
        if (m->second.mapped) {
            why = "an image in memory the CPU writes (mapped)";
            return 0;
        }
        return it->second.twin;
    }
};

}  // namespace o2g::layer
