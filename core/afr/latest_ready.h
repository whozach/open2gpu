// Open2GPU core: latest-ready release on a tick grid.
// SPDX-License-Identifier: MIT
//
// At each tick of a fixed grid, the newest frame that is ready by then is
// shown and every older frame still waiting is dropped, so the screen never
// shows a frame older than one that was ready. Inputs: the grid (period and
// phase: display or user setting) and, per frame, whether it is ready by the
// tick. On a real swapchain the present mode with this behaviour
// (VK_EXT_present_mode_fifo_latest_ready) does the same job.
// Note for later phases: a dropped frame's image must still reach the
// temporal history copy.
#pragma once

#include <cstdint>
#include <deque>
#include <utility>
#include <vector>

namespace o2g::core {

class LatestReadyGrid {
public:
    LatestReadyGrid(int64_t periodNs, int64_t phaseNs);

    // A frame finished at 'readyNs' (frames in order).
    void ready(uint64_t frame, int64_t readyNs);

    struct Release {
        bool shown = false;              // a frame is shown at this tick
        uint64_t frame = 0;              // which one
        std::vector<uint64_t> dropped;   // older frames dropped at this tick
    };
    // The tick at 'tickNs' (must be on the grid, increasing).
    Release tick(int64_t tickNs);

    // First grid tick at or after 'ns'.
    int64_t nextTickAtOrAfter(int64_t ns) const;
    int64_t periodNs() const { return period_; }

private:
    int64_t period_, phase_;
    bool any_ = false;
    uint64_t last_ = 0;  // last frame number given to ready()
    std::deque<std::pair<uint64_t, int64_t>> waiting_;  // (frame, ready time), in order
};

}  // namespace o2g::core
