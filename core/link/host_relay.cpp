// Open2GPU core/link: the CPU hand-off between two GPUs (host_relay.h).
// SPDX-License-Identifier: MIT
#include "link/host_relay.h"

#include <algorithm>
#include <chrono>
#include <utility>

namespace o2g::link {
namespace {

uint64_t nowNs() {
    return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count());
}

}  // namespace

HostRelay::HostRelay(Mode mode, uint64_t sliceNs, uint64_t giveUpNs)
    : mode_(mode), sliceNs_(std::max<uint64_t>(sliceNs, 1'000'000)), giveUpNs_(giveUpNs) {
    if (mode_ == Mode::Thread) worker_ = std::thread([this] { loop(); });
}

HostRelay::~HostRelay() { stop(true); }

bool HostRelay::post(const RelayEnd& from, uint64_t fromValue, const RelayEnd& to, uint64_t toValue) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (stopping_) return false;
        jobs_.push_back({from, to, fromValue, toValue});
        st_.posted++;
        st_.pending++;
    }
    cv_.notify_one();
    return true;
}

void HostRelay::signal(const Job& j, bool forced, const std::string& why, uint64_t wakeNs) {
    VkSemaphoreSignalInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, nullptr, j.to.semaphore, j.toValue};
    const VkResult r = j.to.signal ? j.to.signal(j.to.device, &si) : VK_ERROR_INITIALIZATION_FAILED;
    const uint64_t took = forced ? 0 : nowNs() - wakeNs;
    std::lock_guard<std::mutex> lk(mu_);
    st_.pending--;
    if (r != VK_SUCCESS) {
        st_.signalErrors++;
        st_.lastError = "signal of value " + std::to_string(j.toValue) + " failed (VkResult " + std::to_string(r) + ")";
    }
    if (forced) {
        st_.forced++;
        st_.lastError = why;
    } else {
        st_.relayed++;
        st_.wakeToSignalNsSum += took;
        st_.wakeToSignalNsMax = std::max(st_.wakeToSignalNsMax, took);
    }
}

void HostRelay::runOne(const Job& j) {
    VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, nullptr, 0, 1, &j.from.semaphore, &j.fromValue};
    const uint64_t start = nowNs();
    for (;;) {
        const VkResult r = j.from.wait ? j.from.wait(j.from.device, &wi, sliceNs_) : VK_ERROR_INITIALIZATION_FAILED;
        if (r == VK_SUCCESS) {
            signal(j, false, {}, nowNs());
            return;
        }
        if (r != VK_TIMEOUT) {
            signal(j, true,
                   "source wait for value " + std::to_string(j.fromValue) + " failed (VkResult " + std::to_string(r) +
                       "); destination value " + std::to_string(j.toValue) + " signalled anyway",
                   0);
            return;
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (force_) break;
        }
        if (nowNs() - start >= giveUpNs_) {
            signal(j, true,
                   "source value " + std::to_string(j.fromValue) + " not reached in " +
                       std::to_string(giveUpNs_ / 1'000'000) + " ms; destination value " +
                       std::to_string(j.toValue) + " signalled anyway",
                   0);
            return;
        }
    }
    signal(j, true, "stopped before source value " + std::to_string(j.fromValue) + "; destination value " +
                        std::to_string(j.toValue) + " signalled anyway",
           0);
}

void HostRelay::loop() {
    for (;;) {
        Job j;
        bool force;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [&] { return stopping_ || !jobs_.empty(); });
            if (jobs_.empty()) return;  // stopping and nothing left
            j = jobs_.front();
            jobs_.pop_front();
            busy_ = true;
            force = force_;
        }
        if (force)
            signal(j, true, "stopped before source value " + std::to_string(j.fromValue) + "; destination value " +
                                std::to_string(j.toValue) + " signalled anyway",
                   0);
        else
            runOne(j);
        {
            std::lock_guard<std::mutex> lk(mu_);
            busy_ = false;
        }
        idle_.notify_all();
    }
}

void HostRelay::runPending() {
    if (mode_ != Mode::Manual) return;
    for (;;) {
        Job j;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (jobs_.empty()) return;
            j = jobs_.front();
        }
        VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, nullptr, 0, 1, &j.from.semaphore, &j.fromValue};
        const VkResult r = j.from.wait ? j.from.wait(j.from.device, &wi, sliceNs_) : VK_ERROR_INITIALIZATION_FAILED;
        if (r == VK_TIMEOUT) return;  // not reached yet: stays first, tried again at the next call
        {
            std::lock_guard<std::mutex> lk(mu_);
            jobs_.pop_front();
        }
        if (r == VK_SUCCESS)
            signal(j, false, {}, nowNs());
        else
            signal(j, true,
                   "source wait for value " + std::to_string(j.fromValue) + " failed (VkResult " + std::to_string(r) +
                       "); destination value " + std::to_string(j.toValue) + " signalled anyway",
                   0);
    }
}

bool HostRelay::drain(uint64_t timeoutNs) {
    if (mode_ == Mode::Manual) {
        runPending();
        std::lock_guard<std::mutex> lk(mu_);
        return jobs_.empty();
    }
    std::unique_lock<std::mutex> lk(mu_);
    return idle_.wait_for(lk, std::chrono::nanoseconds(timeoutNs), [&] { return jobs_.empty() && !busy_; });
}

void HostRelay::stop(bool force) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        stopping_ = true;
        force_ = force_ || force;
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
    if (mode_ == Mode::Manual && !force) runPending();
    // Manual mode, or anything left: never leave a destination waiting.
    std::deque<Job> left;
    {
        std::lock_guard<std::mutex> lk(mu_);
        left.swap(jobs_);
    }
    for (const Job& j : left)
        signal(j, true, "stopped before source value " + std::to_string(j.fromValue) + "; destination value " +
                            std::to_string(j.toValue) + " signalled anyway",
               0);
}

RelayStats HostRelay::stats() const {
    std::lock_guard<std::mutex> lk(mu_);
    return st_;
}

}  // namespace o2g::link
