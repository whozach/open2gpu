// Open2GPU core: display-tick frame pacing. SPDX-License-Identifier: MIT
//
// Shows each finished frame on the first tick of a fixed cadence (the
// display's refresh period) at or after the frame is ready, at most one frame
// per tick, in display order - what a FIFO swapchain does on a fixed-refresh
// display. It keeps no timing state other than the grid's phase and the last
// tick used; the period is configuration and never changes.
#pragma once

#include <cstdint>

namespace o2g::core {

class TickPacer {
public:
    // Grid phase from the first frame's ready time.
    explicit TickPacer(int64_t periodNs);
    // Grid phase fixed by the caller: ticks at phaseNs + k * periodNs for every
    // integer k (for example a display's vblank clock, or 0 on CLOCK_MONOTONIC
    // for a virtual display clock). No frame time is used to place the grid.
    TickPacer(int64_t periodNs, int64_t phaseNs);
    // Frames in display order; returns when to show this one.
    int64_t schedule(int64_t readyNs);
    int64_t periodNs() const { return period_; }

private:
    int64_t period_;
    bool started_ = false;
    int64_t phase_ = 0;     // time of tick 0
    int64_t lastTick_ = 0;  // tick index of the last shown frame
};

}  // namespace o2g::core
