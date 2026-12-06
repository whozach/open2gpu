// Open2GPU core: automatic AFR split. SPDX-License-Identifier: MIT
//
// A fixed split (e.g. 2:3) fits one desktop load. The display GPU also draws
// the desktop, and that load changes while a game runs, so the split has to
// follow it. SplitController measures how long a frame really takes on each
// GPU (including other apps' work that ran in between) and keeps the share of
// frames per GPU so that:
//   * the other GPU(s) are fully used and set the pace, and
//   * the display GPU is loaded to about 'headroom' (default 85%) of what it
//     could do, so desktop bursts land in slack instead of stalling the
//     in-order frame stream.
// It changes slowly (rate limit + dead band + median windows), so short noise
// does not make it flip back and forth.
//
// Routing with fractional shares: each frame goes to the device with the
// largest credit (credit += share every frame, -1 for the chosen device).
// With shares 0.4/0.6 this gives the same evenly spread 2:3 pattern as
// FrameRouter.
#pragma once

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace o2g::core {

class SplitController {
public:
    struct Options {
        uint32_t gpuCount = 2;
        bool adaptive = true;        // false: shares stay at 'initialShares'
        std::vector<double> initialShares;  // empty = equal
        double headroom = 0.85;      // target load of the display GPU (device 0)
        uint32_t window = 48;        // cost samples per GPU used for the median
        uint32_t minSamples = 12;    // per GPU, before the first change
        uint32_t updateEvery = 24;   // frames between updates
        double maxStep = 0.02;       // largest share change per update
        double deadband = 0.015;     // ignore smaller target changes
        double minShare = 0.05;      // never starve a GPU completely (keeps it measured)
        // Two GPUs: > 0 = the display GPU's share is only ever a/b with b <= snapPeriod
        // (1:1, 2:3, 1:2, 1:3, ...), so frames follow a short regular pattern;
        // the controller moves one step per update: up as soon as the target
        // share reaches the next allowed share, down only when the target is
        // more than 'snapMargin' below the current one. 0 = continuous shares.
        uint32_t snapPeriod = 0;
        double snapMargin = 0.015;
    };

    explicit SplitController(const Options& opts);

    // Device for the next frame (does not advance).
    uint32_t peek() const;
    // The next frame was given to peek(); advance the credits.
    void commit();

    // One finished frame on 'gpu'. costNs = how long the GPU was busy with it,
    // counted from when it could start (max of its submit time and the end of
    // the GPU's previous frame) to its end: includes other apps' work that
    // ran in between, excludes idle time. Calls update() itself.
    void observe(uint32_t gpu, int64_t costNs);

    const std::vector<double>& shares() const { return shares_; }
    // Median cost of one frame on 'gpu' over the window (0 = not enough data).
    double costNs(uint32_t gpu) const;
    // Shares the controller is moving toward (equals shares() when fixed).
    const std::vector<double>& target() const { return target_; }
    uint64_t updates() const { return updates_; }  // number of share changes
    std::string sharesString() const;              // "0.40:0.60"

private:
    void update();
    void updateSnapped(double target0);
    std::vector<double> snaps_;  // allowed display-GPU shares, ascending

    Options opts_;
    std::vector<double> shares_, target_, credit_;
    std::vector<std::deque<int64_t>> costs_;
    uint64_t observed_ = 0, updates_ = 0;
};

}  // namespace o2g::core
