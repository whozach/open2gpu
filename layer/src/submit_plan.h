// Open2GPU layer: how one game queue submission is split over GPU0, GPU1 and
// the layer's order queue, keeping the game's semaphores and fences in app
// order (the strict rule). Pure logic, no Vulkan calls. SPDX-License-Identifier: MIT
//
// Lanes:
//   Game  - the game's queue on GPU0.
//   Twin  - the twin device's queue on GPU1.
//   Order - a queue of the layer's own on GPU0 (an extra queue on the game's
//           device). Every signal the game can see (its semaphores, its fence)
//           is made here, in the order the game submitted. A queue runs its
//           batches in order, and a signal covers everything before it in that
//           queue, so app order comes from the queue itself.
// Layer semaphores:
//   done0     - GPU0 timeline: game-lane work done; one value per game-lane batch.
//   twinSeen  - GPU0 timeline: GPU1 work seen on GPU0; set on the order lane
//               when GPU1's hand-off for that batch arrives.
//   twinDone  - GPU1 timeline: GPU1 batches done (the layer reuses hand-off
//               semaphores against it).
//   hand-offs - one-shot binary semaphores between the GPUs, as core/link's
//               FrameLink does it: signalled on one GPU, exported as a
//               sync_fd after that submit, imported (temporary) on the other
//               GPU and waited once there. In a plan they are markers with
//               the hand-off number as value: handOut1/handIn0 (GPU1 -> GPU0,
//               value = the GPU1 batch number) and handOut0/handIn1 (GPU0 ->
//               GPU1 bridges, value = the bridge number).
//
// The strict rule (the same as the D3D12 path's merged fence): a signal the
// game sees for ticket t happens only after every earlier ticket's work, on
// both GPUs, is done. Waits are not delayed beyond what the game asked for,
// except that a GPU1 batch that waits on a game semaphore also waits for the
// order lane to reach that point (it is never early, only possibly late).
// Semaphores from vkAcquireNextImageKHR are not waited on GPU1: the image is
// GPU0's; their wait moves to the order lane (and in the present path, to the
// copy into that image).
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace o2g::layer {

struct SemOp {
    uint64_t sem = 0;      // VkSemaphore as an integer
    uint64_t value = 0;    // timeline value (0 for binary)
    uint64_t stages = 0;   // wait stages (VkPipelineStageFlags2 bits)
    bool operator==(const SemOp& o) const { return sem == o.sem && value == o.value && stages == o.stages; }
};

struct PlanBatch {
    std::vector<uint64_t> cmdbufs;
    std::vector<SemOp> waits, signals;
    int32_t source = -1;  // the game batch it comes from (index in the call; the last one for a fence)
};

enum class Lane : uint8_t { Game, Twin, Order };

struct LaneSubmit {
    Lane lane = Lane::Game;
    std::vector<PlanBatch> batches;
    bool fence = false;  // the game's fence goes on this submit
};

struct LayerSems {
    uint64_t done0 = 0;     // GPU0 timeline
    uint64_t twinSeen = 0;  // GPU0 timeline
    uint64_t twinDone = 0;  // GPU1 timeline
    uint64_t handOut1 = 0;  // marker: GPU1 signals hand-off (value) to GPU0
    uint64_t handIn0 = 0;   // marker: GPU0 waits that hand-off
    uint64_t handOut0 = 0;  // marker: GPU0 signals bridge (value) to GPU1
    uint64_t handIn1 = 0;   // marker: GPU1 waits that bridge
};

constexpr uint64_t kAllCommands = 0x00010000ull;  // VK_PIPELINE_STAGE_ALL_COMMANDS_BIT (same bit in 2)

struct PlanCounters {
    uint64_t done0 = 0;   // last value given to done0
    uint64_t twin = 0;    // last GPU1 batch number (twinDone, twinSeen, hand-offs to GPU0)
    uint64_t bridge = 0;  // last bridge number (hand-offs to GPU1)
};

struct Plan {
    std::vector<LaneSubmit> submits;  // in the order the layer makes them (a hand-off is exported
                                      // after the submit that signals it, before the one that waits)
    PlanCounters after;               // counters once the plan is submitted
    uint32_t bridges = 0;             // GPU1 batches that wait on a game semaphore through the order lane
    uint32_t acquireWaitsMoved = 0;   // acquire semaphores waited on the order lane instead of GPU1
    std::string unsupported;          // non-empty: the plan cannot be made (the caller keeps the call as it is)
    bool both = false;                // planBoth: the game lane runs the game's own batches as well
};

class SubmitPlanner {
public:
    explicit SubmitPlanner(LayerSems s = {}) : s_(s) {}

    // One game vkQueueSubmit call (all its batches and its fence) for the GPU
    // that owns the current frame. `twinCmd` maps a game command buffer to its
    // twin (0 = none). `isAcquire` says whether a semaphore came from an
    // acquire and has not been waited yet. Nothing changes until commit().
    Plan plan(uint32_t gpu, const std::vector<PlanBatch>& game, bool fence,
              const std::function<uint64_t(uint64_t)>& twinCmd,
              const std::function<bool(uint64_t)>& isAcquire) const {
        Plan p;
        PlanCounters c = c_;
        if (gpu == 0)
            planGpu0(game, fence, c, p);
        else
            planGpu1(game, fence, twinCmd, isAcquire, c, p);
        p.after = c;
        return p;
    }
    // The same call on both GPUs (a broadcast: warm-up, or a write to an image
    // whose contents live across frames; src/frame_track.h). GPU0 runs the
    // game's batches on the game lane, taking all of their waits; GPU1 runs
    // the twins once GPU0's part is done (a bridge waits done0); the game's
    // signals and fence come after both, on the order lane.
    Plan planBoth(const std::vector<PlanBatch>& game, bool fence,
                  const std::function<uint64_t(uint64_t)>& twinCmd) const {
        Plan p;
        p.both = true;
        PlanCounters c = c_;
        LaneSubmit work{Lane::Game, {}, false};
        LaneSubmit bridges{Lane::Order, {}, false};
        LaneSubmit twin{Lane::Twin, {}, false};
        LaneSubmit order{Lane::Order, {}, false};
        for (size_t i = 0; i < game.size(); ++i) {
            const PlanBatch& g = game[i];
            PlanBatch t;
            t.source = static_cast<int32_t>(i);
            for (uint64_t cb : g.cmdbufs) {
                uint64_t tw = twinCmd ? twinCmd(cb) : 0;
                if (!tw) {
                    p.unsupported = "a command buffer without a twin";
                    return p;
                }
                t.cmdbufs.push_back(tw);
            }
            PlanBatch w;
            w.source = static_cast<int32_t>(i);
            w.cmdbufs = g.cmdbufs;
            w.waits = g.waits;
            w.signals.push_back({s_.done0, ++c.done0, 0});
            work.batches.push_back(w);
            PlanBatch b;
            b.source = static_cast<int32_t>(i);
            waitGpu0(b, c.done0);
            b.signals.push_back({s_.handOut0, ++c.bridge, 0});
            bridges.batches.push_back(b);
            p.bridges++;
            t.waits.push_back({s_.handIn1, c.bridge, kAllCommands});
            ++c.twin;
            t.signals.push_back({s_.handOut1, c.twin, 0});
            t.signals.push_back({s_.twinDone, c.twin, 0});
            twin.batches.push_back(t);
            PlanBatch o;  // relay: GPU1's part arrived; the game's signals of this batch go with it
            o.source = static_cast<int32_t>(i);
            o.waits.push_back({s_.handIn0, c.twin, kAllCommands});
            o.signals.push_back({s_.twinSeen, c.twin, 0});
            o.signals.insert(o.signals.end(), g.signals.begin(), g.signals.end());
            order.batches.push_back(o);
        }
        if (fence && game.empty()) {
            PlanBatch o;  // the fence covers everything earlier
            waitGpu0(o, c.done0);
            order.batches.push_back(o);
        }
        order.fence = fence;
        if (!work.batches.empty()) p.submits.push_back(work);
        if (!bridges.batches.empty()) p.submits.push_back(bridges);
        if (!twin.batches.empty()) p.submits.push_back(twin);
        if (!order.batches.empty()) p.submits.push_back(order);
        p.after = c;
        return p;
    }

    void commit(const Plan& p) { c_ = p.after; }
    const PlanCounters& counters() const { return c_; }
    const LayerSems& sems() const { return s_; }

private:
    // The strict rule for an order-lane batch: every earlier GPU1 batch has
    // its relay earlier in the order lane, so the lane's own order covers
    // GPU1; GPU0's game-lane work is covered by waiting for done0.
    void waitGpu0(PlanBatch& b, uint64_t done0) const {
        if (done0) b.waits.push_back({s_.done0, done0, kAllCommands});
    }

    void planGpu0(const std::vector<PlanBatch>& game, bool fence, PlanCounters& c, Plan& p) const {
        LaneSubmit work{Lane::Game, {}, false};
        LaneSubmit order{Lane::Order, {}, false};
        for (size_t i = 0; i < game.size(); ++i) {
            const PlanBatch& g = game[i];
            PlanBatch w;
            w.source = static_cast<int32_t>(i);
            w.cmdbufs = g.cmdbufs;
            w.waits = g.waits;
            w.signals.push_back({s_.done0, ++c.done0, 0});
            work.batches.push_back(w);
            if (!g.signals.empty()) {
                PlanBatch o;
                o.source = static_cast<int32_t>(i);
                waitGpu0(o, c.done0);
                o.signals = g.signals;
                order.batches.push_back(o);
            }
        }
        if (fence && (game.empty() || game.back().signals.empty())) {
            PlanBatch o;  // the fence covers all of this call and everything earlier
            o.source = static_cast<int32_t>(game.size()) - 1;
            waitGpu0(o, c.done0);
            order.batches.push_back(o);
        }
        order.fence = fence;
        if (!work.batches.empty()) p.submits.push_back(work);
        if (!order.batches.empty()) p.submits.push_back(order);
    }

    void planGpu1(const std::vector<PlanBatch>& game, bool fence, const std::function<uint64_t(uint64_t)>& twinCmd,
                  const std::function<bool(uint64_t)>& isAcquire, PlanCounters& c, Plan& p) const {
        LaneSubmit bridges{Lane::Order, {}, false};  // before the twin submit: their hand-offs are exported first
        LaneSubmit twin{Lane::Twin, {}, false};
        LaneSubmit order{Lane::Order, {}, false};    // after it: one relay batch per GPU1 batch
        const uint64_t done0AtStart = c.done0;      // GPU0 work submitted before this ticket
        for (size_t i = 0; i < game.size(); ++i) {
            const PlanBatch& g = game[i];
            PlanBatch t;
            t.source = static_cast<int32_t>(i);
            for (uint64_t cb : g.cmdbufs) {
                uint64_t tw = twinCmd ? twinCmd(cb) : 0;
                if (!tw) {
                    p.unsupported = "a command buffer without a twin";
                    return;
                }
                t.cmdbufs.push_back(tw);
            }
            std::vector<SemOp> bridgeWaits, acquireWaits;
            uint64_t bridgeStages = 0;
            for (const SemOp& w : g.waits) {
                if (isAcquire && isAcquire(w.sem)) {
                    acquireWaits.push_back(w);
                } else {
                    bridgeWaits.push_back(w);
                    bridgeStages |= w.stages;
                }
            }
            if (!bridgeWaits.empty()) {
                PlanBatch b;
                b.source = static_cast<int32_t>(i);
                b.waits = bridgeWaits;
                b.signals.push_back({s_.handOut0, ++c.bridge, 0});
                bridges.batches.push_back(b);
                t.waits.push_back({s_.handIn1, c.bridge, bridgeStages ? bridgeStages : kAllCommands});
                p.bridges++;
            }
            ++c.twin;
            t.signals.push_back({s_.handOut1, c.twin, 0});
            t.signals.push_back({s_.twinDone, c.twin, 0});
            twin.batches.push_back(t);
            // relay: GPU1's hand-off arrives on the order lane; the game's
            // signals of this batch go with it
            PlanBatch o;
            o.source = static_cast<int32_t>(i);
            o.waits.push_back({s_.handIn0, c.twin, kAllCommands});
            o.waits.insert(o.waits.end(), acquireWaits.begin(), acquireWaits.end());
            if (!g.signals.empty() && done0AtStart) o.waits.push_back({s_.done0, done0AtStart, kAllCommands});
            o.signals.push_back({s_.twinSeen, c.twin, 0});
            o.signals.insert(o.signals.end(), g.signals.begin(), g.signals.end());
            order.batches.push_back(o);
            p.acquireWaitsMoved += static_cast<uint32_t>(acquireWaits.size());
        }
        if (fence && (game.empty() || (game.back().signals.empty() && done0AtStart))) {
            PlanBatch o;  // the fence covers all of this call and everything earlier
            o.source = static_cast<int32_t>(game.size()) - 1;
            waitGpu0(o, done0AtStart);
            order.batches.push_back(o);
        }
        order.fence = fence;
        if (!bridges.batches.empty()) p.submits.push_back(bridges);
        if (!twin.batches.empty()) p.submits.push_back(twin);
        if (!order.batches.empty()) p.submits.push_back(order);
    }

    LayerSems s_;
    PlanCounters c_;
};

}  // namespace o2g::layer
