// Open2GPU core: frame owners and step F bookkeeping that need no second device.
// SPDX-License-Identifier: MIT
//
// docs/logical-owner-mode.md. No D3D or Vulkan types: a front end (the D3D11 tee, the Vulkan
// layer, the D3D12 build) feeds in its calls with 64-bit resource keys and gets the owner of
// each frame, the GPUs a call runs on, the reads of data only the other GPU has ("crosses"),
// the work counters and the step F log lines in the exact text profile::parseDetectionLog reads.
//
//   OwnerMode::Broadcast  every call on both GPUs; GPU0 owns every frame.
//   OwnerMode::Afr        after the warm-up frames each frame has an owner (FrameRouter, the
//                         split); actions (draws, dispatches, owner-only copies) run on the owner
//                         only, everything else on both.
//   OwnerMode::Logical    the owners and routes of Afr, but every call runs once, on GPU0. The
//                         routes only feed the detector. No second device is needed or opened.
//
// Stale-read rule (step F v1, the same as the DXVK fork's): each tracked resource has a mask of
// the GPUs holding its current contents. Never-written resources are untracked (both GPUs have
// them: CPU uploads go to both).
//   write(full)     the writing GPUs now hold the only current copy
//   write(partial)  the rest of the old contents is kept: a read as well
//   read            a reading GPU without the current contents is a cross; counted once per
//                   write and GPU, then treated as copied
//   discard         contents undefined: nothing to carry over
#pragma once

#include "afr/router.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace o2g::core {

// Route bits: which GPUs run a call.
constexpr uint32_t kOnGpu0 = 1u;
constexpr uint32_t kOnGpu1 = 2u;
constexpr uint32_t kOnBoth = 3u;

enum class OwnerMode : uint8_t { Broadcast, Afr, Logical };

const char* ownerModeName(OwnerMode);  // "broadcast" | "afr" | "logical"
// Exact lower-case names only; false (out unchanged) for anything else.
bool parseOwnerMode(std::string_view s, OwnerMode& out);

class FrameOwners {
public:
    // split: one weight per GPU, exactly two (std::invalid_argument otherwise).
    // warmupFrames: the first frames run everything on both GPUs and are owned by GPU0.
    explicit FrameOwners(OwnerMode mode, const std::vector<uint32_t>& split = {1, 1}, uint32_t warmupFrames = 1);

    void startFrame(uint64_t frame);

    OwnerMode mode() const { return mode_; }
    const FrameRouter& router() const { return router_; }
    uint32_t warmupFrames() const { return warmup_; }
    uint64_t frame() const { return frame_; }
    bool splits() const { return mode_ != OwnerMode::Broadcast; }  // frames have owners (afr, logical)
    bool warm() const { return warm_; }
    uint32_t owner() const { return owner_; }  // logical mode: the logical owner
    // GPUs AFR runs a call of this frame on: the owner for an action after the warm-up, else
    // both. What the detector sees, in logical mode too.
    uint32_t route(bool action) const;
    // GPUs that really run a call with this route: logical mode runs everything on GPU0.
    uint32_t runOn(uint32_t route) const;
    // The GPU that renders this frame's image (logical: GPU0).
    uint32_t renderer() const;
    // Only Afr and Broadcast open a second device.
    bool needsSecondDevice() const { return mode_ != OwnerMode::Logical; }

private:
    OwnerMode mode_;
    FrameRouter router_;
    uint32_t warmup_;
    uint64_t frame_ = 0;
    bool warm_ = true;
    uint32_t owner_ = 0;
};

struct StaleRead {
    uint32_t gpu = 0;            // the GPU that reads without the current contents
    uint32_t writer = 0;         // the GPU that last wrote the resource
    uint64_t writtenFrame = 0;   // the frame of that write
    bool firstForResource = false;  // the first cross ever seen for this resource
};

class StaleTracker {
public:
    using OnStale = std::function<void(const StaleRead&)>;
    // Number of crosses (0..2); onStale for each. gpus = route bits (0 = nothing runs: no-op).
    uint32_t read(uint64_t key, uint32_t gpus, const OnStale& onStale = {});
    uint32_t write(uint64_t key, uint32_t gpus, bool full, uint64_t frame, const OnStale& onStale = {});
    void discard(uint64_t key);
    void forget(uint64_t key);  // the object is gone; a new one may reuse the key
    uint32_t holders(uint64_t key) const;  // kOnBoth when untracked
    size_t tracked() const { return state_.size(); }

private:
    struct State {
        uint8_t valid = 3;
        uint8_t writer = 0;
        uint64_t frame = 0;
        bool logged = false;
    };
    std::unordered_map<uint64_t, State> state_;
};

