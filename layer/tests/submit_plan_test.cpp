// Open2GPU layer: the submit plan (src/submit_plan.h) run on a simulated pair
// of GPUs (tests/gpu_sim.h) with random completion orders. Checks the strict
// rule: a signal the game sees for ticket t comes after all work of tickets
// <= t and after every earlier game-visible signal; waits are honoured; no
// binary semaphore is misused; nothing deadlocks; GPU0 is not held up by
// GPU1's earlier frame. No Vulkan. SPDX-License-Identifier: MIT
#include "gpu_sim.h"
#include "submit_plan.h"

#include <cstdio>
#include <iterator>
#include <map>
#include <set>
#include <utility>

using namespace o2g::layer;

namespace {

int gChecks = 0, gFailed = 0;
std::string gTest;
#define CHECK(cond)                                                                                  \
    do {                                                                                             \
        ++gChecks;                                                                                   \
        if (!(cond)) {                                                                               \
            ++gFailed;                                                                               \
            std::fprintf(stderr, "FAIL [%s] %s:%d: %s\n", gTest.c_str(), __FILE__, __LINE__, #cond); \
        }                                                                                            \
    } while (0)

enum Q { kGame = 0, kTwin = 1, kOrder = 2, kPresent = 3 };
const LayerSems kSems{1, 2, 3, 4, 5, 6, 7};
// Hand-off markers become one binary semaphore pair per hand-off number.
constexpr uint64_t kHandOut1 = 100000, kHandIn0 = 200000, kHandOut0 = 300000, kHandIn1 = 400000;
constexpr uint64_t kAppSem = 1000, kAppFence = 9000, kTwinCmd = 50000;

bool isApp(uint64_t obj) { return obj >= kAppSem && obj < 10000; }

// Tags: (ticket * 8 + game batch) * 4 + lane; game batch 7 = none (a fence-only call).
int tagOf(int ticket, Lane l, int batch = 7) { return (ticket * 8 + (batch < 0 ? 7 : batch)) * 4 + static_cast<int>(l); }
int ticketOf(int tag) { return tag / 32; }
int batchOf(int tag) { return (tag / 4) % 8; }
Lane laneOf(int tag) { return static_cast<Lane>(tag % 4); }

struct Options {
    int frames = 200;
    int maxInFlight = 2;        // frames the game lets run ahead (fence ring)
    bool chains = true;         // binary semaphores between submits of one frame
    bool timelines = true;      // a timeline semaphore from each frame to the next
    bool fenceOnly = true;      // vkQueueSubmit(0 batches, fence) now and then
    bool trailing = true;       // a submit without signals after the frame's last signal
    bool twin = true;           // false: every frame on GPU0
    int broadcastPct = 0;       // submits run on both GPUs (planBoth), in percent
    int movePct = 0;            // GPU1 frames moved to GPU0 after their first submit (catch-up), in percent
    uint32_t seed = 1;
};

struct Run {
    sim::Gpu gpu;
    SubmitPlanner planner{kSems};
    std::set<uint64_t> acquired;                  // acquire semaphores not yet waited
    std::map<uint64_t, int> appSignalTicket;      // last ticket that signals an app semaphore (binary)
    std::vector<std::vector<std::pair<uint64_t, uint64_t>>> ticketWaits;  // per ticket: (sem, value)
    std::vector<int> ticketGpu;
    int tickets = 0;
    uint64_t twinBatches = 0, gameBatches = 0, bridges = 0, moved = 0, both = 0, caughtUp = 0;
    bool deadlock = false;
    std::mt19937 rng;

    Run(uint32_t seed) : rng(seed) {
        gpu.queueDevice(kTwin, 1);
        gpu.semaphore(kSems.done0, true);
        gpu.semaphore(kSems.twinSeen, true);
        gpu.semaphore(kSems.twinDone, true, 0, 1);
    }

    // A plan's hand-off marker as the semaphore the layer would use for it.
    SemOp real(const SemOp& op) {
        auto pair = [&](uint64_t out, uint64_t in, int outDev, bool isIn) {
            uint64_t a = out + op.value, b = in + op.value;
            if (!gpu.known(a)) {
                gpu.semaphore(a, false, 0, outDev);
                gpu.semaphore(b, false, 0, 1 - outDev);
                gpu.share(a, b);
            }
            return SemOp{isIn ? b : a, 0, op.stages};
        };
        if (op.sem == kSems.handOut1) return pair(kHandOut1, kHandIn0, 1, false);
        if (op.sem == kSems.handIn0) return pair(kHandOut1, kHandIn0, 1, true);
        if (op.sem == kSems.handOut0) return pair(kHandOut0, kHandIn1, 0, false);
        if (op.sem == kSems.handIn1) return pair(kHandOut0, kHandIn1, 0, true);
        return op;
    }

    void emit(const Plan& p, int ticket, uint64_t fence) {
        for (const LaneSubmit& s : p.submits) {
            std::vector<sim::Batch> bs;
            for (const PlanBatch& b : s.batches) {
                sim::Batch x;
                x.cmdbufs = b.cmdbufs;
                for (const SemOp& w : b.waits) x.waits.push_back(real(w));
                for (const SemOp& sg : b.signals) x.signals.push_back(real(sg));
                x.tag = tagOf(ticket, s.lane, b.source);
                bs.push_back(x);
                if (s.lane == Lane::Twin) twinBatches++;
                if (s.lane == Lane::Game) gameBatches++;
            }
            int q = s.lane == Lane::Game ? kGame : s.lane == Lane::Twin ? kTwin : kOrder;
            if (s.fence && bs.empty()) {
                sim::Batch x;
                x.tag = tagOf(ticket, s.lane, -1);
                bs.push_back(x);
            }
            gpu.submit(q, bs, s.fence ? fence : 0);
        }
    }

    // One game vkQueueSubmit on the frame's GPU.
    void submit(uint32_t g, const std::vector<PlanBatch>& batches, uint64_t fence, bool onBoth = false) {
        int ticket = tickets++;
        std::vector<std::pair<uint64_t, uint64_t>> waits;
        for (const PlanBatch& b : batches)
            for (const SemOp& w : b.waits) waits.push_back({w.sem, w.value});
        ticketWaits.push_back(waits);
        ticketGpu.push_back(static_cast<int>(g));
        auto twinOf = [](uint64_t cb) { return cb + kTwinCmd; };
        Plan p = onBoth ? planner.planBoth(batches, fence != 0, twinOf)
                        : planner.plan(g, batches, fence != 0, twinOf, [&](uint64_t s) { return acquired.count(s) != 0; });
        both += onBoth;
        CHECK(p.unsupported.empty());
        planner.commit(p);
        bridges += p.bridges;
        for (const PlanBatch& b : batches) {
            for (const SemOp& w : b.waits) acquired.erase(w.sem);
            for (const SemOp& s : b.signals) appSignalTicket[s.sem] = ticket;
        }
        emit(p, ticket, fence);
    }
};

// The game: per frame, acquire (binary semaphore from a ring of 3), 1-3
// submits (the first waits the acquire semaphore; optional binary chain
// between them; optional timeline from the previous frame; the last signals
// render-done and the frame's fence), present (waits render-done).
void playGame(Run& r, const Options& o, std::vector<std::string>* problems) {
    sim::Gpu& gpu = r.gpu;
    const int ring = 3;
    for (int i = 0; i < ring; ++i) {
        gpu.semaphore(kAppSem + i, false);        // acquire
        gpu.semaphore(kAppSem + 10 + i, false);   // render done
        gpu.semaphore(kAppSem + 20 + i, false);   // chain A
        gpu.semaphore(kAppSem + 30 + i, false);   // chain B
        gpu.fence(kAppFence + i, false);
    }
    gpu.semaphore(kAppSem + 100, true);  // the game's own timeline
    gpu.fence(kAppFence + 50, false);
    std::vector<int> fenceOnlyTickets;
    uint64_t tl = 0;
    std::vector<bool> fenceUsed(ring, false);
    std::uniform_int_distribution<int> d3(1, 3), d10(0, 9);
    for (int f = 0; f < o.frames; ++f) {
        int slot = f % ring;
        uint64_t fence = kAppFence + slot;
        // the game waits for the fence of the frame that used this slot
        int inFlightSlot = (f - o.maxInFlight) >= 0 ? (f - o.maxInFlight) % ring : -1;
        if (inFlightSlot >= 0 && fenceUsed[inFlightSlot]) {
            uint64_t fw = kAppFence + inFlightSlot;
            if (!gpu.runUntil(r.rng, [&] { return gpu.fenceSignaled(fw); })) {
                r.deadlock = true;
                problems->push_back("deadlock waiting for the fence of frame " + std::to_string(f - o.maxInFlight));
                return;
            }
        }
        if (fenceUsed[slot]) {
            uint64_t fw = kAppFence + slot;
            if (!gpu.runUntil(r.rng, [&] { return gpu.fenceSignaled(fw); })) {
                r.deadlock = true;
                problems->push_back("deadlock at frame " + std::to_string(f));
                return;
            }
            gpu.resetFence(fw);
        }
        uint32_t g = o.twin ? static_cast<uint32_t>(f % 2) : 0u;
        uint64_t acq = kAppSem + slot;
        // the presentation engine hands the image back once its last present ran
        if (!gpu.runUntil(r.rng, [&] { return gpu.pending(kPresent) + 1 < static_cast<size_t>(ring); })) {
            r.deadlock = true;
            problems->push_back("deadlock waiting for a present at frame " + std::to_string(f));
            return;
        }
        gpu.externalSignal(acq);
        r.acquired.insert(acq);
        if (o.fenceOnly && d10(r.rng) == 0) {
            // "wait for everything so far": a fence-only submit, waited at once
            const uint64_t fw = kAppFence + 50;
            r.submit(g, {}, fw);
            fenceOnlyTickets.push_back(r.tickets - 1);
            if (!gpu.runUntil(r.rng, [&] { return gpu.fenceSignaled(fw); })) {
                r.deadlock = true;
                problems->push_back("deadlock on a fence-only submit at frame " + std::to_string(f));
                return;
            }
            gpu.resetFence(fw);
        }
        int n = d3(r.rng);
        std::uniform_int_distribution<int> d100(0, 99);
        // a GPU1 frame that moves to GPU0 at submit `moveAt` (its earlier command buffers caught up first)
        const int moveAt = g == 1 && n > 1 && d100(r.rng) < o.movePct ? 1 + d100(r.rng) % (n - 1) : -1;
        std::vector<uint64_t> gpu1Only;
        bool chain = o.chains && n > 1 && d10(r.rng) < 5;
        bool useTl = o.timelines && f > 0 && d10(r.rng) < 4 && tl > 0;
        for (int j = 0; j < n; ++j) {
            PlanBatch b;
            b.cmdbufs = {static_cast<uint64_t>(100 + slot * 10 + j)};
            if (j == 0) b.waits.push_back({acq, 0, 0x400});  // color attachment output
            if (j == 0 && useTl) b.waits.push_back({kAppSem + 100, tl, 0x1});
            if (chain && j > 0) b.waits.push_back({kAppSem + (j == 1 ? 20 : 30) + slot, 0, 0x1});
            if (chain && j + 1 < n) b.signals.push_back({kAppSem + (j == 0 ? 20 : 30) + slot, 0, 0});
            bool last = j + 1 == n;
            if (last) {
                b.signals.push_back({kAppSem + 10 + slot, 0, 0});
                if (o.timelines) b.signals.push_back({kAppSem + 100, ++tl, 0});
            }
            std::vector<PlanBatch> call{b};
            // sometimes two batches in one call
            if (!last && d10(r.rng) < 3) {
                PlanBatch b2;
                b2.cmdbufs = {static_cast<uint64_t>(100 + slot * 10 + j + 5)};
                call.push_back(b2);
            }
            uint32_t gj = moveAt >= 0 && j >= moveAt ? 0u : g;
            if (j == moveAt && !gpu1Only.empty()) {
                PlanBatch cu;  // the layer's catch-up: after the frame's relays on the order lane
                cu.cmdbufs = gpu1Only;
                cu.waits.push_back({kSems.twinSeen, r.planner.counters().twin, kAllCommands});
                call.insert(call.begin(), cu);
                r.caughtUp++;
            }
            const bool onBoth = o.broadcastPct && d100(r.rng) < o.broadcastPct && !(j == moveAt && !gpu1Only.empty());
            if (gj == 1 && !onBoth)
                for (const PlanBatch& x : call) gpu1Only.insert(gpu1Only.end(), x.cmdbufs.begin(), x.cmdbufs.end());
            r.submit(gj, call, last ? fence : 0, onBoth);
        }
        if (o.fenceOnly && d10(r.rng) == 1) r.submit(g, {}, 0);  // an empty call: nothing to do
        if (o.trailing && d10(r.rng) < 2) {
            // work after the frame's last signal, with no signal of its own
            PlanBatch t;
            t.cmdbufs = {static_cast<uint64_t>(100 + slot * 10 + 9)};
            r.submit(g, {t}, 0);
        }
        fenceUsed[slot] = true;
        // present: waits render-done on GPU0's present queue
        sim::Batch pb;
        pb.waits.push_back({kAppSem + 10 + slot, 0, 0});
        pb.tag = -1;
        gpu.submit(kPresent, {pb});
    }
    if (!gpu.runUntil(r.rng, [&] { return gpu.idle(); })) {
        r.deadlock = true;
        problems->push_back("deadlock at the end: pending game " + std::to_string(gpu.pending(kGame)) + " twin " +
                            std::to_string(gpu.pending(kTwin)) + " order " + std::to_string(gpu.pending(kOrder)) +
                            " present " + std::to_string(gpu.pending(kPresent)));
    }
}

// Check the strict rule and the waits on the event log.
void checkOrder(const Run& r, std::vector<std::string>* problems) {
    const auto& ev = r.gpu.events();
    auto add = [&](const std::string& m) {
        if (problems->size() < 20) problems->push_back(m);
    };
    // When each (ticket, game batch) finished its work (the last of its GPU batches).
    std::map<std::pair<int, int>, uint64_t> finished;
    for (const auto& e : ev)
        if (e.kind == sim::Event::Run && e.tag >= 0 && laneOf(e.tag) != Lane::Order) {
            uint64_t& f = finished[{ticketOf(e.tag), batchOf(e.tag)}];
            if (e.time > f) f = e.time;
        }
    // Latest finish over all keys up to and including each key.
    std::map<std::pair<int, int>, uint64_t> upTo;
    uint64_t m = 0;
    for (auto& [k, f] : finished) {
        if (f > m) m = f;
        upTo[k] = m;
    }
    int maxSignalledTicket = -1;
    std::map<uint64_t, uint64_t> appMax;  // sem -> highest game-visible value so far (binary: 1)
    for (const auto& e : ev) {
        if (e.kind == sim::Event::Run && e.tag >= 0 && laneOf(e.tag) != Lane::Order) {
            int t = ticketOf(e.tag);
            // the game's waits of this ticket were met before its work ran
            for (auto [s, v] : r.ticketWaits[t]) {
                if (s < kAppSem + 10) continue;  // acquire semaphores: the presentation engine's
                auto it = appMax.find(s);
                if (it == appMax.end() || it->second < (v ? v : 1))
                    add("ticket " + std::to_string(t) + " ran before its wait on " + std::to_string(s));
            }
        }
        if ((e.kind == sim::Event::Signal || e.kind == sim::Event::Fence) && isApp(e.obj) && e.tag >= 0) {
            int t = ticketOf(e.tag), b = batchOf(e.tag);
            // all work of earlier tickets, and of this ticket's batches up to this one, has run
            auto it = upTo.upper_bound({t, b});
            if (it != upTo.begin() && std::prev(it)->second > e.time)
                add("signal of ticket " + std::to_string(t) + " batch " + std::to_string(b) +
                    " before earlier work finished");
            if (t < maxSignalledTicket)
                add("signal of ticket " + std::to_string(t) + " after one of ticket " + std::to_string(maxSignalledTicket));
            if (t > maxSignalledTicket) maxSignalledTicket = t;
            if (e.kind == sim::Event::Signal && e.value > appMax[e.obj]) appMax[e.obj] = e.value;
        }
    }
}

void runCase(const char* name, Options o) {
    gTest = name;
    Run r(o.seed);
    std::vector<std::string> problems;
    playGame(r, o, &problems);
    checkOrder(r, &problems);
    CHECK(!r.deadlock);
    CHECK(problems.empty());
    CHECK(r.gpu.violations().empty());
    for (const auto& v : r.gpu.violations()) std::fprintf(stderr, "  sim: %s\n", v.c_str());
    for (size_t i = 0; i < problems.size() && i < 5; ++i) std::fprintf(stderr, "  %s\n", problems[i].c_str());
    CHECK(r.gpu.idle());
    if (o.twin) CHECK(r.twinBatches > 0 && r.gameBatches > 0);
    else CHECK(r.twinBatches == 0);
    if (o.broadcastPct) CHECK(r.both > 0);
    if (o.movePct) CHECK(r.caughtUp > 0);
}

// GPU0's next frame is not held up by GPU1's frame, and its signals are.
void testOverlap() {
    gTest = "overlap: GPU0 frame 2 runs while GPU1 frame 1 is stalled";
    Run r(7);
    sim::Gpu& gpu = r.gpu;
    gpu.semaphore(kAppSem, false);
    gpu.semaphore(kAppSem + 1, false);
    gpu.semaphore(kAppSem + 2, false);
    gpu.fence(kAppFence + 0);
    gpu.fence(kAppFence + 1);
    gpu.fence(kAppFence + 2);
    for (int f = 0; f < 3; ++f) {
        gpu.externalSignal(kAppSem + f);
        r.acquired.insert(kAppSem + f);
        PlanBatch b;
        b.cmdbufs = {static_cast<uint64_t>(100 + f)};
        b.waits.push_back({kAppSem + static_cast<uint64_t>(f), 0, 0x400});
        r.submit(static_cast<uint32_t>(f % 2), {b}, kAppFence + f);
    }
    // GPU1 never moves: frame 0 completes; frame 2's work runs; fences 1 and 2 stay unsignalled
    bool frame2Ran = gpu.runUntil(r.rng, [&] {
        for (auto& e : gpu.events())
            if (e.kind == sim::Event::Run && e.tag == tagOf(2, Lane::Game, 0)) return true;
        return false;
    }, {kTwin});
    CHECK(frame2Ran);
    gpu.runUntil(r.rng, [] { return false; }, {kTwin});  // everything else that can move
    CHECK(gpu.fenceSignaled(kAppFence + 0));
    CHECK(!gpu.fenceSignaled(kAppFence + 1) && !gpu.fenceSignaled(kAppFence + 2));  // strict: 2 waits for 1
    CHECK(gpu.pending(kGame) == 0);  // the game's queue is not blocked
    // GPU1 moves: everything completes in order
    CHECK(gpu.runUntil(r.rng, [&] { return gpu.idle(); }));
    CHECK(gpu.fenceSignaled(kAppFence + 1) && gpu.fenceSignaled(kAppFence + 2));
    CHECK(gpu.violations().empty());
}

// The plan's shape for single calls.
void testShapes() {
    gTest = "plan shapes";
    SubmitPlanner p(kSems);
    auto none = [](uint64_t) { return false; };
    auto twin = [](uint64_t cb) { return cb + 1; };
    PlanBatch b;
    b.cmdbufs = {10};
    b.waits = {{1001, 0, 0x400}};
    b.signals = {{1002, 0, 0}};
    // GPU0: the work on the game's queue with done0, the signal on the order lane
    Plan g0 = p.plan(0, {b}, true, twin, none);
    CHECK(g0.submits.size() == 2 && g0.submits[0].lane == Lane::Game && g0.submits[1].lane == Lane::Order);
    if (g0.submits.size() != 2 || g0.submits[0].batches.size() != 1 || g0.submits[1].batches.size() != 1) return;
    CHECK(g0.submits[0].batches[0].waits == b.waits && g0.submits[0].batches[0].signals.size() == 1 &&
          g0.submits[0].batches[0].signals[0].sem == kSems.done0 && g0.submits[0].batches[0].signals[0].value == 1);
    CHECK(!g0.submits[0].fence && g0.submits[1].fence);
    CHECK(g0.submits[1].batches[0].signals == b.signals);
    CHECK(g0.submits[1].batches[0].waits.size() == 1 && g0.submits[1].batches[0].waits[0].sem == kSems.done0);
    CHECK(p.counters().done0 == 0);  // nothing until commit
    p.commit(g0);
    // GPU1: bridge for the game semaphore (order lane, first), twin work, relay with the signals
    Plan g1 = p.plan(1, {b}, true, twin, none);
    CHECK(g1.submits.size() == 3);
    if (g1.submits.size() != 3) return;
    const LaneSubmit &br = g1.submits[0], &tw = g1.submits[1], &rl = g1.submits[2];
    CHECK(br.lane == Lane::Order && tw.lane == Lane::Twin && rl.lane == Lane::Order);
    CHECK(!br.fence && !tw.fence && rl.fence);
    if (br.batches.size() != 1 || tw.batches.size() != 1 || rl.batches.size() != 1) {
        CHECK(false);
        return;
    }
    CHECK(g1.bridges == 1);
    CHECK((br.batches[0].waits == b.waits && br.batches[0].signals == std::vector<SemOp>{{kSems.handOut0, 1, 0}}));
    CHECK(tw.batches[0].cmdbufs == std::vector<uint64_t>{11});
    CHECK((tw.batches[0].waits == std::vector<SemOp>{{kSems.handIn1, 1, 0x400}}));
    CHECK((tw.batches[0].signals == std::vector<SemOp>{{kSems.handOut1, 1, 0}, {kSems.twinDone, 1, 0}}));
    const PlanBatch& relay = rl.batches[0];
    CHECK((relay.signals == std::vector<SemOp>{{kSems.twinSeen, 1, 0}, {1002, 0, 0}}));
    CHECK((relay.waits == std::vector<SemOp>{{kSems.handIn0, 1, kAllCommands}, {kSems.done0, 1, kAllCommands}}));
    // acquire semaphores are not waited on GPU1: the relay waits them
    Plan g1a = p.plan(1, {b}, false, twin, [](uint64_t s) { return s == 1001; });
    CHECK(g1a.bridges == 0 && g1a.acquireWaitsMoved == 1 && g1a.submits.size() == 2);
    if (g1a.submits.size() == 2 && g1a.submits[0].batches.size() == 1 && g1a.submits[1].batches.size() == 1) {
        CHECK(g1a.submits[0].lane == Lane::Twin && g1a.submits[0].batches[0].waits.empty());
        bool acq = false;
        for (auto& w : g1a.submits[1].batches[0].waits) acq |= w.sem == 1001;
        CHECK(acq);
    }
    // no twin for a command buffer: no plan
    Plan bad = p.plan(1, {b}, false, [](uint64_t) { return uint64_t(0); }, none);
    CHECK(!bad.unsupported.empty());
    // a fence-only call on either GPU waits for everything so far
    p.commit(g1);
    Plan f0 = p.plan(0, {}, true, twin, none);
    Plan f1 = p.plan(1, {}, true, twin, none);
    for (const Plan* f : {&f0, &f1}) {
        CHECK(f->submits.size() == 1 && f->submits[0].lane == Lane::Order && f->submits[0].fence);
        if (f->submits.size() != 1 || f->submits[0].batches.empty()) continue;
        // GPU1's batch is covered by its relay earlier in the order lane
        CHECK((f->submits[0].batches[0].waits == std::vector<SemOp>{{kSems.done0, 1, kAllCommands}}));
    }
    // an empty call without a fence: nothing at all
    CHECK(p.plan(0, {}, false, twin, none).submits.empty() && p.plan(1, {}, false, twin, none).submits.empty());
    // a GPU0 call without signals or fence: only the game's queue
    PlanBatch plain;
    plain.cmdbufs = {10};
    Plan pl = p.plan(0, {plain}, false, twin, none);
    CHECK(pl.submits.size() == 1 && pl.submits[0].lane == Lane::Game);

    gTest = "plan shapes: both GPUs";
    // GPU0 runs the game's batch with its waits; a bridge waits done0; GPU1 runs the twin
    // after it; the relay carries the game's signals and the fence
    SubmitPlanner q(kSems);
    Plan bo = q.planBoth({b}, true, twin);
    CHECK(bo.both && bo.unsupported.empty() && bo.bridges == 1 && bo.submits.size() == 4);
    if (bo.submits.size() == 4 && bo.submits[0].batches.size() == 1 && bo.submits[1].batches.size() == 1 &&
        bo.submits[2].batches.size() == 1 && bo.submits[3].batches.size() == 1) {
        const PlanBatch &w = bo.submits[0].batches[0], &br2 = bo.submits[1].batches[0], &t = bo.submits[2].batches[0],
                        &o = bo.submits[3].batches[0];
        CHECK(bo.submits[0].lane == Lane::Game && bo.submits[1].lane == Lane::Order && bo.submits[2].lane == Lane::Twin &&
              bo.submits[3].lane == Lane::Order);
        CHECK(!bo.submits[0].fence && !bo.submits[1].fence && !bo.submits[2].fence && bo.submits[3].fence);
        CHECK(w.cmdbufs == b.cmdbufs && w.waits == b.waits && (w.signals == std::vector<SemOp>{{kSems.done0, 1, 0}}));
        CHECK((br2.waits == std::vector<SemOp>{{kSems.done0, 1, kAllCommands}}) &&
              (br2.signals == std::vector<SemOp>{{kSems.handOut0, 1, 0}}));
        CHECK(t.cmdbufs == std::vector<uint64_t>{11} && (t.waits == std::vector<SemOp>{{kSems.handIn1, 1, kAllCommands}}));
        CHECK((t.signals == std::vector<SemOp>{{kSems.handOut1, 1, 0}, {kSems.twinDone, 1, 0}}));
        CHECK((o.waits == std::vector<SemOp>{{kSems.handIn0, 1, kAllCommands}}) &&
              (o.signals == std::vector<SemOp>{{kSems.twinSeen, 1, 0}, {1002, 0, 0}}));
    } else {
        CHECK(false);
    }
    CHECK(bo.after.done0 == 1 && bo.after.twin == 1 && bo.after.bridge == 1 && q.counters().done0 == 0);
    CHECK(!q.planBoth({b}, false, [](uint64_t) { return uint64_t(0); }).unsupported.empty());  // no twin: no plan
    Plan bf = q.planBoth({}, true, twin);  // fence only
    CHECK(bf.submits.size() == 1 && bf.submits[0].lane == Lane::Order && bf.submits[0].fence);
    CHECK(q.planBoth({}, false, twin).submits.empty());
}

}  // namespace

int main() {
    testShapes();
    testOverlap();
    for (uint32_t seed = 1; seed <= 40; ++seed) {
        Options o;
        o.seed = seed;
        o.maxInFlight = 1 + static_cast<int>(seed % 3);
        runCase(("random game, seed " + std::to_string(seed)).c_str(), o);
    }
    Options plain;
    plain.chains = plain.timelines = plain.fenceOnly = plain.trailing = false;
    runCase("plain frames", plain);
    Options gpu0;
    gpu0.twin = false;
    runCase("all on GPU0", gpu0);
    for (uint32_t seed = 1; seed <= 40; ++seed) {
        Options o;
        o.seed = seed;
        o.maxInFlight = 1 + static_cast<int>(seed % 3);
        o.broadcastPct = 30;
        o.movePct = 40;
        runCase(("random game with broadcasts and moved frames, seed " + std::to_string(seed)).c_str(), o);
    }
    Options allBoth;
    allBoth.broadcastPct = 100;
    runCase("every submit on both GPUs", allBoth);
    Options longRun;
    longRun.frames = 20000;
    longRun.maxInFlight = 3;
    longRun.seed = 99;
    runCase("20000 frames", longRun);
    std::printf("submit_plan_test: %d checks, %d failed\n", gChecks, gFailed);
    return gFailed ? 1 : 0;
}
