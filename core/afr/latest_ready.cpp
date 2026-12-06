// Open2GPU core: latest-ready release on a tick grid. SPDX-License-Identifier: MIT
#include "afr/latest_ready.h"

#include <stdexcept>

namespace o2g::core {

LatestReadyGrid::LatestReadyGrid(int64_t periodNs, int64_t phaseNs) : period_(periodNs), phase_(phaseNs) {
    if (periodNs <= 0) throw std::invalid_argument("LatestReadyGrid: period must be > 0");
}

void LatestReadyGrid::ready(uint64_t frame, int64_t readyNs) {
    if (any_ && frame <= last_) throw std::invalid_argument("LatestReadyGrid: frames must arrive in order");
    any_ = true;
    last_ = frame;
    waiting_.emplace_back(frame, readyNs);
}

LatestReadyGrid::Release LatestReadyGrid::tick(int64_t tickNs) {
    Release r;
    // Frames are in order; ready times can be out of order (one GPU's copy
    // finishes later). The newest frame ready by this tick is shown; every
    // older waiting frame is dropped, ready or not (it would be shown out of order).
    size_t newest = waiting_.size();
    for (size_t i = 0; i < waiting_.size(); ++i)
        if (waiting_[i].second <= tickNs) newest = i;
    if (newest == waiting_.size()) return r;
    for (size_t i = 0; i < newest; ++i) r.dropped.push_back(waiting_[i].first);
    r.shown = true;
    r.frame = waiting_[newest].first;
    waiting_.erase(waiting_.begin(), waiting_.begin() + long(newest) + 1);
    return r;
}

int64_t LatestReadyGrid::nextTickAtOrAfter(int64_t ns) const {
    const int64_t since = ns - phase_;
    int64_t k = since / period_;
    if (since % period_ != 0 && since > 0) ++k;
    return phase_ + k * period_;
}

}  // namespace o2g::core
