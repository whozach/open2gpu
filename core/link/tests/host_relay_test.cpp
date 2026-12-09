// Open2GPU core/link: the host relay (link/host_relay.h) against a fake,
// thread-safe pair of timeline semaphores: no Vulkan driver, no GPU.
// The "GPU" is the test: it moves source values from its own thread.
// SPDX-License-Identifier: MIT
#include "link/host_relay.h"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

int gChecks = 0, gFailed = 0;
#define CHECK(c)                                                              \
    do {                                                                      \
        ++gChecks;                                                            \
        if (!(c)) {                                                           \
            ++gFailed;                                                        \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
        }                                                                     \
    } while (0)

using o2g::link::HostRelay;
using o2g::link::RelayEnd;

// Fake timelines: value per semaphore, every host signal recorded in order.
struct Fake {
    std::mutex mu;
    std::condition_variable cv;
    std::map<uint64_t, uint64_t> value;
    std::vector<std::pair<uint64_t, uint64_t>> signals;  // (semaphore, value) in order
    VkResult waitResult = VK_SUCCESS;     // != SUCCESS: every wait returns it at once
    VkResult signalResult = VK_SUCCESS;
    int waits = 0;
} F;

template <typename H>
H h(uint64_t v) {
    if constexpr (std::is_pointer_v<H>)
        return reinterpret_cast<H>(static_cast<uintptr_t>(v));
    else
        return static_cast<H>(v);
}
template <typename H>
uint64_t key(H s) {
    if constexpr (std::is_pointer_v<H>)
        return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(s));
    else
        return static_cast<uint64_t>(s);
}

VKAPI_ATTR VkResult VKAPI_CALL fakeWait(VkDevice, const VkSemaphoreWaitInfo* wi, uint64_t timeoutNs) {
    std::unique_lock<std::mutex> lk(F.mu);
    F.waits++;
    if (F.waitResult != VK_SUCCESS) return F.waitResult;
    const uint64_t s = key(wi->pSemaphores[0]), v = wi->pValues[0];
    const bool ok = F.cv.wait_for(lk, std::chrono::nanoseconds(timeoutNs), [&] { return F.value[s] >= v; });
    return ok ? VK_SUCCESS : VK_TIMEOUT;
}
// Manual mode: no time passes in a fake single-threaded driver.
VKAPI_ATTR VkResult VKAPI_CALL fakePoll(VkDevice, const VkSemaphoreWaitInfo* wi, uint64_t) {
    std::lock_guard<std::mutex> lk(F.mu);
    F.waits++;
    if (F.waitResult != VK_SUCCESS) return F.waitResult;
    return F.value[key(wi->pSemaphores[0])] >= wi->pValues[0] ? VK_SUCCESS : VK_TIMEOUT;
}
VKAPI_ATTR VkResult VKAPI_CALL fakeSignal(VkDevice, const VkSemaphoreSignalInfo* si) {
    std::lock_guard<std::mutex> lk(F.mu);
    if (F.signalResult != VK_SUCCESS) return F.signalResult;
    F.value[key(si->semaphore)] = si->value;
    F.signals.push_back({key(si->semaphore), si->value});
    F.cv.notify_all();
    return VK_SUCCESS;
}
void gpuSets(uint64_t sem, uint64_t v) {  // the source GPU reaches a value
    std::lock_guard<std::mutex> lk(F.mu);
    F.value[sem] = v;
    F.cv.notify_all();
}
void reset() {
    std::lock_guard<std::mutex> lk(F.mu);
    F.value.clear();
    F.signals.clear();
    F.waitResult = F.signalResult = VK_SUCCESS;
    F.waits = 0;
}
std::vector<std::pair<uint64_t, uint64_t>> signals() {
    std::lock_guard<std::mutex> lk(F.mu);
    return F.signals;
}

const uint64_t kSrc0 = 0x100, kDst1 = 0x200, kSrc1 = 0x300, kDst0 = 0x400;
RelayEnd end(uint64_t sem, uint64_t dev, PFN_vkWaitSemaphores w = fakeWait) {
    return RelayEnd{h<VkDevice>(dev), h<VkSemaphore>(sem), w, fakeSignal};
}

