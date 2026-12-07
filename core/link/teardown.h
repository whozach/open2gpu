// Open2GPU core/link: shutting the link stack down in a safe order.
// SPDX-License-Identifier: MIT
//
// Rules every link object follows on shutdown (FrameLink, KeepAlive, Presenter):
//   1. Wait only for the object's own GPU work (its timelines / fences), with a
//      timeout. Never vkDeviceWaitIdle / vkQueueWaitIdle on a device or queue
//      the object does not own: the owner (e.g. DXVK) may be submitting.
//   2. If that wait fails (timeout, device lost), destroy NOTHING the GPU may
//      still touch: semaphores, command pools, buffers, imported memory and the
//      pinned host ring are abandoned on purpose (leaked until process exit).
//      Freeing memory a hung GPU still writes is how a hang becomes a crash.
//   3. shutdown() is idempotent; destructors call it.
//
// Order for the whole stack (shutdownLinkStack):
//   drain the link  ->  presenter  ->  link objects  ->  [quiet]  ->  KeepAlive
// KeepAlive goes last so the final copies and frees run with GPU1's link up,
// and GPU1 sees a single change of load, after all link traffic has stopped.
// The app destroys its own VkDevices after this returns.
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace o2g::link {

struct TeardownReport {
    bool drained = true;   // all of the object's own GPU work finished in time
    bool released = true;  // every object destroyed (false: abandoned on purpose, see detail)
    std::string detail;    // empty when clean
};

class FrameLink;
class KeepAlive;

struct ShutdownConfig {
    uint64_t drainTimeoutNs = 5'000'000'000ull;      // link and presenter
    uint64_t keepAliveTimeoutNs = 2'000'000'000ull;  // KeepAlive's last copy
    uint32_t quietMs = 0;  // pause after the link is gone, before KeepAlive stops (test runners: 1000)
};

struct ShutdownReport {
    std::vector<std::string> steps;  // the steps that ran, in order
    bool clean = true;               // all drained and released
    std::string detail;              // reports of the steps that were not clean
};

// The order itself, as callbacks (any may be empty). Every step runs even if
// an earlier one failed: each object protects itself (rule 2), and KeepAlive's
// thread must stop in any case. Testable without a GPU.
struct ShutdownSteps {
    std::function<TeardownReport()> drainLink, shutdownPresenter, shutdownLink;
    std::function<void()> quiet;
    std::function<TeardownReport()> stopKeepAlive;
};
ShutdownReport runShutdown(const ShutdownSteps& steps);

// The real stack. Any pointer may be null; the presenter (if any) is passed as
// a callback, e.g. [&] { return presenter.shutdown(cfg.drainTimeoutNs); }, so
// this file does not depend on present.cpp.
ShutdownReport shutdownLinkStack(FrameLink* link, KeepAlive* keepAlive, const ShutdownConfig& cfg = {},
                                 std::function<TeardownReport()> shutdownPresenter = {});

}  // namespace o2g::link
