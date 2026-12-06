// Open2GPU core: frame pacing for AFR. SPDX-License-Identifier: MIT
//
// With two GPUs each taking T ms per frame, finished frames can arrive in
// uneven pairs (e.g. 2 ms then 18 ms apart) even though the average rate is
// one frame per T/2. The pacer holds back early frames so they are shown
// about T/2 apart. It never shows a frame before it is ready, and never holds
// one longer than maxHoldNs (bounds the added latency).
#pragma once

#include <cstdint>
#include <vector>

namespace o2g::core {

class FramePacer {
public:
    struct Options {
        uint32_t gpuCount = 2;
        double smoothing = 0.1;           // EMA weight of each new per-GPU frame time
        double slack = 0.99;              // aim slightly under the estimate
        // When every one of the last 2*gpuCount frames was held, the hold is
        // pure queueing (not phase correction): pull it in by up to this
        // fraction of the target interval per frame.
        double drain = 0.05;
        int64_t maxHoldNs = 33'000'000;   // never delay a frame more than this
        bool enabled = true;              // false: show every frame when it is ready
    };

    explicit FramePacer(const Options& opts);

    // 'readyNs' = when the frame rendered on 'gpu' finished (CLOCK_MONOTONIC).
    // Frames must be passed in display order. Returns when to show it.
    int64_t schedule(uint32_t gpu, int64_t readyNs);

    // Current target spacing between shown frames (0 = still warming up).
    int64_t targetIntervalNs() const;
    // Smoothed frame time of one GPU (0 = no estimate yet).
    double gpuFrameTimeNs(uint32_t gpu) const;
    void reset();

    // Process-wide counters (for tests: the default pacer must never use this class).
    static uint64_t instancesCreated();
    static uint64_t scheduleCalls();

private:
    Options opts_;
    std::vector<int64_t> lastReady_;   // per GPU, -1 = none
    std::vector<double> frameTimeNs_;  // per GPU EMA, 0 = none
    int64_t lastShown_ = -1;
    std::vector<int64_t> holds_;  // ring of recent holds (ns)
    size_t holdPos_ = 0, holdCount_ = 0;
};

}  // namespace o2g::core
