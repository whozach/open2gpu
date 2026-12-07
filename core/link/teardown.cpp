// Open2GPU core/link: shutdown order. SPDX-License-Identifier: MIT
#include "link/teardown.h"

#include "link/frame_link.h"
#include "link/keep_alive.h"

#include <chrono>
#include <thread>
#include <utility>

namespace o2g::link {

ShutdownReport runShutdown(const ShutdownSteps& s) {
    ShutdownReport rep;
    auto step = [&](const char* name, const std::function<TeardownReport()>& fn) {
        if (!fn) return;
        rep.steps.push_back(name);
        TeardownReport r = fn();
        if (!r.drained || !r.released) {
            rep.clean = false;
            rep.detail += (rep.detail.empty() ? "" : "; ") + std::string(name) + ": " +
                          (r.detail.empty() ? std::string("not clean") : r.detail);
        }
    };
    step("drain link", s.drainLink);
    step("presenter", s.shutdownPresenter);
    step("link", s.shutdownLink);
    if (s.quiet) {
        rep.steps.push_back("quiet");
        s.quiet();
    }
    step("keepalive", s.stopKeepAlive);
    return rep;
}

ShutdownReport shutdownLinkStack(FrameLink* link, KeepAlive* keepAlive, const ShutdownConfig& cfg,
                                 std::function<TeardownReport()> shutdownPresenter) {
    ShutdownSteps s;
    if (link) {
        s.drainLink = [&] {
            TeardownReport r;
            r.drained = link->drain(cfg.drainTimeoutNs, &r.detail);
            return r;
        };
        s.shutdownLink = [&] { return link->shutdown(cfg.drainTimeoutNs); };
    }
    s.shutdownPresenter = std::move(shutdownPresenter);
    if (cfg.quietMs) s.quiet = [&] { std::this_thread::sleep_for(std::chrono::milliseconds(cfg.quietMs)); };
    if (keepAlive) s.stopKeepAlive = [&] { return keepAlive->shutdown(cfg.keepAliveTimeoutNs); };
    return runShutdown(s);
}

}  // namespace o2g::link
