// Open2GPU core platform layer: host clock and waiting until a time.
// SPDX-License-Identifier: MIT
//
// One clock for everything the core times: CLOCK_MONOTONIC on Linux,
// QueryPerformanceCounter on Windows, in nanoseconds. Frame logs, the pacer's
// show times and calibrated Vulkan timestamps (vk/device.cpp) all use it.
//
// Waiting: waitUntil() sleeps on the system's finest timer until a little
// before the deadline and busy-waits the rest. The algorithm is separate from
// the clock (WaitClock) so a test can run it on a fake clock. This file only
// waits for a time it is given; it decides no time (pacer firewall test).
#pragma once

#include <cstdint>

namespace o2g::core {

// The host clock in nanoseconds (the clock all Open2GPU frame logs use).
int64_t monotonicNs();

namespace platform {

int64_t wallClockNs();   // calendar time, for unique ids only (never for timing)
uint32_t processId();

// ticks of a counter running at 'perSecond' Hz -> ns, without overflow for any 63-bit tick count.
int64_t ticksToNs(uint64_t ticks, uint64_t perSecond);

// A raw value of the host time domain of calibrated Vulkan timestamps
// (VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR on Linux: ns already;
// VK_TIME_DOMAIN_QUERY_PERFORMANCE_COUNTER_KHR on Windows: counter ticks) -> monotonicNs().
int64_t hostTimestampToNs(uint64_t raw);

// The relative due time of a Windows waitable timer for a wait from 'nowNs' to
// 'targetNs': negative 100 ns units, rounded so the timer never fires early;
// 0 = the target has passed, do not wait.
int64_t relativeDue100ns(int64_t targetNs, int64_t nowNs);

class WaitClock {
public:
    virtual ~WaitClock() = default;
    virtual int64_t now() = 0;
    virtual void sleepUntil(int64_t ns) = 0;  // may wake late, or (some timers) a little early
};

// The real clock: monotonicNs() and the finest timer of the system
// (clock_nanosleep on CLOCK_MONOTONIC; on Windows a high-resolution waitable
// timer, or a plain waitable timer where that is missing).
WaitClock& systemClock();
const char* sleepMethod();  // which timer systemClock() sleeps on (for logs)

// Waits until 'deadlineNs': sleeps until deadlineNs - spinNs, then busy-waits
// to the deadline (spinNs > 0: less wake-up jitter, costs CPU). Never returns
// before the deadline. Returns how late it returned (>= 0).
int64_t waitUntil(WaitClock& clock, int64_t deadlineNs, int64_t spinNs = 0);

}  // namespace platform
}  // namespace o2g::core
