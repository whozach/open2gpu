// Open2GPU core: constant frame limits used with tick pacing.
// SPDX-License-Identifier: MIT
//
// UnshownLimit: a frame may start only while fewer than N frames are started
// and not yet shown (or dropped). N is a constant or a user setting; it reads
// no time.
// StartCadence: a frame may start only one fixed period after the previous
// frame's start (below).
#pragma once

#include <climits>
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

// A frame may start no earlier than one period after the previous frame's
// start (the first frame: at any time). The period is configuration (with the
// tick pacer: its tick period, refresh period x tick-div); no frame time is
// read. Starts count from the previous actual start, not from a grid, so a
// late start moves the next one later.
class StartCadence {
public:
    explicit StartCadence(int64_t periodNs) : period_(periodNs) {
        if (periodNs <= 0) throw std::invalid_argument("StartCadence: period must be > 0");
    }
    // Earliest start of the next frame; INT64_MIN before the first start.
    int64_t earliestNs() const { return started_ ? next_ : INT64_MIN; }
    bool mayStart(int64_t nowNs) const { return nowNs >= earliestNs(); }
    // The next frame started at 'nowNs' (must be allowed by mayStart).
    void started(int64_t nowNs) {
        if (!mayStart(nowNs)) throw std::logic_error("StartCadence: start before the earliest start");
        if (nowNs > INT64_MAX - period_) throw std::overflow_error("StartCadence: time out of range");
        started_ = true;
        next_ = nowNs + period_;
    }
    int64_t periodNs() const { return period_; }

private:
    int64_t period_;
    bool started_ = false;
    int64_t next_ = 0;
};

}  // namespace o2g::core
