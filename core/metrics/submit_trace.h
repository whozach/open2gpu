// Open2GPU core: submit-path call trace (afrtest --trace-submit; tools/afrtest/GPU-PLAN.md section 5).
//
// Times each call of the frame submit path (command buffer reset and record,
// queue submissions, the link's slot wait, sync-fd export and import) and keeps,
// per event, the running count of queue submissions on that device and queue, so
// a stall can be matched to the n-th submission. Diagnostics only: nothing in
// pacing or the split reads it (pacer firewall test).
//
// Off unless a trace is made active: every probe is then one atomic pointer load.
// When on, events go to a buffer allocated up front (no allocation or I/O while
// frames run); events past its capacity are counted as dropped. writeCsv() at
// the end of the run.
//
//   SubmitTrace trace(capacity);
//   SubmitTrace::setActive(&trace);
//   { SubmitTrace::Context c(frame, gpu);              // per thread: which frame is being submitted
//     { SubmitTrace::Call t(SubmitCall::QueueSubmit, deviceKey, queueKey); vkQueueSubmit2(...); } }
//   SubmitTrace::setActive(nullptr);
//   trace.writeCsv(path);
// SPDX-License-Identifier: MIT
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <type_traits>
#include <vector>

namespace o2g::core {

enum class SubmitCall : uint8_t {
    CmdReset,        // vkResetCommandBuffer of the frame's render command buffer
    CmdRecord,       // vkBeginCommandBuffer .. vkEndCommandBuffer (render)
    QueueSubmit,     // vkQueueSubmit2, render
    QueueLock,       // waiting for the display GPU's graphics queue lock (afrtest, shared with readback)
    LinkSlotWait,    // link: waiting for a free transfer slot (and collecting its timestamps)
    LinkRecordSrc,   // link: copy-out command buffer, begin .. end
    LinkSubmitSrc,   // link: vkQueueSubmit2 of the copy-out (rendering GPU)
    SemFdExport,     // link: vkGetSemaphoreFdKHR
    SemFdImport,     // link: vkImportSemaphoreFdKHR
    LinkRecordDst,   // link: copy-in command buffer, begin .. end
    LinkSubmitDst,   // link: vkQueueSubmit2 of the copy-in (display GPU)
    ReadbackSubmit,  // afrtest readback for --hash-every / --dump-frame: vkQueueSubmit2
    Count
};

const char* submitCallName(SubmitCall c);
bool isQueueSubmission(SubmitCall c);  // counts towards the device and queue submission numbers

struct SubmitTraceEvent {
    uint64_t frame = ~0ull;      // ~0 = not known on this thread (e.g. the link's CPU-wait worker)
    int32_t gpu = -1;            // GPU the frame renders on (the caller's index), -1 = not known
    uint16_t thread = 0;         // 0, 1, ... in order of each thread's first event
    SubmitCall call = SubmitCall::Count;
    int16_t device = -1;         // 0, 1, ... in order of each device key's first event
    int16_t queue = -1;          // same for queue keys
    uint64_t deviceSubmits = 0;  // queue submissions on this device so far, this one included (submissions only)
    uint64_t queueSubmits = 0;   // the same on this queue
    int64_t startNs = 0;
    int64_t durNs = 0;
};

class SubmitTrace {
public:
    using Clock = int64_t (*)();
    static constexpr size_t kMaxKeys = 16;  // devices and queues told apart; more share the last index

    explicit SubmitTrace(size_t capacity, Clock clock = nullptr);  // nullptr = CLOCK_MONOTONIC
    SubmitTrace(const SubmitTrace&) = delete;
    SubmitTrace& operator=(const SubmitTrace&) = delete;
    ~SubmitTrace();  // makes itself inactive if it still is

    static SubmitTrace* active() { return active_.load(std::memory_order_acquire); }
    static void setActive(SubmitTrace* t) { active_.store(t, std::memory_order_release); }

    int64_t now() const;
    // Numbers devices in this order (index 0, 1, ...) before the run, e.g. by GPU; others follow on first use.
    int16_t addDevice(uint64_t deviceKey);
    void record(SubmitCall call, int64_t startNs, int64_t endNs, uint64_t deviceKey, uint64_t queueKey);

    std::vector<SubmitTraceEvent> events() const;  // a copy, in record order
    uint64_t recorded() const;
    uint64_t dropped() const;
    // frame,gpu,thread,call,device,queue,device_submits,queue_submits,start_ns,dur_ns; empty = not known
    void writeCsv(const std::string& path) const;  // throws std::runtime_error on an I/O error

    // The frame this thread is submitting; restores the previous one on scope exit.
    class Context {
    public:
        Context(uint64_t frame, int32_t gpu);
        ~Context();
        Context(const Context&) = delete;
        Context& operator=(const Context&) = delete;

    private:
        uint64_t prevFrame_;
        int32_t prevGpu_;
    };

    // Times its own scope when a trace is active (the one active at construction).
    class Call {
    public:
        Call(SubmitCall call, uint64_t deviceKey, uint64_t queueKey = 0)
            : t_(active()), call_(call), dev_(deviceKey), queue_(queueKey), start_(t_ ? t_->now() : 0) {}
        ~Call() {
            if (t_) t_->record(call_, start_, t_->now(), dev_, queue_);
        }
        Call(const Call&) = delete;
        Call& operator=(const Call&) = delete;

    private:
        SubmitTrace* t_;
        SubmitCall call_;
        uint64_t dev_, queue_;
        int64_t start_;
    };

private:
    struct Key {
        uint64_t key = 0;
        uint64_t submits = 0;
        bool used = false;
    };
    int16_t slotFor(Key* keys, uint64_t key);

    static std::atomic<SubmitTrace*> active_;
    Clock clock_;
    mutable std::mutex mu_;
    std::vector<SubmitTraceEvent> ev_;  // reserved to capacity up front
    size_t capacity_;
    uint64_t dropped_ = 0;
    uint16_t threads_ = 0;
    uint64_t id_;  // tells this trace's thread numbers from an earlier trace's
    Key devices_[kMaxKeys], queues_[kMaxKeys];
};

// Turns an API handle (pointer or 64-bit integer handle) into a trace key.
template <typename H>
inline uint64_t traceKey(H h) {
    if constexpr (std::is_pointer_v<H>)
        return uint64_t(reinterpret_cast<uintptr_t>(h));
    else
        return uint64_t(h);
}

}  // namespace o2g::core
