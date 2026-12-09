// Open2GPU core/link: the CPU hand-off between two GPUs ("host relay").
// SPDX-License-Identifier: MIT
//
// Where no semaphore can be shared between the two GPUs (Windows: every Win32
// semaphore handle type needs the same deviceUUID on both sides, see
// docs/windows-link.md), the CPU carries the signal over:
//   1. the source GPU signals a timeline semaphore of its own device (value v);
//   2. the destination's work is submitted at once, waiting on a timeline
//      semaphore of the destination device for value w (a wait before its
//      signal, which timeline semaphores allow);
//   3. a worker thread waits on the CPU for the source value, then signals the
//      destination value from the host (vkSignalSemaphore). It never submits,
//      so it needs no queue and no lock of the caller.
// Every value moves once, in the order post() got them (one worker, FIFO).
//
// A destination waiting on a value that never comes would hang its queue. So
// when the source wait fails (device lost, or no progress for `giveUpNs`), or
// stop(force) drops pending work, the destination value is signalled anyway
// ("forced"): the destination's work then runs on data that may be
// incomplete, which is counted, never hidden (stats().forced).
//
// The cost the CPU adds per hand-off is measured: wake-up to signal, from the
// moment the source wait returned to the moment vkSignalSemaphore returned
// (steady clock, ns).
//
// Manual mode (tests only): no thread; runPending() does the same work in the
// calling thread, so a single-threaded fake driver can run it.
#pragma once

#include <vulkan/vulkan.h>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

namespace o2g::link {

// One side of a relay: a timeline semaphore and the commands of its device.
struct RelayEnd {
    VkDevice device = VK_NULL_HANDLE;
    VkSemaphore semaphore = VK_NULL_HANDLE;  // a timeline semaphore of `device`
    PFN_vkWaitSemaphores wait = nullptr;
    PFN_vkSignalSemaphore signal = nullptr;
};

struct RelayStats {
    uint64_t posted = 0;
    uint64_t relayed = 0;         // source reached, destination signalled
    uint64_t forced = 0;          // destination signalled without the source (failure or stop)
    uint64_t signalErrors = 0;    // vkSignalSemaphore failed (the destination may wait forever)
    uint64_t wakeToSignalNsSum = 0, wakeToSignalNsMax = 0;  // over `relayed`
    uint64_t pending = 0;         // posted, not yet relayed or forced
    std::string lastError;        // the last failure, "" if none
};

class HostRelay {
public:
    enum class Mode { Thread, Manual };
    // sliceNs: one source wait (so stop() is seen); giveUpNs: no source progress for this long = failure.
    explicit HostRelay(Mode mode = Mode::Thread, uint64_t sliceNs = 100'000'000ull,
                       uint64_t giveUpNs = 10'000'000'000ull);
    ~HostRelay();  // stop(true): nothing may stay waiting on a value of this relay
    HostRelay(const HostRelay&) = delete;
    HostRelay& operator=(const HostRelay&) = delete;

    // Signal `to` with toValue once `from` reached fromValue. false after stop().
    bool post(const RelayEnd& from, uint64_t fromValue, const RelayEnd& to, uint64_t toValue);
    // Manual mode: relay everything posted, in order, in this thread. Thread mode: no-op.
    void runPending();
    // Wait until nothing is pending (Thread mode; Manual mode runs it). false on timeout.
    bool drain(uint64_t timeoutNs);
    // Stop the worker. force: every pending destination is signalled without
    // waiting; else pending work is still relayed (each wait as usual) first.
    void stop(bool force);
    RelayStats stats() const;
    Mode mode() const { return mode_; }

private:
    struct Job {
        RelayEnd from, to;
        uint64_t fromValue = 0, toValue = 0;
    };
    Mode mode_;
    uint64_t sliceNs_, giveUpNs_;
    mutable std::mutex mu_;
    std::condition_variable cv_, idle_;
    std::deque<Job> jobs_;
    bool stopping_ = false, force_ = false, busy_ = false;
    RelayStats st_;
    std::thread worker_;

    void loop();
    void runOne(const Job& j);  // without mu_ held
    void signal(const Job& j, bool forced, const std::string& why, uint64_t wakeNs);
};

}  // namespace o2g::link
