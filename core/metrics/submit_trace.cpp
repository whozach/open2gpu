// Open2GPU core: submit-path call trace (see submit_trace.h). SPDX-License-Identifier: MIT
#include "metrics/submit_trace.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <stdexcept>

#include "vk/clock.h"

namespace o2g::core {

std::atomic<SubmitTrace*> SubmitTrace::active_{nullptr};

namespace {

struct ThreadState {
    uint64_t frame = ~0ull;
    int32_t gpu = -1;
    uint64_t traceId = 0;  // the trace that numbered this thread
    uint16_t number = 0;
};
thread_local ThreadState tls;

std::atomic<uint64_t> nextTraceId{1};

const char* const kNames[] = {"cmd_reset",       "cmd_record",      "queue_submit",  "queue_lock",
                              "link_slot_wait",  "link_record_src", "link_submit_src", "semfd_export",
                              "semfd_import",    "link_record_dst", "link_submit_dst", "readback_submit"};
static_assert(sizeof kNames / sizeof kNames[0] == size_t(SubmitCall::Count), "a name for every call");

}  // namespace

const char* submitCallName(SubmitCall c) { return c < SubmitCall::Count ? kNames[size_t(c)] : "?"; }

bool isQueueSubmission(SubmitCall c) {
    return c == SubmitCall::QueueSubmit || c == SubmitCall::LinkSubmitSrc || c == SubmitCall::LinkSubmitDst ||
           c == SubmitCall::ReadbackSubmit;
}

SubmitTrace::SubmitTrace(size_t capacity, Clock clock)
    : clock_(clock ? clock : &monotonicNs), capacity_(capacity), id_(nextTraceId.fetch_add(1)) {
    ev_.reserve(capacity_);
}

SubmitTrace::~SubmitTrace() {
    SubmitTrace* self = this;
    active_.compare_exchange_strong(self, nullptr);
}

int64_t SubmitTrace::now() const { return clock_(); }

int16_t SubmitTrace::slotFor(Key* keys, uint64_t key) {
    for (size_t i = 0; i < kMaxKeys; ++i) {
        if (keys[i].used && keys[i].key == key) return int16_t(i);
        if (!keys[i].used) {
            keys[i].used = true;
            keys[i].key = key;
            return int16_t(i);
        }
    }
    return int16_t(kMaxKeys - 1);
}

int16_t SubmitTrace::addDevice(uint64_t deviceKey) {
    std::lock_guard<std::mutex> lk(mu_);
    return slotFor(devices_, deviceKey);
}

void SubmitTrace::record(SubmitCall call, int64_t startNs, int64_t endNs, uint64_t deviceKey, uint64_t queueKey) {
    std::lock_guard<std::mutex> lk(mu_);
    if (tls.traceId != id_) {
        tls.traceId = id_;
        tls.number = threads_++;
    }
    SubmitTraceEvent e;
    e.frame = tls.frame;
    e.gpu = tls.gpu;
    e.thread = tls.number;
    e.call = call;
    e.startNs = startNs;
    e.durNs = endNs - startNs;
    if (deviceKey) e.device = slotFor(devices_, deviceKey);
    if (queueKey) e.queue = slotFor(queues_, queueKey);
    if (isQueueSubmission(call)) {  // counted even when the event itself is dropped
        if (e.device >= 0) e.deviceSubmits = ++devices_[e.device].submits;
        if (e.queue >= 0) e.queueSubmits = ++queues_[e.queue].submits;
    }
    if (ev_.size() >= capacity_) {
        ++dropped_;
        return;
    }
    ev_.push_back(e);
}

std::vector<SubmitTraceEvent> SubmitTrace::events() const {
    std::lock_guard<std::mutex> lk(mu_);
    return ev_;
}

uint64_t SubmitTrace::recorded() const {
    std::lock_guard<std::mutex> lk(mu_);
    return ev_.size();
}

uint64_t SubmitTrace::dropped() const {
    std::lock_guard<std::mutex> lk(mu_);
    return dropped_;
}

void SubmitTrace::writeCsv(const std::string& path) const {
    const std::vector<SubmitTraceEvent> ev = events();
    FILE* f = std::fopen(path.c_str(), "w");
    if (!f) throw std::runtime_error("submit trace: cannot write " + path + ": " + std::strerror(errno));
    std::fputs("frame,gpu,thread,call,device,queue,device_submits,queue_submits,start_ns,dur_ns\n", f);
    char fr[24], gp[16], dv[8], qu[8], ds[24], qs[24];
    for (const auto& e : ev) {
        fr[0] = gp[0] = dv[0] = qu[0] = ds[0] = qs[0] = '\0';
        if (e.frame != ~0ull) std::snprintf(fr, sizeof fr, "%llu", (unsigned long long)e.frame);
        if (e.gpu >= 0) std::snprintf(gp, sizeof gp, "%d", e.gpu);
        if (e.device >= 0) std::snprintf(dv, sizeof dv, "%d", e.device);
        if (e.queue >= 0) std::snprintf(qu, sizeof qu, "%d", e.queue);
        if (e.deviceSubmits) std::snprintf(ds, sizeof ds, "%llu", (unsigned long long)e.deviceSubmits);
        if (e.queueSubmits) std::snprintf(qs, sizeof qs, "%llu", (unsigned long long)e.queueSubmits);
        std::fprintf(f, "%s,%s,%u,%s,%s,%s,%s,%s,%lld,%lld\n", fr, gp, unsigned(e.thread), submitCallName(e.call), dv,
                     qu, ds, qs, (long long)e.startNs, (long long)e.durNs);
    }
    const bool bad = std::ferror(f) != 0;
    if (std::fclose(f) != 0 || bad) throw std::runtime_error("submit trace: write error on " + path);
}

SubmitTrace::Context::Context(uint64_t frame, int32_t gpu) : prevFrame_(tls.frame), prevGpu_(tls.gpu) {
    tls.frame = frame;
    tls.gpu = gpu;
}

SubmitTrace::Context::~Context() {
    tls.frame = prevFrame_;
    tls.gpu = prevGpu_;
}

}  // namespace o2g::core
