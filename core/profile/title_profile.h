// Open2GPU core: per-title profiles (docs/title-profiles.md). SPDX-License-Identifier: MIT
//
// One small versioned JSON file lists, per title, whether AFR is allowed or
// refused, the per-frame copy budget, a rule per resource class and the run
// folder whose step F detection log the entry was built from. The render build
// splits a title only when its entry says "allowed"; no entry, "untested" or
// "refused" keeps the title on one GPU (fail closed).
//
// The loader is strict: a file is taken whole or not at all (any unknown key,
// duplicate key, wrong type, out-of-range value, control character, broken
// UTF-8 or inconsistent entry rejects the whole file with the path of the first
// fault). An entry built from SIMULATED runs is rejected.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace o2g::core::profile {

inline constexpr const char* kFormat = "open2gpu-title-profiles";
inline constexpr int kVersion = 1;
inline constexpr size_t kMaxFileBytes = 1 << 20;   // 1 MiB
inline constexpr size_t kMaxTitles = 2048;
inline constexpr int kMaxDepth = 8;                 // JSON nesting
inline constexpr double kMaxBudgetMib = 4096;
inline constexpr uint64_t kMinDetectFrames = 100;   // an "allowed" entry needs at least this many detected frames
inline constexpr const char* kDetector = "step-f-v1";
inline constexpr const char* kEnvPath = "O2G_TITLE_PROFILES";  // the render build reads this file (no other search)

enum class Api { D3D9, D3D10, D3D11, D3D12, Vulkan, OpenGL };
enum class Afr { Allowed, Refused, Untested };
enum class Action { Copy, Recompute, Refuse };
// Classes of GPU-written resources as step F sees them (D3D11 bind flags).
enum class ResClass { RenderTarget, DepthStencil, UavTexture, UavBuffer, StreamOut, Texture, Buffer, Other };
inline constexpr size_t kClasses = 8;
// Classes of CPU writes mirrored to both GPUs (bytes per frame, a later detection counter).
enum class WriteClass { Constant, VertexIndex, Texture, Persistent };
inline constexpr size_t kWriteClasses = 4;

const char* name(Api);
const char* name(Afr);
const char* name(Action);
const char* name(ResClass);
const char* name(WriteClass);
std::optional<Api> parseApi(std::string_view);
std::optional<ResClass> parseClass(std::string_view);

struct Evidence {
    std::string run;          // run folder, relative to the runs root ('/' separators)
    std::string detector = kDetector;
    std::string logSha256;    // of the step F log files in the run folder (see detectionLogHash)
    uint64_t frames = 0, framesWithCross = 0, resources = 0, maxReads = 0;
    double mibPerFrame = 0;   // the summary line's average
    double maxCopyMib = 0;    // worst case: every resource that crossed, in one frame
    std::vector<ResClass> classesSeen;  // sorted, unique
    // Later counters (null when the detector did not report them; no rule uses them yet):
    std::optional<uint64_t> unclearedFirstReads;  // render targets / UAVs first read in a frame without a prior clear
    std::optional<std::array<double, kWriteClasses>> mirroredWriteMib;  // per frame, by WriteClass
    bool simulated = false;   // must be false in a loaded file
};

struct Title {
    std::string id, name, exe;
    Api api = Api::D3D11;
    Afr afr = Afr::Untested;
    std::string reason;
    std::optional<double> copyBudgetMib;               // per displayed frame; empty = the render build's default (0)
    std::array<std::optional<Action>, kClasses> rules{};  // empty = copy (the strict default)
    std::optional<Evidence> evidence;
    std::string tested;  // "" or YYYY-MM-DD
    std::string notes;

    Action rule(ResClass c) const { return rules[size_t(c)].value_or(Action::Copy); }
};

struct Profiles {
    std::vector<Title> titles;
};

struct LoadResult {
    bool ok = false;
    std::string error;  // "<json path>: <what>" when !ok
    Profiles profiles;
};

LoadResult parse(std::string_view text);
LoadResult load(const std::string& path);  // refuses files over kMaxFileBytes before reading them
// Canonical text: titles sorted by id, keys in a fixed order. parse(serialize(p)) gives p back.
std::string serialize(const Profiles&);
// Checks one title as the loader does (path prefix for errors); "" = valid.
std::string validate(const Title&, const std::string& path = "title");

