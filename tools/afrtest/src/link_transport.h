// Open2GPU afrtest: FrameTransport on top of core/link's FrameLink (pinned
// host ring imported into both GPUs, copy engines, sync_fd hand-off).
// SPDX-License-Identifier: MIT
// Small adapter kept here until core/link ships its own.
#pragma once

#include "afr/transport.h"
#include "link/frame_link.h"
#include "metrics/dist.h"

#include <algorithm>
#include <deque>
#include <mutex>
#include <utility>
#include <vector>

namespace afrtest {

class LinkTransport final : public o2g::core::FrameTransport {
public:
    LinkTransport(o2g::core::Device& src, o2g::core::Device& dst, VkExtent2D extent, VkFormat format,
                  uint32_t bytesPerPixel, uint32_t slots, o2g::link::SyncMode sync)
        : link_(src, dst, makeCfg(extent, bytesPerPixel, slots, sync)), extent_(extent), format_(format),
          frameIds_(size_t(4) * std::max<uint32_t>(1, slots)) {}

    const char* name() const override {
        return link_.syncMode() == o2g::link::SyncMode::SyncFd ? "link-syncfd" : "link-cpuwait";
    }

    Done send(uint64_t frame, VkImage src, VkSemaphore srcReady, uint64_t srcReadyValue, VkImage dst,
              VkImageLayout dstFinalLayout) override {
        std::lock_guard<std::mutex> lk(mu_);  // the link is used from one thread at a time
        harvest();
        const o2g::link::Ticket t = link_.send(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, srcReady,
                                               srcReadyValue, dst, dstFinalLayout, extent_, format_);
        pending_.push_back(t.id);
        frameIds_[t.id % frameIds_.size()] = {frame, t.id};
        return {t.dstTimeline, t.dstValue};
    }

    // Per-frame copy time for the frame logs. try_lock: with --submit-thread a
    // send() may be waiting for a free slot; then this frame is "not measured"
    // rather than holding up the present loop.
    int64_t copyNs(uint64_t frame) override {
        std::unique_lock<std::mutex> lk(mu_, std::try_to_lock);
        if (!lk.owns_lock()) return 0;
        for (const auto& [f, id] : frameIds_) {
            if (f != frame || id == 0) continue;
            o2g::link::Timing tm;
            if (!link_.timing(id, tm) || tm.srcBegin <= 0 || tm.dstEnd <= tm.srcBegin) return 0;
            return tm.dstEnd - tm.srcBegin;
        }
        return 0;
    }

    Stats stats() const override {
        std::lock_guard<std::mutex> lk(mu_);
        const_cast<LinkTransport*>(this)->harvest();
        Stats st;
        const size_t n = ms_.count();
        st.copies = n;
        st.slowCopies = slow_;
        if (n) {
            st.p50Ms = ms_.rank(n / 2);
            st.p95Ms = ms_.rank(std::min(n - 1, size_t(double(n) * 0.95)));
        }
        return st;
    }

    std::string describe() const { return link_.describe(); }

private:
    static o2g::link::FrameLinkConfig makeCfg(VkExtent2D e, uint32_t bpp, uint32_t slots,
                                              o2g::link::SyncMode sync) {
        o2g::link::FrameLinkConfig c;
        c.slotBytes = VkDeviceSize(e.width) * e.height * bpp;
        c.slots = slots;
        c.sync = sync;
        c.timestamps = true;
        return c;
    }
    // Copy time = GPU1 copy-out start -> GPU0 copy-in end (GPU timestamps).
    void harvest() {
        while (!pending_.empty()) {
            o2g::link::Timing tm;
            if (!link_.timing(pending_.front(), tm)) {
                // Not finished yet, or already dropped from the link's history.
                if (pending_.size() > 4 * link_.config().slots) {
                    pending_.pop_front();
                    continue;
                }
                break;
            }
            const double ms = double(tm.dstEnd - tm.srcBegin) / 1e6;
            ms_.add(ms);
            slow_ += ms > 6.0;
            pending_.pop_front();
        }
    }

    o2g::link::FrameLink link_;
    VkExtent2D extent_;
    VkFormat format_;
    std::vector<std::pair<uint64_t, uint64_t>> frameIds_;  // (frame, link transfer id) of recent sends
    mutable std::mutex mu_;
    std::deque<uint64_t> pending_;
    o2g::core::Dist ms_;  // fixed size for long runs
    uint64_t slow_ = 0;
};

}  // namespace afrtest
