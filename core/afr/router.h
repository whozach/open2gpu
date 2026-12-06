// Open2GPU core: which GPU renders which frame. SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <stdexcept>

namespace o2g::core {

// Alternate frame rendering: frame N goes to device N % deviceCount.
// deviceCount == 1 is plain single-GPU rendering through the same code path.
class FrameRouter {
public:
    explicit FrameRouter(uint32_t deviceCount) : n_(deviceCount) {
        if (n_ == 0) throw std::invalid_argument("FrameRouter needs at least one device");
    }
    uint32_t deviceFor(uint64_t frame) const { return uint32_t(frame % n_); }
    uint32_t deviceCount() const { return n_; }

private:
    uint32_t n_;
};

}  // namespace o2g::core
