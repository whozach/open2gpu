// Open2GPU core: frame owners and step F bookkeeping that need no second device.
// SPDX-License-Identifier: MIT
#include "afr/logical_owners.h"

#include <algorithm>
#include <cstdio>
#include <locale>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace o2g::core {

const char* ownerModeName(OwnerMode m) {
    switch (m) {
        case OwnerMode::Broadcast: return "broadcast";
        case OwnerMode::Afr: return "afr";
        case OwnerMode::Logical: return "logical";
    }
    return "?";
}

bool parseOwnerMode(std::string_view s, OwnerMode& out) {
    if (s == "broadcast") out = OwnerMode::Broadcast;
    else if (s == "afr") out = OwnerMode::Afr;
    else if (s == "logical") out = OwnerMode::Logical;
    else return false;
    return true;
}

// ------------------------------------------------------------------ owners
static const std::vector<uint32_t>& twoGpus(const std::vector<uint32_t>& split) {
    if (split.size() != 2) throw std::invalid_argument("frame owners need a split of two GPUs (e.g. 1:1 or 2:3)");
    return split;
}

FrameOwners::FrameOwners(OwnerMode mode, const std::vector<uint32_t>& split, uint32_t warmupFrames)
    : mode_(mode), router_(twoGpus(split)), warmup_(warmupFrames) {
    startFrame(0);
}

void FrameOwners::startFrame(uint64_t frame) {
    frame_ = frame;
    // Warm-up frames run everything on both GPUs: GPU0 has them and presents them.
    warm_ = !splits() || frame < warmup_;
    owner_ = warm_ ? 0u : router_.deviceFor(frame);
}

uint32_t FrameOwners::route(bool action) const {
    if (action && splits() && !warm_) return owner_ ? kOnGpu1 : kOnGpu0;
    return kOnBoth;
}

uint32_t FrameOwners::runOn(uint32_t route) const { return mode_ == OwnerMode::Logical ? kOnGpu0 : route; }

uint32_t FrameOwners::renderer() const { return mode_ == OwnerMode::Logical ? 0u : owner_; }

// ------------------------------------------------------------------ stale tracker
uint32_t StaleTracker::read(uint64_t key, uint32_t gpus, const OnStale& onStale) {
    auto e = state_.find(key);
    if (e == state_.end()) return 0;
    State& st = e->second;
    uint32_t n = 0;
    for (uint32_t g = 0; g < 2; ++g) {
        if (!(gpus & (1u << g)) || (st.valid & (1u << g))) continue;
        StaleRead c;
        c.gpu = g;
        c.writer = st.writer;
        c.writtenFrame = st.frame;
        c.firstForResource = !st.logged;
        st.logged = true;
        st.valid |= uint8_t(1u << g);  // counted once per write and GPU: as if copied
        ++n;
        if (onStale) onStale(c);
    }
    return n;
}

uint32_t StaleTracker::write(uint64_t key, uint32_t gpus, bool full, uint64_t frame, const OnStale& onStale) {
    gpus &= kOnBoth;
    if (!gpus) return 0;
    uint32_t n = full ? 0 : read(key, gpus, onStale);  // a partial write keeps the rest: a read too
    State& st = state_[key];
    st.valid = uint8_t(gpus);
    st.writer = gpus == kOnGpu1 ? 1 : 0;
    st.frame = frame;
    return n;
}

void StaleTracker::discard(uint64_t key) {
    auto e = state_.find(key);
    if (e != state_.end()) e->second.valid = kOnBoth;
}

void StaleTracker::forget(uint64_t key) { state_.erase(key); }

uint32_t StaleTracker::holders(uint64_t key) const {
    auto e = state_.find(key);
    return e == state_.end() ? kOnBoth : e->second.valid;
}

// ------------------------------------------------------------------ work counter
std::string fixed3(double x) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.3f", x);
    return buf;
}

static std::string fmtDefault(double x) {  // the default stream format the fork's log uses
    std::ostringstream s;
    s.imbue(std::locale::classic());
    s << x;
    return s.str();
}

uint64_t WorkCounter::action(bool dispatch, bool indirect) {
    uint64_t index = cur_.draws + cur_.dispatches;
    if (dispatch) {
        ++cur_.dispatches;
        cur_.dispatchesIndirect += indirect ? 1 : 0;
    } else {
        ++cur_.draws;
        cur_.drawsIndirect += indirect ? 1 : 0;
    }
    return index;
}

void WorkCounter::crossAt(uint64_t index) {
    if (cur_.firstCross < 0) cur_.firstCross = int64_t(index);
}

double WorkCounter::position(const Frame& f) {
    uint64_t actions = f.draws + f.dispatches;
    return actions ? double(f.firstCross) / double(actions) : 0.0;
}

std::string WorkCounter::firstCrossText() const { return cur_.firstCross < 0 ? std::string() : fixed3(position(cur_)); }

void WorkCounter::endFrame() {
    ++frames_;
    total_.draws += cur_.draws;
    total_.drawsIndirect += cur_.drawsIndirect;
    total_.dispatches += cur_.dispatches;
    total_.dispatchesIndirect += cur_.dispatchesIndirect;
    if (cur_.firstCross >= 0) positions_.push_back(position(cur_));
    cur_ = Frame();
}

std::string WorkCounter::workLine() const {
    double n = double(frames_ ? frames_ : 1);
    return "O2G: step F work per frame: draws " + fixed3(double(total_.draws) / n) + " (indirect " +
           fixed3(double(total_.drawsIndirect) / n) + "), dispatches " + fixed3(double(total_.dispatches) / n) +
           " (indirect " + fixed3(double(total_.dispatchesIndirect) / n) + "); " + std::to_string(frames_) + " frames";
}

