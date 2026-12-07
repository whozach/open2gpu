// Open2GPU layer tests: a small GPU model to run submissions on, with no
// Vulkan at all. Queues run their batches in order (a batch whose waits are not
// met blocks the queue, as on the target GPUs); binary and timeline semaphores;
// fences; a semaphore can share its payload with another one (an import over
// the link). The test decides which queue moves next, so any completion order
// can be tried. Misuse a driver would not catch is counted as a violation.
// It also tracks Vulkan's happens-before through semaphores only (queue order
// alone orders nothing): an outside signal can carry a token, and each batch
// that runs learns the tokens its waits reach (`onRun`). A signal covers its
// batch and everything earlier on its queue, as the specification says.
// SPDX-License-Identifier: MIT
#pragma once

#include "submit_plan.h"

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <string>
#include <vector>

namespace sim {

using o2g::layer::SemOp;

struct Batch {
    std::vector<uint64_t> cmdbufs;
    std::vector<SemOp> waits, signals;
    uint64_t fence = 0;  // set on the last batch of a submit that has a fence
    int tag = -1;        // free for the test (e.g. the game ticket)
};

struct Event {
    enum Kind { Run, Signal, Fence } kind;
    int queue = 0;
    uint64_t obj = 0;    // semaphore or fence
    uint64_t value = 0;  // timeline value (binary: 1)
    int tag = -1;
    uint64_t time = 0;
};

class Gpu {
public:
    // ---- objects --------------------------------------------------------------
    // A semaphore object of `device` (0 = GPU0, 1 = GPU1).
    void semaphore(uint64_t s, bool timeline, uint64_t initial = 0, int device = 0) {
        Sem& x = sem_[s];
        x.timeline = timeline;
        x.value = initial;
        alias_[s] = s;
        semDevice_[s] = device;
    }
    // A queue of `device` (queues not named here are GPU0's).
    void queueDevice(int queue, int device) { queueDevice_[queue] = device; }
    // `b` shares `a`'s payload from now on (an imported semaphore).
    void share(uint64_t a, uint64_t b) { alias_[b] = root(a); }
    int deviceOf(uint64_t s) const {
        auto it = semDevice_.find(s);
        return it == semDevice_.end() ? 0 : it->second;
    }

    // vkGetSemaphoreFdKHR with a sync_fd: the payload of `src` (signalled,
    // or its pending signal) moves to a new hidden semaphore that any device
    // may wait once; `src` is unsignalled. Returns the hidden semaphore.
    uint64_t exportSyncFd(uint64_t src) {
        uint64_t h = nextHidden_++;
        semaphore(h, false, 0, -1);
        Sem& x = sem_[root(src)];
        Sem& y = sem_[h];
        if (x.timeline) {
            violation("sync_fd export of timeline semaphore " + name(src));
            return h;
        }
        // a pending signal not yet run moves to the hidden semaphore
        for (auto& [q, d] : q_)
            for (Batch& b : d)
                for (SemOp& s : b.signals)
                    if (root(s.sem) == root(src)) {
                        s.sem = h;
                        x.unclaimed--;
                        y.unclaimed++;
                        return h;
                    }
        if (x.value) {
            x.value = 0;
            x.unclaimed--;
            y.value = 1;
            y.unclaimed++;
            y.deps = x.deps;
            return h;
        }
        violation("sync_fd export of " + name(src) + " with no signal submitted");
        return h;
    }
    // No submitted batch still waits on `s` (a temporary import may be replaced).
    bool waitsDone(uint64_t s) const {
        for (auto& [q, d] : q_)
            for (const Batch& b : d)
                for (const SemOp& w : b.waits)
                    if (root(w.sem) == root(s)) return false;
        return true;
    }
    void fence(uint64_t f, bool signaled = false) { fence_[f] = signaled; }

    bool known(uint64_t s) const { return alias_.count(s) != 0; }
    bool isTimeline(uint64_t s) const {
        auto it = sem_.find(root(s));
        return it != sem_.end() && it->second.timeline;
    }
    uint64_t value(uint64_t s) const {
        auto it = sem_.find(root(s));
        return it == sem_.end() ? 0 : it->second.value;
    }
    bool binarySignaled(uint64_t s) const {
        auto it = sem_.find(root(s));
        return it != sem_.end() && !it->second.timeline && it->second.value != 0;
    }
    bool fenceSignaled(uint64_t f) const {
        auto it = fence_.find(f);
        return it != fence_.end() && it->second;
    }
    void resetFence(uint64_t f) { fence_[f] = false; }

