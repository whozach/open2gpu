// Open2GPU core: frame pacing for AFR. SPDX-License-Identifier: MIT
#include "afr/pacer.h"

#include <algorithm>
#include <atomic>
#include <stdexcept>

namespace o2g::core {

namespace {
std::atomic<uint64_t> g_created{0}, g_scheduled{0};
}

uint64_t FramePacer::instancesCreated() { return g_created.load(std::memory_order_relaxed); }
uint64_t FramePacer::scheduleCalls() { return g_scheduled.load(std::memory_order_relaxed); }

FramePacer::FramePacer(const Options& opts) : opts_(opts) {
    g_created.fetch_add(1, std::memory_order_relaxed);
    if (opts_.gpuCount == 0) throw std::invalid_argument("FramePacer needs gpuCount >= 1");
    reset();
}

void FramePacer::reset() {
    lastReady_.assign(opts_.gpuCount, -1);
    frameTimeNs_.assign(opts_.gpuCount, 0.0);
    lastShown_ = -1;
    holds_.assign(size_t(2) * opts_.gpuCount, 0);
    holdPos_ = holdCount_ = 0;
}

double FramePacer::gpuFrameTimeNs(uint32_t gpu) const {
    return gpu < frameTimeNs_.size() ? frameTimeNs_[gpu] : 0.0;
}

int64_t FramePacer::targetIntervalNs() const {
    // Combined rate = sum of per-GPU rates; target spacing = 1 / combined rate.
    double rate = 0.0;
    for (double t : frameTimeNs_) {
        if (t <= 0.0) return 0;
        rate += 1.0 / t;
    }
    return rate > 0.0 ? int64_t(1.0 / rate) : 0;
}

int64_t FramePacer::schedule(uint32_t gpu, int64_t readyNs) {
    g_scheduled.fetch_add(1, std::memory_order_relaxed);
    if (gpu >= opts_.gpuCount) throw std::out_of_range("FramePacer: bad gpu index");

    // Per-GPU cadence: time between this GPU's consecutive finished frames.
    if (lastReady_[gpu] >= 0) {
        const double dt = double(readyNs - lastReady_[gpu]);
        if (dt > 0.0) {
            double& ema = frameTimeNs_[gpu];
            ema = (ema <= 0.0) ? dt : ema + opts_.smoothing * (dt - ema);
        }
    }
    lastReady_[gpu] = readyNs;

    int64_t show = readyNs;
    const int64_t target = targetIntervalNs();
    if (opts_.enabled && target > 0 && lastShown_ >= 0) {
        int64_t earliest = lastShown_ + int64_t(double(target) * opts_.slack);
        if (holdCount_ == holds_.size()) {
            const int64_t minHold = *std::min_element(holds_.begin(), holds_.end());
            if (minHold > 0)
                earliest -= std::min<int64_t>(minHold, int64_t(double(target) * opts_.drain));
        }
        // Fixing the phase between GPUs never needs more than one interval of
        // hold; a longer hold would only build a queue (latency creep).
        const int64_t holdLimit = std::min<int64_t>(opts_.maxHoldNs, target);
        show = std::max(readyNs, std::min(earliest, readyNs + holdLimit));
    }
    show = std::max(show, lastShown_);  // keep display order monotonic
    lastShown_ = show;
    holds_[holdPos_] = show - readyNs;
    holdPos_ = (holdPos_ + 1) % holds_.size();
    holdCount_ = std::min(holdCount_ + 1, holds_.size());
    return show;
}

}  // namespace o2g::core