// Work per frame and where the first stale read happens. Draws and dispatches share one index
// per frame, from 0.
class WorkCounter {
public:
    struct Frame {
        uint64_t draws = 0, drawsIndirect = 0, dispatches = 0, dispatchesIndirect = 0;
        int64_t firstCross = -1;  // index of the first action with a stale read, -1 = none
    };
    uint64_t action(bool dispatch, bool indirect);  // its index in the frame
    void crossAt(uint64_t index);                   // only the frame's first one counts
    const Frame& current() const { return cur_; }
    // first_cross_at of the current frame: index / (draws + dispatches), three decimals; "" = none.
    std::string firstCrossText() const;
    void endFrame();
    uint64_t frames() const { return frames_; }
    // "O2G: step F work per frame: draws <a> (indirect <b>), dispatches <c> (indirect <d>); <n> frames"
    std::string workLine() const;
    // "O2G: step F first cross position: <n> frames, min <x>, median <x>, p90 <x>" or
    // "...: 0 frames, none"; median = lower middle (v[(n-1)/2]), p90 = nearest rank (ceil(0.9 n)-th).
    std::string positionLine() const;

private:
    static double position(const Frame& f);
    Frame cur_, total_;
    uint64_t frames_ = 0;
    std::vector<double> positions_;
};

// "%.3f" without locale surprises.
std::string fixed3(double x);

// Line 1 and 2 of docs/logical-owner-mode.md.
std::string detectOnLine(bool logical);
std::string ownersLogicalLine();

// The whole bookkeeping of one run: owners, routes, the stale tracker, work counters, the
// summary and the per-frame record. Cross lines go to 'log' as they happen; finish() returns
// the end-of-run lines in the fork's order.
class StepFDetector {
public:
    struct Options {
        OwnerMode mode = OwnerMode::Logical;
        std::vector<uint32_t> split{1, 1};
        uint32_t warmupFrames = 1;
        bool detect = true;  // O2G_DETECT=1: stale reads; off: owners and work counters only
    };
    // A resource a call touches. desc names it in the front end's words ("buffer 4096 bytes,
    // bind 0x80"); via says how ("PS SRV", "indirect arguments").
    struct Access {
        uint64_t key = 0;
        uint64_t bytes = 0;
        std::string desc;
        std::string via;
        bool full = true;  // writes only: the whole resource is overwritten
    };
    enum class Call : uint8_t {
        Draw,         // an action, counted as a draw
        Dispatch,     // an action, counted as a dispatch
        OwnerOnly,    // an action not counted (a copy AFR runs on the owner only)
        Both,         // runs on both GPUs (uploads, copies of CPU data, state)
    };
    struct FrameRecord {  // one row of the verify CSV (columns: csvColumns())
        uint64_t frame = 0;
        uint32_t owner = 0, renderer = 0;
        uint64_t crossCount = 0, crossBytes = 0;
        WorkCounter::Frame work;
        std::string firstCrossAt;  // "" = no stale read in the frame
    };
    using Log = std::function<void(const std::string&)>;

    explicit StepFDetector(const Options&, Log log = {});

    const FrameOwners& owners() const { return owners_; }
    uint64_t frame() const { return frame_; }
    // One call of the current frame: reads first, then writes (a partial write reads too).
    // Returns the route (the GPUs AFR runs it on); owners().runOn(route) says where it runs.
    uint32_t call(Call kind, bool indirect, const std::vector<Access>& reads, const std::vector<Access>& writes);
    void discard(uint64_t key) { tracker_.discard(key); }
    void forget(uint64_t key) { tracker_.forget(key); }
    // The present: ends the frame, starts the next one, returns the ended frame's record.
    FrameRecord present();
    // End of the run (once): the owners line (logical), the summary (detect), the work line
    // (afr, logical) and the first cross position line (detect). Also sent to 'log'.
    std::vector<std::string> finish();

    uint64_t crossResources() const { return resources_; }
    uint64_t framesWithCross() const { return framesWith_; }
    static const char* csvColumns();  // "frame,owner,renderer,cross_count,cross_bytes,draws,..."
    static std::string csvRow(const FrameRecord&);

private:
    void touch(const Access& a, uint32_t route, bool write, uint64_t& crossesHere);
    void emit(const std::string& line);

    Options opt_;
    Log log_;
    FrameOwners owners_;
    StaleTracker tracker_;
    WorkCounter work_;
    uint64_t frame_ = 0;
    uint64_t frameCount_ = 0, frameBytes_ = 0;
    uint64_t resources_ = 0, framesWith_ = 0, totalCount_ = 0, totalBytes_ = 0, maxCount_ = 0;
    bool finished_ = false;
};

}  // namespace o2g::core