std::string WorkCounter::positionLine() const {
    std::string line = "O2G: step F first cross position: " + std::to_string(positions_.size()) + " frames, ";
    if (positions_.empty()) return line + "none";
    std::vector<double> v = positions_;
    std::sort(v.begin(), v.end());
    size_t n = v.size();
    return line + "min " + fixed3(v[0]) + ", median " + fixed3(v[(n - 1) / 2]) + ", p90 " +
           fixed3(v[(9 * n + 9) / 10 - 1]);
}

std::string detectOnLine(bool logical) {
    return logical ? "O2G: step F detection on (O2G_DETECT=1, logical owners: one GPU, no second device): logging "
                     "reads of data only the other GPU has"
                   : "O2G: step F detection on (O2G_DETECT=1): logging reads of data only the other GPU has";
}

std::string ownersLogicalLine() { return "O2G: step F owners: logical"; }

// ------------------------------------------------------------------ detector
StepFDetector::StepFDetector(const Options& o, Log log)
    : opt_(o), log_(std::move(log)), owners_(o.mode, o.split, o.warmupFrames) {
    opt_.detect = o.detect && owners_.splits();  // broadcast has no owners: nothing to detect
    if (opt_.detect) emit(detectOnLine(o.mode == OwnerMode::Logical));
}

void StepFDetector::emit(const std::string& line) {
    if (log_) log_(line);
}

void StepFDetector::touch(const Access& a, uint32_t route, bool write, uint64_t& crossesHere) {
    auto onStale = [&](const StaleRead& c) {
        ++frameCount_;
        frameBytes_ += a.bytes;
        ++crossesHere;
        if (!c.firstForResource) return;
        ++resources_;
        emit("O2G: step F: GPU" + std::to_string(c.gpu) + " reads " + a.desc + " (" + std::to_string(a.bytes >> 10) +
             " KiB) via " + a.via + " in frame " + std::to_string(frame_) + "; last written on GPU" +
             std::to_string(c.writer) + " in frame " + std::to_string(c.writtenFrame) + ": AFR reads stale data here");
    };
    if (write) tracker_.write(a.key, route, a.full, frame_, onStale);
    else tracker_.read(a.key, route, onStale);
}

uint32_t StepFDetector::call(Call kind, bool indirect, const std::vector<Access>& reads,
                             const std::vector<Access>& writes) {
    const bool counted = kind == Call::Draw || kind == Call::Dispatch;
    const uint32_t route = owners_.route(kind != Call::Both);
    uint64_t index = counted ? work_.action(kind == Call::Dispatch, indirect) : 0;
    if (!opt_.detect) return route;
    uint64_t crossesHere = 0;
    for (const Access& a : reads) touch(a, route, false, crossesHere);
    for (const Access& a : writes) touch(a, route, true, crossesHere);
    if (counted && crossesHere) work_.crossAt(index);
    return route;
}

StepFDetector::FrameRecord StepFDetector::present() {
    FrameRecord r;
    r.frame = frame_;
    r.owner = owners_.owner();
    r.renderer = owners_.renderer();
    r.crossCount = frameCount_;
    r.crossBytes = frameBytes_;
    r.work = work_.current();
    r.firstCrossAt = work_.firstCrossText();
    if (frameCount_) ++framesWith_;
    totalCount_ += frameCount_;
    totalBytes_ += frameBytes_;
    maxCount_ = std::max(maxCount_, frameCount_);
    frameCount_ = frameBytes_ = 0;
    work_.endFrame();
    owners_.startFrame(++frame_);
    return r;
}

std::vector<std::string> StepFDetector::finish() {
    std::vector<std::string> out;
    if (finished_) return out;
    finished_ = true;
    const bool logical = owners_.mode() == OwnerMode::Logical;
    if (logical) out.push_back(ownersLogicalLine());
    if (opt_.detect) {
        double frames = double(std::max<uint64_t>(frame_, 1));
        out.push_back("O2G: step F detection summary: " + std::to_string(resources_) +
                      " resources read on a GPU without their current contents; " + std::to_string(framesWith_) +
                      " of " + std::to_string(frame_) + " frames had such reads; per frame avg " +
                      fmtDefault(double(totalCount_) / frames) + " reads (max " + std::to_string(maxCount_) + "), " +
                      fmtDefault(double(totalBytes_) / frames / 1048576.0) + " MiB");
    }
    if (owners_.splits()) out.push_back(work_.workLine());
    if (opt_.detect) out.push_back(work_.positionLine());
    for (const std::string& l : out) emit(l);
    return out;
}

const char* StepFDetector::csvColumns() {
    return "frame,owner,renderer,cross_count,cross_bytes,draws,draws_indirect,dispatches,dispatches_indirect,"
           "first_cross_at";
}

std::string StepFDetector::csvRow(const FrameRecord& r) {
    return std::to_string(r.frame) + "," + std::to_string(r.owner) + "," + std::to_string(r.renderer) + "," +
           std::to_string(r.crossCount) + "," + std::to_string(r.crossBytes) + "," + std::to_string(r.work.draws) +
           "," + std::to_string(r.work.drawsIndirect) + "," + std::to_string(r.work.dispatches) + "," +
           std::to_string(r.work.dispatchesIndirect) + "," + r.firstCrossAt;
}

}  // namespace o2g::core