// The render build's decision: AFR only for an "allowed" entry with this exe (file name,
// ASCII case-insensitive) and API.
struct Decision {
    bool afr = false;
    const Title* title = nullptr;
    std::string why;
};
Decision decide(const Profiles&, std::string_view exe, Api api);
// The file named by O2G_TITLE_PROFILES (kEnvPath); unset or empty = not ok, no titles.
LoadResult loadFromEnv();
// What the render build does: AFR only with a valid file whose entry allows it.
Decision decideFromEnv(std::string_view exe, Api api);

// ---- step F detection logs (the DXVK fork, O2G_DETECT=1) ----
struct Cross {
    int gpu = 0, writer = 0;
    uint64_t frame = 0, writtenFrame = 0, kib = 0;
    std::string kind;  // texture1d | texture2d | texture3d | buffer | resource
    uint32_t bind = 0;
    bool hasBind = false;
    std::string via;
};
struct Detection {
    bool on = false;
    // The run used logical owners on one GPU (O2G_AFR=logical, docs/logical-owner-mode.md): the
    // "detection on" line says "logical owners", or an "O2G: step F owners: logical" line. Such a
    // log is for diagnosis only: buildTitle writes no entry from it.
    bool logical = false;
    int summaries = 0;        // number of summary lines (one process = one)
    int brokenSummaries = 0;  // summary lines that could not be read
    uint64_t resources = 0, framesWith = 0, frames = 0, maxReads = 0;
    double avgReads = 0, mibPerFrame = 0;
    std::vector<Cross> crosses;
    // "O2G: step F clear check: <n> render targets/UAVs first read without a prior clear"
    int clearLines = 0;
    uint64_t unclearedFirstReads = 0;
    // "O2G: mirrored writes per frame: constant <x> MiB, vertex-index <x> MiB, texture <x> MiB, persistent <x> MiB"
    int mirroredLines = 0;
    std::array<double, kWriteClasses> mirroredWriteMib{};
    // Report only (never written into a profile entry), docs/logical-owner-mode.md:
    // "O2G: step F work per frame: draws <a> (indirect <b>), dispatches <c> (indirect <d>); <n> frames"
    int workLines = 0;
    double draws = 0, drawsIndirect = 0, dispatches = 0, dispatchesIndirect = 0;
    uint64_t workFrames = 0;
    // "O2G: step F first cross position: <n> frames, min <x>, median <x>, p90 <x>" or "...: 0 frames, none";
    // x = index of the first draw or dispatch with a stale read / draws and dispatches in that frame, 0..1
    int crossPosLines = 0;
    uint64_t crossPosFrames = 0;
    double crossPosMin = 0, crossPosMedian = 0, crossPosP90 = 0;
    int brokenCounterLines = 0;
};
Detection parseDetectionLog(std::string_view text);
ResClass classify(const Cross&);

struct BuildInput {
    std::string id, name, exe;
    Api api = Api::D3D11;
    std::optional<double> budgetMib;
    std::string runRef, logSha256, tested, notes;
    bool simulated = false;
};
struct BuildResult {
    bool ok = false;
    std::string error;
    Title title;
};
// One entry from one run's detection. Fails (no entry) on simulated input, a log
// from logical owners on one GPU, a log without detection or summary, more than one summary, fewer than kMinDetectFrames
// frames, or crossing lines that disagree with the summary's resource count.
BuildResult buildTitle(const BuildInput&, const Detection&);

// ---- run folders ----
// Why the run folder counts as simulated (docs/rehearsal.md): a file named SIMULATED in it,
// below it, or in a folder between it and 'root'; or "simulated" set to a true value in a
// summary.json, run.json or run-meta.json below it. Empty = not simulated.
std::vector<std::string> simulatedReasons(const std::string& runDir, const std::string& root);
struct DetectionLogs {
    std::vector<std::string> files;  // relative to the run folder, sorted
    std::string text;                // their contents, in that order
    std::string sha256;              // over "<relative path>\n<size>\n<bytes>" of each file
    std::string error;
};
// The *.log files below runDir that contain step F lines.
DetectionLogs readDetectionLogs(const std::string& runDir);

std::string sha256Hex(std::string_view data);

}  // namespace o2g::core::profile
