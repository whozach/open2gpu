// Open2GPU layer probe: the parts without Vulkan (arguments, the safety
// decision, frame colours, the output files). SPDX-License-Identifier: MIT
//
// Tested by probe_logic_test.cpp; the probe itself is layer_probe.cpp.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace o2g::probe {

// Exit codes (also in the JSON as exitCode / exitName).
enum Exit : int {
    kOk = 0,
    kVulkanError = 1,   // a Vulkan call failed (not device lost), or the GPU lacks what the probe needs
    kBadArgs = 2,
    kDeviceLost = 3,    // VK_ERROR_DEVICE_LOST from any call
    kPixelFail = 4,     // a GPU0 frame read back with the wrong colour
    kRefused = 5,       // a safety rule said no (nothing of Vulkan was loaded unless the JSON says so)
    kWrongGpu = 6,      // the GPU the probe sees is not the one asked for (--pci), or has no PCI info
    kOutputFailed = 7,  // the JSON or CSV could not be written
    kStopped = 8,       // SIGTERM or SIGINT: stopped between frames, torn down, outputs written
};

inline const char* exitName(int c) {
    switch (c) {
        case kOk: return "ok";
        case kVulkanError: return "vulkan error";
        case kBadArgs: return "bad arguments";
        case kDeviceLost: return "device lost";
        case kPixelFail: return "pixel check failed";
        case kRefused: return "refused";
        case kWrongGpu: return "wrong gpu";
        case kOutputFailed: return "output failed";
        case kStopped: return "stopped by signal";
    }
    return "?";
}

struct Args {
    int frames = 600;           // main part, between the ramps
    double rampS = 2.0;         // ramp-up and ramp-down length (seconds each)
    double rampFps = 10.0;      // frame rate during the ramps
    std::string afr = "off";    // off: layer not asked for; pass: OPEN2GPU_AFR=1; hooks: + OPEN2GPU_AFR_TEST_HOOKS=1
    std::string layerDir;       // folder with the layer manifest (VK_ADD_IMPLICIT_LAYER_PATH); needed unless --afr=off
    bool timeline = true;       // enable timeline semaphores (routing needs them); --no-timeline turns it off
    std::string surface = "xcb";  // xcb (inside a headless gamescope only) or headless (VK_EXT_headless_surface)
    uint32_t width = 1280, height = 720;
    std::string pci = "0000:01:00.0";  // the GPU the probe must see; empty = any
    int checkEvery = 30;        // read back every n-th even frame (0 = never)
    std::string out = ".";      // folder for layer_probe.json and layer_probe.csv
    bool preflight = false;     // only the safety decision: no Vulkan, exit 0 or 5
    bool content = false;       // OPEN2GPU_AFR_CONTENT=1: the layer replays the frame on GPU1 (needs --afr=hooks)
    // clear: clear the swapchain image; copy: clear an offscreen image, copy it in;
    // upload / staged: an asset image updated in its own submit every --upload-every frames (a clear,
    // or a copy from a host buffer), copied in every frame; split: copy's clear and copy in two submits;
    // buffer: a device-local buffer updated (fill, or update and fill) and copied into a second one in
    // its own submit every --upload-every frames, the second copied into every frame's image;
    // buffer-readback: the same, each update also copying the second buffer into a host buffer
    std::string scene = "clear";
    int uploadEvery = 6;        // upload / staged / buffer: the frames that update the asset (0, n, 2n, ...)
    bool checkAll = false;      // read back odd frames too (they run on GPU1 unless the layer keeps them on GPU0)
    std::string lookup;         // a device command to look up once after vkCreateDevice (a test aid)
};

inline bool parseUnsigned(const std::string& v, long long lo, long long hi, long long& out) {
    if (v.empty() || v.size() > 12) return false;
    for (char c : v)
        if (c < '0' || c > '9') return false;
    out = std::atoll(v.c_str());
    return out >= lo && out <= hi;
}

inline bool parseSeconds(const std::string& v, double lo, double hi, double& out) {
    char* end = nullptr;
    out = std::strtod(v.c_str(), &end);
    return !v.empty() && end && *end == 0 && std::isfinite(out) && out >= lo && out <= hi;
}

