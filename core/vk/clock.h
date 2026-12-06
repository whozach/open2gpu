// Open2GPU core: host clock. SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <ctime>

namespace o2g::core {

// CLOCK_MONOTONIC in nanoseconds (the clock all Open2GPU frame logs use).
inline int64_t monotonicNs() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return int64_t(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}

}  // namespace o2g::core