    // A signal from outside the queues (the presentation engine after an
    // acquire, or the host): counted as submitted and done at once.
    // `token` (non-zero): what a batch waiting this signal is ordered after.
    void externalSignal(uint64_t s, uint64_t value = 1, uint64_t token = 0) {
        Sem& x = sem_[root(s)];
        std::set<uint64_t> d;
        if (token) d.insert(token);
        if (x.timeline) x.depsAt[value] = d;
        else x.deps = d;
        if (!x.timeline) {
            if (x.unclaimed > 0 || x.value) violation("external signal of binary semaphore " + name(s) + " that is already signalled");
            x.unclaimed++;
            x.value = 1;
        } else {
            if (value <= x.value) violation("timeline " + name(s) + " set backwards");
            x.value = value;
        }
        log({Event::Signal, -1, s, value, -1, now_});
    }

    // ---- submission -----------------------------------------------------------
    void submit(int queue, std::vector<Batch> batches, uint64_t fenceObj = 0) {
        int qd = queueDevice_.count(queue) ? queueDevice_.at(queue) : 0;
        for (Batch& b : batches) {
            for (const SemOp& op : b.waits)
                if (known(op.sem) && deviceOf(op.sem) >= 0 && deviceOf(op.sem) != qd)
                    violation("queue " + std::to_string(queue) + " waits on semaphore " + name(op.sem) + " of the other GPU");
            for (const SemOp& op : b.signals)
                if (known(op.sem) && deviceOf(op.sem) >= 0 && deviceOf(op.sem) != qd)
                    violation("queue " + std::to_string(queue) + " signals semaphore " + name(op.sem) + " of the other GPU");
            for (const SemOp& w : b.waits) {
                if (!known(w.sem)) {
                    violation("wait on unknown semaphore " + name(w.sem));
                    continue;
                }
                Sem& x = sem_[root(w.sem)];
                if (!x.timeline) {
                    if (x.unclaimed <= 0) violation("wait on binary semaphore " + name(w.sem) + " with no signal submitted");
                    x.unclaimed--;
                }
            }
            for (const SemOp& s : b.signals) {
                if (!known(s.sem)) {
                    violation("signal of unknown semaphore " + name(s.sem));
                    continue;
                }
                Sem& x = sem_[root(s.sem)];
                if (!x.timeline) {
                    if (x.unclaimed > 0) violation("signal of binary semaphore " + name(s.sem) + " that has an unwaited signal");
                    x.unclaimed++;
                } else if (s.value <= x.lastSubmitted && x.lastSubmitted) {
                    violation("timeline " + name(s.sem) + " signalled out of order (" + std::to_string(s.value) +
                              " after " + std::to_string(x.lastSubmitted) + ")");
                }
                if (x.timeline && s.value > x.lastSubmitted) x.lastSubmitted = s.value;
            }
        }
        if (fenceObj) {
            if (fence_.count(fenceObj) && fence_[fenceObj]) violation("submit with a signalled fence");
            if (batches.empty()) batches.push_back(Batch{});  // a fence-only submit still runs in order
            batches.back().fence = fenceObj;
        }
        for (Batch& b : batches) q_[queue].push_back(b);
        submitted_++;
    }

