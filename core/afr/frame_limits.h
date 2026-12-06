// Open2GPU core: constant frame-count limits used with tick pacing.
// SPDX-License-Identifier: MIT
//
// UnshownLimit: a frame may start only while fewer than N frames are started
// and not yet shown (or dropped). N is a constant or a user setting; nothing
// here reads a time.
#pragma once

#include <cstdint>
#include <stdexcept>

namespace o2g::core {

class UnshownLimit {
public:
    explicit UnshownLimit(uint32_t maxUnshown) : max_(maxUnshown) {
        if (maxUnshown == 0) throw std::invalid_argument("UnshownLimit: N must be >= 1");
    }
    // 'started' = frames started so far, 'resolved' = frames shown or dropped so far.
    bool mayStart(uint64_t started, uint64_t resolved) const { return started - resolved < max_; }
    uint32_t max() const { return max_; }

private:
    uint32_t max_;
};

}  // namespace o2g::core
