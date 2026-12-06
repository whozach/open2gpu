// Open2GPU core: display-tick frame pacing. SPDX-License-Identifier: MIT
#include "afr/tick_pacer.h"

#include <algorithm>
#include <stdexcept>

namespace o2g::core {

TickPacer::TickPacer(int64_t periodNs) : period_(periodNs) {
    if (periodNs <= 0) throw std::invalid_argument("TickPacer: period must be > 0");
}

int64_t TickPacer::schedule(int64_t readyNs) {
    if (!started_) {
        started_ = true;
        phase_ = readyNs;
        lastTick_ = 0;
        return readyNs;
    }
    const int64_t since = readyNs - phase_;
    int64_t k = since <= 0 ? 0 : (since + period_ - 1) / period_;  // first tick at or after ready
    k = std::max(k, lastTick_ + 1);                                // one frame per tick
    lastTick_ = k;
    return phase_ + k * period_;
}

}  // namespace o2g::core
