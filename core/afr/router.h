// Open2GPU core: which GPU renders which frame. SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace o2g::core {

// Alternate frame rendering. Equal weights: frame N goes to device N % n.
// Unequal weights (e.g. {2, 3}: device 0 renders 2 of every 5 frames) are
// spread as evenly as possible (smooth weighted round robin), so a slower
// GPU (e.g. one that also draws the desktop) gets fewer frames.
// One device = plain single-GPU rendering through the same code path.
class FrameRouter {
public:
    explicit FrameRouter(uint32_t deviceCount) : FrameRouter(std::vector<uint32_t>(deviceCount, 1)) {}

    explicit FrameRouter(const std::vector<uint32_t>& weights) : weights_(weights) {
        if (weights_.empty()) throw std::invalid_argument("FrameRouter needs at least one device");
        uint32_t total = 0;
        for (uint32_t w : weights_) {
            if (w == 0 || w > 64) throw std::invalid_argument("FrameRouter weights must be 1..64");
            total += w;
        }
        std::vector<int64_t> cur(weights_.size(), 0);
        for (uint32_t i = 0; i < total; ++i) {
            size_t best = 0;
            for (size_t d = 0; d < weights_.size(); ++d) {
                cur[d] += weights_[d];
                if (cur[d] > cur[best]) best = d;
            }
            cur[best] -= total;
            pattern_.push_back(uint32_t(best));
        }
    }

    // Parses "1:1", "4:5" ... (one weight per device).
    static std::vector<uint32_t> parseSplit(const std::string& s) {
        std::vector<uint32_t> w;
        size_t pos = 0;
        while (pos <= s.size()) {
            const size_t c = s.find(':', pos);
            const std::string part = s.substr(pos, c == std::string::npos ? std::string::npos : c - pos);
            if (part.empty() || part.find_first_not_of("0123456789") != std::string::npos)
                throw std::invalid_argument("bad split '" + s + "', use e.g. 1:1 or 4:5");
            w.push_back(uint32_t(std::stoul(part)));
            if (c == std::string::npos) break;
            pos = c + 1;
        }
        return w;
    }

    uint32_t deviceFor(uint64_t frame) const { return pattern_[frame % pattern_.size()]; }
    uint32_t deviceCount() const { return uint32_t(weights_.size()); }
    const std::vector<uint32_t>& weights() const { return weights_; }
    std::string splitString() const {
        std::string s;
        for (size_t i = 0; i < weights_.size(); ++i) s += (i ? ":" : "") + std::to_string(weights_[i]);
        return s;
    }

private:
    std::vector<uint32_t> weights_;
    std::vector<uint32_t> pattern_;  // one period of the frame -> device sequence
};

}  // namespace o2g::core