void testInOrder() {
    reset();
    HostRelay r(HostRelay::Mode::Thread, 5'000'000);
    // GPU0 -> GPU1 and back, as the layer posts them
    CHECK(r.post(end(kSrc0, 1), 1, end(kDst1, 2), 1));
    CHECK(r.post(end(kSrc1, 2), 4, end(kDst0, 1), 4));
    CHECK(r.post(end(kSrc0, 1), 2, end(kDst1, 2), 2));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK(signals().empty());  // nothing before its source
    CHECK(r.stats().pending == 3 && r.stats().posted == 3);
    gpuSets(kSrc0, 2);  // value 2 reached too, but the second job comes first
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    auto s = signals();
    CHECK(s.size() == 1 && s[0] == std::make_pair(kDst1, uint64_t(1)));
    gpuSets(kSrc1, 4);
    CHECK(r.drain(2'000'000'000ull));
    s = signals();
    CHECK(s.size() == 3);
    CHECK(s.size() == 3 && s[1] == std::make_pair(kDst0, uint64_t(4)) && s[2] == std::make_pair(kDst1, uint64_t(2)));
    const auto st = r.stats();
    CHECK(st.relayed == 3 && st.forced == 0 && st.pending == 0 && st.signalErrors == 0 && st.lastError.empty());
    CHECK(st.wakeToSignalNsMax <= st.wakeToSignalNsSum && st.wakeToSignalNsSum < 1'000'000'000ull);
    r.stop(false);
    CHECK(!r.post(end(kSrc0, 1), 3, end(kDst1, 2), 3));  // stopped: no more work
}

void testDrainTimeout() {
    reset();
    HostRelay r(HostRelay::Mode::Thread, 5'000'000);
    r.post(end(kSrc0, 1), 7, end(kDst1, 2), 1);
    CHECK(!r.drain(30'000'000ull));  // the source is not there
    gpuSets(kSrc0, 7);
    CHECK(r.drain(2'000'000'000ull));
    CHECK(r.stats().relayed == 1);
}

void testSourceFails() {
    reset();
    {
        std::lock_guard<std::mutex> lk(F.mu);
        F.waitResult = VK_ERROR_DEVICE_LOST;
    }
    HostRelay r(HostRelay::Mode::Thread, 5'000'000);
    r.post(end(kSrc0, 1), 1, end(kDst1, 2), 1);
    CHECK(r.drain(2'000'000'000ull));
    const auto st = r.stats();
    CHECK(st.forced == 1 && st.relayed == 0 && st.pending == 0);
    CHECK(st.lastError.find("VkResult -4") != std::string::npos && st.lastError.find("signalled anyway") != std::string::npos);
    auto s = signals();
    CHECK(s.size() == 1 && s[0] == std::make_pair(kDst1, uint64_t(1)));  // the destination is never left waiting
}

void testGiveUp() {
    reset();
    HostRelay r(HostRelay::Mode::Thread, 5'000'000, 60'000'000);  // no progress for 60 ms = failure
    const auto t0 = std::chrono::steady_clock::now();
    r.post(end(kSrc0, 1), 9, end(kDst1, 2), 3);
    CHECK(r.drain(5'000'000'000ull));
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(ms >= 55);
    const auto st = r.stats();
    CHECK(st.forced == 1 && st.lastError.find("not reached in 60 ms") != std::string::npos);
    CHECK(signals().size() == 1);
}

void testStopForce() {
    reset();
    HostRelay r(HostRelay::Mode::Thread, 5'000'000);
    r.post(end(kSrc0, 1), 1, end(kDst1, 2), 1);
    r.post(end(kSrc0, 1), 2, end(kDst1, 2), 2);
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    const auto t0 = std::chrono::steady_clock::now();
    r.stop(true);  // the first wait sees it within a slice
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    CHECK(ms < 1000);
    const auto st = r.stats();
    CHECK(st.forced == 2 && st.pending == 0 && st.relayed == 0);
    auto s = signals();
    CHECK(s.size() == 2 && s[0].second == 1 && s[1].second == 2);  // in order
}

void testStopWaits() {
    reset();
    HostRelay r(HostRelay::Mode::Thread, 5'000'000);
    r.post(end(kSrc0, 1), 1, end(kDst1, 2), 1);
    std::thread gpu([] {
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        gpuSets(kSrc0, 1);
    });
    r.stop(false);  // relays what is posted first
    gpu.join();
    const auto st = r.stats();
    CHECK(st.relayed == 1 && st.forced == 0);
}

void testDestructorForces() {
    reset();
    {
        HostRelay r(HostRelay::Mode::Thread, 5'000'000);
        r.post(end(kSrc0, 1), 5, end(kDst1, 2), 5);
    }
    auto s = signals();
    CHECK(s.size() == 1 && s[0] == std::make_pair(kDst1, uint64_t(5)));
}

void testSignalError() {
    reset();
    {
        std::lock_guard<std::mutex> lk(F.mu);
        F.signalResult = VK_ERROR_OUT_OF_HOST_MEMORY;
        F.value[kSrc0] = 1;
    }
    HostRelay r(HostRelay::Mode::Thread, 5'000'000);
    r.post(end(kSrc0, 1), 1, end(kDst1, 2), 1);
    CHECK(r.drain(2'000'000'000ull));
    const auto st = r.stats();
    CHECK(st.signalErrors == 1 && st.lastError.find("signal of value 1 failed") != std::string::npos);
}

void testManual() {
    reset();
    HostRelay r(HostRelay::Mode::Manual);
    r.post(end(kSrc0, 1, fakePoll), 1, end(kDst1, 2), 1);
    r.post(end(kSrc1, 2, fakePoll), 1, end(kDst0, 1), 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    CHECK(signals().empty());  // no thread: nothing moves by itself
    r.runPending();
    CHECK(signals().empty() && r.stats().pending == 2);  // the first source is not there: it stays first
    gpuSets(kSrc1, 1);
    r.runPending();
    CHECK(signals().empty());  // still in order
    gpuSets(kSrc0, 1);
    r.runPending();
    auto s = signals();
    CHECK(s.size() == 2 && s[0].first == kDst1 && s[1].first == kDst0);
    CHECK(r.stats().relayed == 2 && r.drain(0));
    r.post(end(kSrc0, 1, fakePoll), 2, end(kDst1, 2), 2);
    r.stop(false);  // runs what it can, forces the rest
    CHECK(r.stats().forced == 1);
}

}  // namespace

int main() {
    testInOrder();
    testDrainTimeout();
    testSourceFails();
    testGiveUp();
    testStopForce();
    testStopWaits();
    testDestructorForces();
    testSignalError();
    testManual();
    std::printf("host_relay_test: %d checks, %d failed\n", gChecks, gFailed);
    return gFailed ? 1 : 0;
}