    // ---- running --------------------------------------------------------------
    bool runnable(int queue) const {
        auto it = q_.find(queue);
        if (it == q_.end() || it->second.empty()) return false;
        for (const SemOp& w : it->second.front().waits) {
            auto st = sem_.find(root(w.sem));
            if (st == sem_.end()) return false;
            if (st->second.timeline ? st->second.value < w.value : st->second.value == 0) return false;
        }
        return true;
    }
    // Run the head batch of `queue`. Returns false if it cannot run.
    bool step(int queue) {
        if (!runnable(queue)) return false;
        Batch b = q_[queue].front();
        q_[queue].pop_front();
        ++now_;
        std::set<uint64_t> deps;  // what this batch's commands are ordered after
        for (const SemOp& w : b.waits) {
            Sem& x = sem_[root(w.sem)];
            if (x.timeline) {
                auto it = x.depsAt.lower_bound(w.value);  // the signal that reached the value
                if (it != x.depsAt.end()) deps.insert(it->second.begin(), it->second.end());
            } else {
                deps.insert(x.deps.begin(), x.deps.end());
            }
            if (!x.timeline) x.value = 0;  // a binary wait unsignals
        }
        std::set<uint64_t>& qd = qDeps_[queue];
        qd.insert(deps.begin(), deps.end());
        if (onRun) onRun(queue, b, deps);
        log({Event::Run, queue, 0, 0, b.tag, now_});
        for (const SemOp& s : b.signals) {
            Sem& x = sem_[root(s.sem)];
            if (x.timeline) x.depsAt[s.value] = qd;
            else x.deps = qd;
            if (x.timeline) {
                if (s.value <= x.value) violation("timeline " + name(s.sem) + " reached backwards");
                else x.value = s.value;
            } else {
                if (x.value) violation("binary semaphore " + name(s.sem) + " signalled while signalled");
                x.value = 1;
            }
            log({Event::Signal, queue, s.sem, x.timeline ? s.value : 1, b.tag, now_});
        }
        if (b.fence) {
            fence_[b.fence] = true;
            log({Event::Fence, queue, b.fence, 1, b.tag, now_});
        }
        return true;
    }
    std::vector<int> runnableQueues() const {
        std::vector<int> r;
        for (auto& [q, d] : q_)
            if (runnable(q)) r.push_back(q);
        return r;
    }
    // Run random queues until `done` holds or nothing can move. Queues in
    // `stalled` do not move. Returns `done()`.
    bool runUntil(std::mt19937& rng, const std::function<bool()>& done, const std::vector<int>& stalled = {}) {
        while (!done()) {
            std::vector<int> r;
            for (int q : runnableQueues()) {
                bool st = false;
                for (int s : stalled) st |= s == q;
                if (!st) r.push_back(q);
            }
            if (r.empty()) return done();
            step(r[std::uniform_int_distribution<size_t>(0, r.size() - 1)(rng)]);
        }
        return true;
    }
    bool idle() const {
        for (auto& [q, d] : q_)
            if (!d.empty()) return false;
        return true;
    }
    size_t pending(int queue) const {
        auto it = q_.find(queue);
        return it == q_.end() ? 0 : it->second.size();
    }

    const std::vector<Event>& events() const { return ev_; }
    const std::vector<std::string>& violations() const { return bad_; }
    void clearEvents() { ev_.clear(); }
    uint64_t submits() const { return submitted_; }
    std::function<std::string(uint64_t)> names;  // optional, for messages
    // optional: called as a batch runs, with the tokens its waits reach
    std::function<void(int queue, const Batch&, const std::set<uint64_t>& deps)> onRun;
    // The command buffers of batches submitted and not yet run.
    std::set<uint64_t> pendingCmdbufs() const {
        std::set<uint64_t> r;
        for (auto& [q, d] : q_)
            for (const Batch& b : d) r.insert(b.cmdbufs.begin(), b.cmdbufs.end());
        return r;
    }

private:
    struct Sem {
        bool timeline = false;
        uint64_t value = 0;          // binary: 0/1
        int unclaimed = 0;           // binary: signals submitted and not yet claimed by a submitted wait
        uint64_t lastSubmitted = 0;  // timeline: highest value submitted to be signalled
        std::set<uint64_t> deps;                         // binary: tokens its signal covers
        std::map<uint64_t, std::set<uint64_t>> depsAt;   // timeline: per value signalled
    };
    uint64_t root(uint64_t s) const {
        auto it = alias_.find(s);
        return it == alias_.end() ? s : it->second;
    }
    std::string name(uint64_t s) const { return names ? names(s) : std::to_string(s); }
    void violation(const std::string& m) { bad_.push_back(m); }
    void log(const Event& e) { ev_.push_back(e); }

    std::map<uint64_t, Sem> sem_;
    std::map<uint64_t, uint64_t> alias_;
    std::map<uint64_t, int> semDevice_;
    std::map<int, int> queueDevice_;
    std::map<uint64_t, bool> fence_;
    std::map<int, std::deque<Batch>> q_;
    std::map<int, std::set<uint64_t>> qDeps_;  // everything run on the queue so far is ordered after these
    std::vector<Event> ev_;
    std::vector<std::string> bad_;
    uint64_t now_ = 0, submitted_ = 0;
    uint64_t nextHidden_ = 0xF00000000ull;
};

}  // namespace sim
