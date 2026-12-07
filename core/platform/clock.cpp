// Open2GPU core platform layer: host clock and waiting (see clock.h). SPDX-License-Identifier: MIT
#include "platform/clock.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
#else
#include <unistd.h>

#include <cerrno>
#include <ctime>
#endif

namespace o2g::core {

namespace platform {

int64_t ticksToNs(uint64_t ticks, uint64_t perSecond) {
    if (perSecond == 0) return 0;
    const uint64_t whole = ticks / perSecond, rest = ticks % perSecond;
    // rest < perSecond, so rest * 1e9 fits in 64 bits for any counter up to ~18 GHz
    return int64_t(whole * 1000000000ull + rest * 1000000000ull / perSecond);
}

int64_t relativeDue100ns(int64_t targetNs, int64_t nowNs) {
    if (targetNs <= nowNs) return 0;
    return -((targetNs - nowNs + 99) / 100);
}

int64_t waitUntil(WaitClock& clock, int64_t deadlineNs, int64_t spinNs) {
    if (spinNs < 0) spinNs = 0;
    int64_t now = clock.now();
    if (deadlineNs - spinNs > now) {
        clock.sleepUntil(deadlineNs - spinNs);
        now = clock.now();
    }
    while (now < deadlineNs) now = clock.now();  // the last part (and any early wake-up) by busy-waiting
    return now - deadlineNs;
}

}  // namespace platform

#ifdef _WIN32

namespace {
int64_t qpcFrequency() {
    static const int64_t f = [] {
        LARGE_INTEGER q;
        QueryPerformanceFrequency(&q);  // fixed at boot; never fails on XP and later
        return int64_t(q.QuadPart);
    }();
    return f;
}

// One timer per thread (a waitable timer must not be shared by threads that wait at the same time).
struct ThreadTimer {
    HANDLE h = nullptr;
    bool highRes = false;
    ThreadTimer() {
        h = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        highRes = h != nullptr;
        if (!h) h = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);  // before Windows 10 1803
    }
    ~ThreadTimer() {
        if (h) CloseHandle(h);
    }
};
ThreadTimer& threadTimer() {
    thread_local ThreadTimer t;
    return t;
}

class SystemClock final : public platform::WaitClock {
public:
    int64_t now() override { return monotonicNs(); }
    void sleepUntil(int64_t ns) override {
        const int64_t due = platform::relativeDue100ns(ns, monotonicNs());
        if (due == 0) return;
        ThreadTimer& t = threadTimer();
        LARGE_INTEGER li;
        li.QuadPart = due;
        if (t.h && SetWaitableTimer(t.h, &li, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(t.h, INFINITE);
        } else {
            Sleep(DWORD((-due + 9999) / 10000));  // no timer at all: whole milliseconds
        }
    }
};
}  // namespace

int64_t monotonicNs() {
    LARGE_INTEGER q;
    QueryPerformanceCounter(&q);
    return platform::ticksToNs(uint64_t(q.QuadPart), uint64_t(qpcFrequency()));
}

namespace platform {
int64_t wallClockNs() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);  // 100 ns units since 1601
    const uint64_t t = (uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    return int64_t((t - 116444736000000000ull) * 100ull);
}
uint32_t processId() { return uint32_t(GetCurrentProcessId()); }
int64_t hostTimestampToNs(uint64_t raw) { return ticksToNs(raw, uint64_t(qpcFrequency())); }
WaitClock& systemClock() {
    static SystemClock c;
    return c;
}
const char* sleepMethod() {
    return threadTimer().highRes ? "high-resolution waitable timer"
                                 : (threadTimer().h ? "waitable timer" : "Sleep");
}
}  // namespace platform

#else  // POSIX

namespace {
class SystemClock final : public platform::WaitClock {
public:
    int64_t now() override { return monotonicNs(); }
    void sleepUntil(int64_t ns) override {
        if (ns <= 0) return;
        const timespec ts{time_t(ns / 1000000000LL), long(ns % 1000000000LL)};
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {
        }
    }
};
}  // namespace

int64_t monotonicNs() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return int64_t(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}

namespace platform {
int64_t wallClockNs() {
    timespec ts{};
    clock_gettime(CLOCK_REALTIME, &ts);
    return int64_t(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
}
uint32_t processId() { return uint32_t(getpid()); }
int64_t hostTimestampToNs(uint64_t raw) { return int64_t(raw); }
WaitClock& systemClock() {
    static SystemClock c;
    return c;
}
const char* sleepMethod() { return "clock_nanosleep (CLOCK_MONOTONIC, absolute)"; }
}  // namespace platform

#endif

}  // namespace o2g::core
