// Open2GPU layer: the history of one device's route state (off / on /
// GPU0 only / lost), so a run can show that routing stayed on, not just that
// it ended on. Pure logic, no Vulkan, no locks (the caller holds the route's
// submit lock). SPDX-License-Identifier: MIT
//
// The history starts when vkCreateDevice returns: `initial` is the state then
// (on when the route was set up, off otherwise). Every later change of state
// is counted; the first kKept are kept with the frame they happened in (the
// presents seen before the change, the same count as the device's `frame`).
// min / max cover the initial state and every later one. A state set again
// to the value it has is not a change. Changes before the start (the route's
// own set-up inside vkCreateDevice) only set the state the history starts
// from.
#pragma once

#include <cstdint>

namespace o2g::layer {

struct RouteChange {
    uint64_t frame = 0;
    uint32_t from = 0, to = 0;
};

struct RouteHistory {
    static constexpr uint32_t kKept = 16;

    bool started = false;
    uint32_t initial = 0, current = 0, min = 0, max = 0;
    uint64_t changes = 0;  // all changes after the start
    uint32_t kept = 0;     // entries in `first`
    RouteChange first[kKept];

    // vkCreateDevice is done: the state now is where the history starts.
    void start() {
        started = true;
        initial = min = max = current;
    }

    void set(uint32_t to, uint64_t frame) {
        if (!started) {
            current = to;
            return;
        }
        if (to == current) return;
        if (kept < kKept) first[kept++] = RouteChange{frame, current, to};
        ++changes;
        current = to;
        if (to < min) min = to;
        if (to > max) max = to;
    }

    uint64_t dropped() const { return changes - kept; }
};

}  // namespace o2g::layer
