// Open2GPU layer: swapchain image bookkeeping. Pure logic, no Vulkan calls.
// SPDX-License-Identifier: MIT
//
// Tracks each swapchain's images and which of them the game holds (acquired,
// not yet presented). The AFR present path needs this to know which image a
// frame from GPU1 must be copied into. Odd sequences are counted as
// anomalies, never "fixed": the layer does not change what the game does.
#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace o2g::layer {

struct SwapchainInfo {
    uint32_t width = 0, height = 0;
    int32_t format = 0;
    uint32_t minImageCount = 0;
    std::vector<uint64_t> images;  // from vkGetSwapchainImagesKHR
    std::vector<uint8_t> held;     // per image: acquired and not yet presented
    uint64_t acquires = 0, presents = 0;
};

struct BookCounts {
    uint64_t created = 0, destroyed = 0;
    uint64_t acquires = 0, presents = 0;
    uint64_t anomalies = 0;  // unknown swapchain, index out of range, double acquire, present of an image not held
};

class SwapchainBook {
public:
    void created(uint64_t sc, uint32_t w, uint32_t h, int32_t format, uint32_t minImages) {
        SwapchainInfo& s = map_[sc];
        s = SwapchainInfo{};
        s.width = w;
        s.height = h;
        s.format = format;
        s.minImageCount = minImages;
        c_.created++;
    }

    // Only a complete list (VK_SUCCESS) is recorded.
    void images(uint64_t sc, uint32_t count, const uint64_t* imgs) {
        auto it = map_.find(sc);
        if (it == map_.end()) {
            c_.anomalies++;
            return;
        }
        it->second.images.assign(imgs, imgs + count);
        it->second.held.assign(count, 0);
    }

    void acquired(uint64_t sc, uint32_t index) {
        c_.acquires++;
        SwapchainInfo* s = find(sc, index);
        if (!s) return;
        s->acquires++;
        if (s->held[index]) c_.anomalies++;
        s->held[index] = 1;
    }

    // A present hands the image back whatever the result.
    void presented(uint64_t sc, uint32_t index) {
        c_.presents++;
        SwapchainInfo* s = find(sc, index);
        if (!s) return;
        s->presents++;
        if (!s->held[index]) c_.anomalies++;
        s->held[index] = 0;
    }

    void destroyed(uint64_t sc) {
        if (map_.erase(sc)) c_.destroyed++;
    }

    const SwapchainInfo* get(uint64_t sc) const {
        auto it = map_.find(sc);
        return it == map_.end() ? nullptr : &it->second;
    }
    size_t live() const { return map_.size(); }
    uint32_t heldCount(uint64_t sc) const {
        const SwapchainInfo* s = get(sc);
        uint32_t n = 0;
        if (s)
            for (uint8_t h : s->held) n += h;
        return n;
    }
    uint64_t totalImages() const {
        uint64_t n = 0;
        for (auto& kv : map_) n += kv.second.images.size();
        return n;
    }
    const BookCounts& counts() const { return c_; }

private:
    SwapchainInfo* find(uint64_t sc, uint32_t index) {
        auto it = map_.find(sc);
        if (it == map_.end() || index >= it->second.held.size()) {
            c_.anomalies++;
            return nullptr;
        }
        return &it->second;
    }

    std::unordered_map<uint64_t, SwapchainInfo> map_;
    BookCounts c_;
};

}  // namespace o2g::layer
