// Open2GPU core: frame log + summary in the shared format (specs/METRICS.md).
// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "metrics/dist.h"
#include "metrics/frame_ring.h"

namespace o2g::core {

struct FrameRecord {
    uint64_t frame = 0;
    int64_t presentNs = 0;   // CLOCK_MONOTONIC at present / completion (headless)
    int gpu = -1;            // GPU ordinal that rendered it, -1 unknown
    // Optional detail (0 = not measured)
    int64_t gpuBeginNs = 0;  // GPU timestamps mapped to CLOCK_MONOTONIC
    int64_t gpuEndNs = 0;
    double gpuMs = 0.0;      // end - begin on the GPU timeline
    int64_t submitNs = 0;    // CPU time the frame was submitted
    int64_t doneNs = 0;      // CPU time the completion was observed
    uint64_t hash = 0;       // image hash when checked, else 0
    // Frame-loop detail (P1b; 0 = not measured)
    int64_t readyNs = 0;      // CPU saw it complete on the display GPU (before pacing)
    int64_t waitRenderNs = 0; // CPU blocked waiting for its render
    int64_t waitCopyNs = 0;   // CPU blocked waiting for its copy to the display GPU
    int64_t sleepLateNs = 0;  // woke this long after the paced show time
    int64_t costNs = 0;       // GPU busy time for it (see SplitController::observe)
    double share0 = 0.0;      // display GPU's share of frames when it was routed
    int64_t submitPhaseNs = 0; // frame loop: time spent submitting other frames just before
                               // waiting for this one (0 with a submit thread)
    // Copy of this frame from the GPU that rendered it to the display GPU, from
    // GPU timestamps (source copy-out start -> display copy-in end); 0 = not
    // measured (display-GPU frames, a transport without timestamps, or not
    // known yet). Written to the logs only; pacing never reads it.
    int64_t copyNs = 0;
};

struct FrameStats {
    size_t frames = 0;        // frames used (after warmup)
    double durationS = 0.0;
    double avgFps = 0.0;
    double p50Ms = 0.0, p95Ms = 0.0, p99Ms = 0.0, maxMs = 0.0, minMs = 0.0;
    double fps1pctLow = 0.0;  // average FPS of the slowest 1% of intervals
    double fps0p1pctLow = 0.0;
    double stutterRatio = 0.0;  // intervals > 1.5x or < 0.5x median, fraction
    double intervalCv = 0.0;    // stddev / mean of intervals
    size_t runts = 0;           // intervals < 0.5x median
};

// Stats from presentation times (ns, display order). Same definitions as the
// baseline harness: linear-interpolated percentiles, lows = mean of slowest.
FrameStats computeStats(const std::vector<int64_t>& presentNs);

// Writes frame records to the CSV files as they arrive and keeps only fixed-size
// running stats, so memory stays flat for any run length. Output files and
// stats are the same as writing everything at the end: exact up to
// Dist::kDefaultExactCap (4096) frame intervals, then from a fine histogram (see dist.h).
class FrameLog {
public:
    FrameLog() = default;
    ~FrameLog();
    FrameLog(const FrameLog&) = delete;
    FrameLog& operator=(const FrameLog&) = delete;

    // METRICS.md frame CSV ("frame,present_ns,gpu", frames >= firstFrame) and,
    // if detailPath is not empty, the debug CSV with every frame (not the shared format).
    void open(const std::string& csvPath, const std::string& detailPath, uint64_t firstFrame = 0);
    void add(const FrameRecord& r);   // records in display order
    // Count (CSV + stats) only frames in [first, end); before any counted frame arrived.
    void setRange(uint64_t firstFrame, uint64_t endFrame);
    void close();                     // flushes and closes the files (also done by the destructor)
    // Also publish every added record (warmup and ramp frames too) to a live
    // frame ring at 'path' (docs/frame-feed.md). Throws if it cannot be created.
    void openFeed(const std::string& path, uint64_t slots = feed::kDefaultSlots) { feed_.open(path, slots); }
    uint64_t fedRecords() const { return feed_.written(); }

    // Stats over records whose frame >= firstFrame (skip warmup).
    FrameStats stats() const;
    size_t added() const { return added_; }

    // Summary JSON per METRICS.md. 'config' values are written as JSON strings
    // unless they already look like numbers/booleans; 'extra' is raw JSON.
    void writeSummaryJson(const std::string& path, const FrameStats& s,
                          const std::map<std::string, std::string>& config,
                          const std::string& driver, const std::string& gpusJson,
                          const std::string& extraJson = "") const;

private:
    FILE* csv_ = nullptr;
    FILE* detail_ = nullptr;
    uint64_t first_ = 0;
    uint64_t end_ = ~0ull;
    size_t added_ = 0;
    size_t counted_ = 0;                     // records >= first_
    int64_t firstPresent_ = 0, lastPresent_ = 0;
    Dist intervals_;                         // ms between consecutive counted records
    FrameRingWriter feed_;                   // optional live feed
};

std::string jsonEscape(const std::string& s);

}  // namespace o2g::core