inline bool validPci(const std::string& p) {  // dddd:bb:dd.f, lower-case hex
    if (p.size() != 12 || p[4] != ':' || p[7] != ':' || p[10] != '.') return false;
    for (size_t i = 0; i < p.size(); ++i) {
        if (i == 4 || i == 7 || i == 10) continue;
        const char c = p[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    }
    return p[11] <= '7';
}

inline bool parseArgs(int argc, char** argv, Args& a, std::string& err) {
    for (int i = 1; i < argc; ++i) {
        std::string s = argv[i];
        std::string k = s, v;
        if (s.rfind("--", 0) != 0) return err = "not an option: " + s, false;
        size_t eq = s.find('=');
        if (eq != std::string::npos) k = s.substr(0, eq), v = s.substr(eq + 1);
        const bool hasV = eq != std::string::npos;
        long long n = 0;
        if (k == "--frames" && hasV && parseUnsigned(v, 0, 1000000, n)) a.frames = int(n);
        else if (k == "--ramp-s" && hasV && parseSeconds(v, 0, 60, a.rampS)) {}
        else if (k == "--ramp-fps" && hasV && parseSeconds(v, 0.5, 240, a.rampFps)) {}
        else if (k == "--afr" && hasV && (v == "off" || v == "pass" || v == "hooks")) a.afr = v;
        else if (k == "--layer-dir" && hasV && !v.empty()) a.layerDir = v;
        else if (k == "--no-timeline" && !hasV) a.timeline = false;
        else if (k == "--surface" && hasV && (v == "xcb" || v == "headless")) a.surface = v;
        else if (k == "--width" && hasV && parseUnsigned(v, 16, 8192, n)) a.width = uint32_t(n);
        else if (k == "--height" && hasV && parseUnsigned(v, 16, 8192, n)) a.height = uint32_t(n);
        else if (k == "--pci" && hasV && (v.empty() || validPci(v))) a.pci = v;
        else if (k == "--check-every" && hasV && parseUnsigned(v, 0, 1000000, n)) a.checkEvery = int(n);
        else if (k == "--out" && hasV && !v.empty()) a.out = v;
        else if (k == "--preflight" && !hasV) a.preflight = true;
        else if (k == "--content" && !hasV) a.content = true;
        else if (k == "--scene" && hasV &&
                 (v == "clear" || v == "copy" || v == "upload" || v == "staged" || v == "split" || v == "buffer" ||
                  v == "buffer-readback"))
            a.scene = v;
        else if (k == "--upload-every" && hasV && parseUnsigned(v, 1, 1000000, n)) a.uploadEvery = int(n);
        else if (k == "--check-all" && !hasV) a.checkAll = true;
        else if (k == "--lookup" && hasV && v.size() > 2 && v.size() < 128 && v.rfind("vk", 0) == 0) a.lookup = v;
        else return err = "bad option: " + s, false;
    }
    if (a.afr != "off" && a.layerDir.empty()) return err = "--afr=" + a.afr + " needs --layer-dir", false;
    if (a.afr == "off" && !a.layerDir.empty()) return err = "--layer-dir without --afr=pass|hooks", false;
    if (a.content && a.afr != "hooks") return err = "--content needs --afr=hooks", false;
    return true;
}

// ---- the safety decision (before the Vulkan loader is loaded) ---------------
using EnvFn = std::function<const char*(const char*)>;
using ExistsFn = std::function<bool(const std::string&)>;
using ReadFn = std::function<bool(const std::string&, std::string&)>;

// The variables the probe sets for itself; inherited, they were on its parent too.
inline const char* const kOwnVars[] = {"OPEN2GPU_AFR", "OPEN2GPU_AFR_TEST_HOOKS", "OPEN2GPU_AFR_CONTENT",
                                       "VK_ADD_IMPLICIT_LAYER_PATH"};

// "library_path" of a driver manifest, "" if it has none.
inline std::string manifestLibrary(const std::string& json) {
    size_t k = json.find("\"library_path\"");
    if (k == std::string::npos) return "";
    size_t q1 = json.find('"', json.find(':', k) + 1);
    if (q1 == std::string::npos) return "";
    size_t q2 = json.find('"', q1 + 1);
    return q2 == std::string::npos ? "" : json.substr(q1 + 1, q2 - q1 - 1);
}

// The fake driver only when the loader is told to use nothing but driver
// manifests whose library is the test driver. Anything else (no list, a
// folder, a file that cannot be read, an added driver list) counts as real.
inline bool onlyFakeDriver(const EnvFn& env, const ReadFn& read, std::string& why) {
    const char* add = env("VK_ADD_DRIVER_FILES");
    if (add && *add) return why = "VK_ADD_DRIVER_FILES adds system drivers", false;
    const char* list = env("VK_DRIVER_FILES");
    if (!list || !*list) list = env("VK_ICD_FILENAMES");
    if (!list || !*list) return why = "the loader uses the system's drivers", false;
    std::string l = list;
    size_t p = 0;
    int n = 0;
    while (p <= l.size()) {
        size_t q = l.find(':', p);
        if (q == std::string::npos) q = l.size();
        std::string f = l.substr(p, q - p);
        p = q + 1;
        if (f.empty()) continue;
        std::string body;
        if (!read(f, body)) return why = "driver manifest " + f + " cannot be read", false;
        std::string lib = manifestLibrary(body);
        std::string base = lib.substr(lib.find_last_of('/') == std::string::npos ? 0 : lib.find_last_of('/') + 1);
        if (base.find("o2g_fake_icd") == std::string::npos) return why = "driver " + lib + " is not the test driver", false;
        ++n;
    }
    if (!n) return why = "empty driver list", false;
    return true;
}

struct Safety {
    bool ok = false;
    bool fake = false;          // only the test driver can be loaded
    std::string refusal;        // why not, when !ok
    std::vector<std::string> notes;
};

// parentMaps: the parent's /proc/<ppid>/maps; parentMapsRead false = it could not be read.
inline Safety decide(const Args& a, const EnvFn& env, const ExistsFn& exists, const ReadFn& read,
                     const std::string& parentMaps, bool parentMapsRead) {
    Safety s;
    auto set = [&](const char* name) {
        const char* v = env(name);
        return v && *v;
    };
    for (const char* v : kOwnVars)
        if (env(v)) {
            s.refusal = std::string(v) + " is in the inherited environment (so the parent has it too); "
                        "the probe sets it for itself from --afr / --layer-dir";
            return s;
        }
    if (parentMapsRead && parentMaps.find("libVkLayer_open2gpu_afr") != std::string::npos) {
        s.refusal = "the parent process has the layer library loaded";
        return s;
    }
    if (!parentMapsRead) s.notes.push_back("parent's memory map not readable: not checked for the layer");
    if (a.surface == "xcb" && !set("GAMESCOPE_WAYLAND_DISPLAY")) {
        s.refusal = "--surface=xcb runs only inside a headless gamescope (GAMESCOPE_WAYLAND_DISPLAY not set)";
        return s;
    }
    std::string why;
    s.fake = onlyFakeDriver(env, read, why);
    if (!s.fake) {
        s.notes.push_back("real driver: " + why);
        const char* real = env("O2G_PROBE_REAL");
        if (!real || std::strcmp(real, "1") != 0) {
            s.refusal = "a real GPU driver could be loaded (" + why + ") and O2G_PROBE_REAL=1 is not set";
            return s;
        }
        const char* stop = env("O2G_PROBE_STOP_FILE");
        if (!stop || !*stop) {
            s.refusal = "O2G_PROBE_REAL=1 needs O2G_PROBE_STOP_FILE (the path of the GPU stop flag) to check";
            return s;
        }
        if (exists(stop)) {
            s.refusal = std::string("the GPU stop flag exists: ") + stop;
            return s;
        }
        if (a.surface != "xcb") {
            s.refusal = "on a real driver only --surface=xcb inside a headless gamescope";
            return s;
        }
        s.notes.push_back(std::string("GPU stop flag absent: ") + stop);
    }
    s.ok = true;
    return s;
}

// --afr=hooks needs two GPUs below the layer (the twin goes on the second).
// From the layer's instance record after the probe's GPU list call: "" when
// it may go on, else why not.
inline std::string hooksGpuRefusal(bool layerAnswered, uint32_t enumerateCalls, uint32_t gpusBelow) {
    if (!layerAnswered) return "--afr=hooks needs the layer's GPU list and the layer gave none";
    if (enumerateCalls == 0) return "--afr=hooks needs the layer's GPU list and its GPU list hook was not called";
    if (gpusBelow < 2)
        return "--afr=hooks needs two GPUs (its twin is on the second) and the layer lists " + std::to_string(gpusBelow);
    return "";
}

// ---- frames ------------------------------------------------------------------
struct Schedule {
    int rampFrames = 0;  // each ramp
    int mainFrames = 0;
    int total() const { return 2 * rampFrames + mainFrames; }
    // 0 ramp-up, 1 main, 2 ramp-down
    int phase(int f) const { return f < rampFrames ? 0 : f < rampFrames + mainFrames ? 1 : 2; }
};
inline Schedule schedule(const Args& a) {
    Schedule s;
    s.rampFrames = int(std::lround(a.rampS * a.rampFps));
    s.mainFrames = a.frames;
    return s;
}
inline const char* phaseName(int p) { return p == 0 ? "ramp-up" : p == 1 ? "main" : "ramp-down"; }

// A frame's clear colour as unorm8 R, G, B, A: frame number in R and G, a
// mix in B, so neighbouring frames and a wrapped counter differ.
struct Rgba8 {
    uint8_t r, g, b, a;
};
inline Rgba8 colourOf(uint64_t frame) {
    return Rgba8{uint8_t(frame & 0xff), uint8_t((frame >> 8) & 0xff), uint8_t(0x5a ^ ((frame * 37) & 0xff)), 0xff};
}
// The four bytes in memory for a 4-byte unorm colour format: bgra = B8G8R8A8.
inline void pixelBytes(Rgba8 c, bool bgra, uint8_t out[4]) {
    out[0] = bgra ? c.b : c.r;
    out[1] = c.g;
    out[2] = bgra ? c.r : c.b;
    out[3] = c.a;
}
inline bool hasAsset(const std::string& scene) { return scene == "upload" || scene == "staged"; }
inline bool isBufferScene(const std::string& scene) { return scene == "buffer" || scene == "buffer-readback"; }
// The frame whose colour frame f shows: its own, or with an asset (upload, staged, buffer
// scenes) the asset's last update (frames 0, every, 2*every, ...).
inline uint64_t shownFrame(const std::string& scene, uint64_t f, int every) {
    if ((hasAsset(scene) || isBufferScene(scene)) && every > 0) return f - f % uint64_t(every);
    return f;
}
// Read back on frame f? Even frames only (GPU0's under 1:1 routing), every n-th;
// with `all` (--check-all) every n-th frame of either parity.
inline bool checkFrame(int f, int every, bool all = false) {
    if (every <= 0) return false;
    return all ? f % every == 0 : f % 2 == 0 && (f / 2) % every == 0;
}

// ---- outputs -------------------------------------------------------------------
inline std::string jsonEscape(const std::string& s) {
    std::string o = "\"";
    for (unsigned char c : s) {
        if (c == '"') o += "\\\"";
        else if (c == '\\') o += "\\\\";
        else if (c == '\n') o += "\\n";
        else if (c == '\t') o += "\\t";
        else if (c < 0x20 || c == 0x7f) {
            char b[8];
            std::snprintf(b, sizeof b, "\\u%04x", c);
            o += b;
        } else o += char(c);
    }
    return o + "\"";
}

// One object, keys in insertion order; values already JSON.
struct JsonObj {
    std::string body;
    JsonObj& raw(const std::string& k, const std::string& v) {
        body += (body.empty() ? "" : ",") + jsonEscape(k) + ":" + v;
        return *this;
    }
    JsonObj& str(const std::string& k, const std::string& v) { return raw(k, jsonEscape(v)); }
    JsonObj& num(const std::string& k, long long v) { return raw(k, std::to_string(v)); }
    JsonObj& real(const std::string& k, double v) {
        char b[48];
        std::snprintf(b, sizeof b, "%.6g", v);
        return raw(k, std::isfinite(v) ? b : "null");
    }
    JsonObj& flag(const std::string& k, bool v) { return raw(k, v ? "true" : "false"); }
    std::string done() const { return "{" + body + "}"; }
};
inline std::string jsonList(const std::vector<std::string>& items) {
    std::string o = "[";
    for (size_t i = 0; i < items.size(); ++i) o += (i ? "," : "") + jsonEscape(items[i]);
    return o + "]";
}

struct FrameRow {
    int frame = 0;
    int phase = 0;
    int64_t acquireNs = 0, presentNs = 0;  // CLOCK_MONOTONIC after acquire / after present returned
    int presentResult = 0;                 // VkResult
    bool checked = false, checkOk = false;
};
inline const char* kCsvHeader = "frame,phase,afr_gpu,acquire_ns,present_ns,present_result,checked,check_ok\n";
inline std::string csvRow(const FrameRow& r) {
    char b[160];
    std::snprintf(b, sizeof b, "%d,%s,%d,%lld,%lld,%d,%d,%d\n", r.frame, phaseName(r.phase), r.frame % 2,
                  (long long)r.acquireNs, (long long)r.presentNs, r.presentResult, r.checked ? 1 : 0,
                  r.checkOk ? 1 : 0);
    return b;
}

}  // namespace o2g::probe
