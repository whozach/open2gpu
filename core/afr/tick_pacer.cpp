// Open2GPU core: display-tick frame pacing. SPDX-License-Identifier: MIT
#include "afr/tick_pacer.h"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace o2g::core {

TickPacer::TickPacer(int64_t periodNs) : period_(periodNs) {
    if (periodNs <= 0) throw std::invalid_argument("TickPacer: period must be > 0");
}

TickPacer::TickPacer(int64_t periodNs, int64_t phaseNs) : TickPacer(periodNs) {
    started_ = true;
    phase_ = phaseNs;
    lastTick_ = std::numeric_limits<int64_t>::min() / 2;  // no tick used yet
}

int64_t TickPacer::schedule(int64_t readyNs) {
    if (!started_) {
        started_ = true;
        phase_ = readyNs;
        lastTick_ = 0;
        return readyNs;
    }
    // First tick at or after ready: ceil((ready - phase) / period), also for ready < phase.
    const int64_t since = readyNs - phase_;
    int64_t k = since / period_;
    if (since % period_ != 0 && since > 0) ++k;
    k = std::max(k, lastTick_ + 1);                                // one frame per tick
    lastTick_ = k;
    return phase_ + k * period_;
}

}  // namespace o2g::core
