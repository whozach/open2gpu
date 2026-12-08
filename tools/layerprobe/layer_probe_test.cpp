// Open2GPU layer probe: runs o2g_layer_probe against the system Vulkan loader
// with only the fake driver (layer/tests/fake_icd.cpp) and the layer, one
// process per case, and checks its exit code, JSON and CSV.
// SPDX-License-Identifier: MIT
//
// Start it through layer/tests/run_loader_test.sh (a sandbox with no GPU
// device nodes and no system driver manifests); it refuses (77, skipped)
// outside such a sandbox. Every case gets a fresh, explicit environment.
#include <dirent.h>
#include <dlfcn.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "probe_logic.h"
#include "source_commit.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <string>
#include <utility>
#include <vector>

#if !defined(O2G_PROBE_BIN) || !defined(O2G_FAKE_ICD_JSON) || !defined(O2G_LAYER_MANIFEST_DIR) || !defined(O2G_LAYER_LIB)
#error "O2G_PROBE_BIN, O2G_FAKE_ICD_JSON, O2G_LAYER_MANIFEST_DIR and O2G_LAYER_LIB must be set"
#endif

namespace {

int gChecks = 0, gFailed = 0;
std::string gCase;
#define CHECK(cond)                                                                                  \
    do {                                                                                             \
        ++gChecks;                                                                                   \
        if (!(cond)) {                                                                               \
            ++gFailed;                                                                               \
            std::fprintf(stderr, "FAIL [%s] %s:%d: %s\n", gCase.c_str(), __FILE__, __LINE__, #cond); \
        }                                                                                            \
    } while (0)

std::vector<std::string> list(const char* dir) {
    std::vector<std::string> out;
    if (DIR* d = opendir(dir)) {
        while (dirent* e = readdir(d))
            if (std::strcmp(e->d_name, ".") && std::strcmp(e->d_name, "..")) out.push_back(e->d_name);
        closedir(d);
    }
    return out;
}
std::string sandboxProblem() {
    for (const std::string& n : list("/dev"))
        if (n.rfind("nvidia", 0) == 0) return "/dev/" + n + " is visible";
    struct stat st;
    if (stat("/dev/dri", &st) == 0) return "/dev/dri is visible";
    for (const char* d : {"/usr/share/vulkan/icd.d", "/etc/vulkan/icd.d", "/usr/local/share/vulkan/icd.d"})
        if (!list(d).empty()) return std::string(d) + " is not empty";
    return "";
}

std::string slurp(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

// A strict JSON reader flattened to "a.b[2].c" -> text (strings decoded,
// numbers / true / false / null as written).
struct Json {
    std::map<std::string, std::string> v;
    bool ok = false;
    std::string s;
    size_t i = 0;
    void ws() {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\n' || s[i] == '\t' || s[i] == '\r')) ++i;
    }
    bool str(std::string& out) {
        if (i >= s.size() || s[i] != '"') return false;
        ++i;
        while (i < s.size() && s[i] != '"') {
            char c = s[i++];
            if (static_cast<unsigned char>(c) < 0x20) return false;
            if (c != '\\') { out += c; continue; }
            if (i >= s.size()) return false;
            char e = s[i++];
            if (e == 'n') out += '\n';
            else if (e == 't') out += '\t';
            else if (e == 'r') out += '\r';
            else if (e == '"' || e == '\\' || e == '/') out += e;
            else if (e == 'u' && i + 4 <= s.size()) out += char(std::strtol(s.substr(i, 4).c_str(), nullptr, 16)), i += 4;
            else return false;
        }
        return i++ < s.size();
    }
    bool value(const std::string& path) {
        ws();
        if (i >= s.size()) return false;
        if (s[i] == '{' || s[i] == '[') {
            const bool obj = s[i++] == '{';
            v[path] = obj ? "{}" : "[]";
            ws();
            if (i < s.size() && s[i] == (obj ? '}' : ']')) return ++i, true;
            for (int n = 0;; ++n) {
                std::string k;
                if (obj) {
                    ws();
                    if (!str(k)) return false;
                    ws();
                    if (i >= s.size() || s[i++] != ':') return false;
                }
                std::string sub = obj ? (path.empty() ? k : path + "." + k) : path + "[" + std::to_string(n) + "]";
                if (obj && v.count(sub)) return false;  // duplicate key
                if (!value(sub)) return false;
                ws();
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                return i < s.size() && s[i++] == (obj ? '}' : ']');
            }
        }
        if (s[i] == '"') {
            std::string out;
            if (!str(out)) return false;
            v[path] = out;
            return true;
        }
        size_t j = i;
        while (j < s.size() && std::strchr("-+.eE0123456789truefalsn", s[j])) ++j;
        if (j == i) return false;
        v[path] = s.substr(i, j - i);
        i = j;
        return true;
    }
    explicit Json(std::string text) : s(std::move(text)) {
        ok = value("");
        ws();
        ok = ok && i == s.size();
    }
    std::string operator[](const std::string& k) const {
        auto it = v.find(k);
        return it == v.end() ? "(missing)" : it->second;
    }
    long long n(const std::string& k) const { return std::atoll((*this)[k].c_str()); }
};

struct Result {
    int rc = -1;
    std::string out;   // the probe's stdout
    Json json{""};
    std::vector<std::string> csv;  // lines
};

struct Case {
    std::string name;
    std::vector<std::string> args;                // after the common ones
    std::map<std::string, std::string> env;       // on top of the common environment ("" value = remove)
    bool common = true;                           // the common arguments and fake-driver environment
};

const char* const kPass[] = {"ASAN_OPTIONS", "UBSAN_OPTIONS", "LSAN_OPTIONS", "TSAN_OPTIONS", "PATH"};

std::string outDir(const std::string& name) { return "/tmp/o2g-probe-" + name; }

// fork + exec the probe with exactly this environment; `wrap` runs in the child before exec
Result run(const Case& c, std::function<void()> wrap = nullptr, int termAfterMs = 0) {
    Result r;
    const std::string dir = outDir(c.name);
    mkdir(dir.c_str(), 0700);
    std::map<std::string, std::string> env;
    for (const char* k : kPass)
        if (const char* v = std::getenv(k)) env[k] = v;
    env["HOME"] = "/tmp";
    env["XDG_DATA_DIRS"] = "/nonexistent";
    env["XDG_CONFIG_DIRS"] = "/nonexistent";
    std::vector<std::string> args = {O2G_PROBE_BIN};
    if (c.common) {
        env["VK_DRIVER_FILES"] = O2G_FAKE_ICD_JSON;
        env["O2G_FAKE_ICD_GPUS"] = "2";
        env["O2G_FAKE_ICD_ROUTE"] = "1";
        env["O2G_FAKE_ICD_EXEC"] = "1";
        env["O2G_FAKE_ICD_PCI"] = "0000:01:00.0,0000:07:00.0";
        env["O2G_FAKE_ICD_VENDOR"] = "test";
        for (const char* a : {"--surface=headless", "--frames=12", "--ramp-s=0.1", "--ramp-fps=50", "--check-every=1"})
            args.push_back(a);
        args.push_back("--out=" + dir);
    }
    for (auto& [k, v] : c.env) {  // an empty value removes the variable
        if (v.empty()) env.erase(k);
        else env[k] = v;
    }
    for (auto& a : c.args) args.push_back(a);
    std::vector<std::string> envs;
    for (auto& [k, v] : env) envs.push_back(k + "=" + v);
    int pipefd[2];
    if (pipe(pipefd) != 0) return r;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(pipefd[1], 1);
        close(pipefd[0]);
        close(pipefd[1]);
        if (wrap) wrap();
        std::vector<char*> av, ev;
        for (auto& a : args) av.push_back(a.data());
        av.push_back(nullptr);
        for (auto& e : envs) ev.push_back(e.data());
        ev.push_back(nullptr);
        execve(av[0], av.data(), ev.data());
        _exit(126);
    }
    close(pipefd[1]);
    if (termAfterMs) {
        timespec ts{termAfterMs / 1000, (termAfterMs % 1000) * 1000000L};
        nanosleep(&ts, nullptr);
        kill(pid, SIGTERM);
    }
    char buf[4096];
    for (ssize_t k; (k = read(pipefd[0], buf, sizeof buf)) > 0;) r.out.append(buf, size_t(k));
    close(pipefd[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    r.rc = WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    if (std::getenv("O2G_PROBE_TEST_VERBOSE")) std::fprintf(stderr, "[%s] rc %d: %s", c.name.c_str(), r.rc, r.out.c_str());
    r.json = Json(slurp(dir + "/layer_probe.json"));
    std::string csv = slurp(dir + "/layer_probe.csv");
    for (size_t p = 0, q; (q = csv.find('\n', p)) != std::string::npos; p = q + 1) r.csv.push_back(csv.substr(p, q - p));
    return r;
}

constexpr int kRamp = 5, kMain = 12, kTotal = 2 * kRamp + kMain;  // --ramp-s=0.1 at 50 fps, --frames=12
const std::string kLayerArgs = std::string("--layer-dir=") + O2G_LAYER_MANIFEST_DIR;

void begin(const std::string& name) { gCase = name; }

// The layer's route history in the dump (o2gAfrLayerRouteHistory): initial,
// min, max, changes, and as many listed changes as there were (up to 16).
bool routeHistory(const Json& j, int initial, int mn, int mx, int changes) {
    const std::string d = "layer.device.";
    bool ok = j.n(d + "routeStateInitial") == initial && j.n(d + "routeStateMin") == mn &&
              j.n(d + "routeStateMax") == mx && j.n(d + "routeStateChanges") == changes &&
              j[d + "routeStateInitial"] != "(missing)" && j[d + "routeChanges"] == "[]" &&
              j.n(d + "routeChangesDropped") == 0 && j[d + "routeChanges[" + std::to_string(changes) + "]"] == "(missing)" &&
              (changes == 0 || j[d + "routeChanges[" + std::to_string(changes - 1) + "]"] == "{}");
    if (!ok)
        std::fprintf(stderr, "  [%s] route history: initial %s min %s max %s changes %s\n", gCase.c_str(),
                     j[d + "routeStateInitial"].c_str(), j[d + "routeStateMin"].c_str(), j[d + "routeStateMax"].c_str(),
                     j[d + "routeStateChanges"].c_str());
    for (int k = 0; !ok && k < 16 && j[d + "routeChanges[" + std::to_string(k) + "]"] == "{}"; ++k) {
        const std::string e = d + "routeChanges[" + std::to_string(k) + "].";
        std::fprintf(stderr, "    change %d: frame %s, %s -> %s\n", k, j[e + "frame"].c_str(), j[e + "fromName"].c_str(),
                     j[e + "toName"].c_str());
    }
    return ok;
}

// The run went through: every frame presented, every even frame checked, CSV complete.
void checkFullRun(const Result& r, bool checksPass = true) {
    const Json& j = r.json;
    CHECK(j.ok);
    CHECK(j["format"] == "o2g-layer-probe" && j["version"] == "1");
    CHECK(j.n("schedule.total") == kTotal && j.n("schedule.rampFrames") == kRamp);
    CHECK(j.n("frames.presented") == kTotal && j.n("frames.submitted") == kTotal);
    CHECK(j["pixelChecks.enabled"] == "true" && j.n("pixelChecks.done") == kTotal / 2);
    if (checksPass) CHECK(j.n("pixelChecks.failed") == 0 && j.n("pixelChecks.firstFailFrame") == -1);
    CHECK(j["gpu.pci"] == "0000:01:00.0" && j["gpu.name"] == "o2g fake driver");
    CHECK(j.n("swapchain.width") == 640 && j.n("swapchain.height") == 360 && j.n("swapchain.images") == 3);
    CHECK(j.n("swapchain.format") == 44);  // B8G8R8A8_UNORM chosen over the SRGB format listed first
    CHECK(j["safety.ok"] == "true" && j["safety.fakeDriverOnly"] == "true");
    CHECK(r.csv.size() == size_t(kTotal) + 1);
    if (r.csv.size() == size_t(kTotal) + 1) {
        CHECK(r.csv[0] == "frame,phase,afr_gpu,acquire_ns,present_ns,present_result,checked,check_ok");
        int checked = 0, okRows = 0;
        for (int f = 0; f < kTotal; ++f) {
            const std::string& l = r.csv[size_t(f) + 1];
            const char* phase = f < kRamp ? "ramp-up" : f < kRamp + kMain ? "main" : "ramp-down";
            CHECK(l.rfind(std::to_string(f) + "," + phase + "," + std::to_string(f % 2) + ",", 0) == 0);
            CHECK(l.find(",1000001003,") != std::string::npos);  // the fake driver's VK_SUBOPTIMAL_KHR, unchanged
            checked += l.size() > 4 && l[l.size() - 3] == '1';
            okRows += l.size() > 4 && l.compare(l.size() - 3, 3, "1,1") == 0;
        }
        CHECK(checked == kTotal / 2);
        if (checksPass) CHECK(okRows == kTotal / 2);
    }
}

// The ramp frames were paced at --ramp-fps: 50 fps, so each ramp is >= 4 gaps of 20 ms.
void checkPacing(const Result& r) {
    if (r.csv.size() != size_t(kTotal) + 1) return;
    auto acq = [&](int f) {  // the 4th column, acquire_ns
        const std::string& l = r.csv[size_t(f) + 1];
        size_t p = 0;
        for (int k = 0; k < 3; ++k) p = l.find(',', p) + 1;
        return std::atoll(l.c_str() + p);
    };
    CHECK(acq(kRamp - 1) - acq(0) >= (kRamp - 1) * 19'000'000LL);
    CHECK(acq(kTotal - 1) - acq(kTotal - kRamp) >= (kRamp - 1) * 19'000'000LL);
}

// The fake driver's present log (O2G_FAKE_ICD_PRESENT_LOG): per presented
// image its colour (rrggbb) and the count of commands that used another
// device's handle so far. Frames whose colour is not the one they should show
// (colourOf of shownFrame: their own, or the asset's last update) go to `wrong`.
struct Presented {
    int lines = 0, lastMisuse = -1;
    std::vector<int> wrong;
};
Presented presentLog(const std::string& path, const std::string& scene = "clear", int every = 6) {
    Presented p;
    const std::string body = slurp(path);
    for (size_t a = 0, b; (b = body.find('\n', a)) != std::string::npos; a = b + 1) {
        const std::string l = body.substr(a, b - a);
        const o2g::probe::Rgba8 c = o2g::probe::colourOf(o2g::probe::shownFrame(scene, uint64_t(p.lines), every));
        char want[8];
        std::snprintf(want, sizeof want, "%02x%02x%02x", c.r, c.g, c.b);
        if (l.size() < 8 || l.compare(0, 6, want) != 0 || l[6] != ' ') p.wrong.push_back(p.lines);
        p.lastMisuse = l.size() > 7 ? std::atoi(l.c_str() + 7) : -1;
        ++p.lines;
    }
    return p;
}
std::string framesOf(const std::vector<int>& v) {
    std::string o;
    for (size_t i = 0; i < v.size() && i < 12; ++i) o += (i ? "," : "") + std::to_string(v[i]);
    return v.size() > 12 ? o + ",..." : o;
}
// A content run: the switch's case name and extra arguments, with the present log on.
Result runContent(const std::string& name, std::vector<std::string> extra, Presented& seen) {
    const std::string log = outDir(name) + "/presented.txt";
    unlink(log.c_str());
    std::vector<std::string> args = {"--afr=hooks", kLayerArgs};
    for (auto& e : extra) args.push_back(e);
    Result r = run({name, args, {{"O2G_FAKE_ICD_PRESENT_LOG", log}}});
    std::string scene = "clear";
    int every = 6;
    for (auto& e : extra) {
        if (e.rfind("--scene=", 0) == 0) scene = e.substr(8);
        if (e.rfind("--upload-every=", 0) == 0) every = std::atoi(e.c_str() + 15);
    }
    seen = presentLog(log, scene, every);
    const std::string c = "layer.device.content.";
    if (std::getenv("O2G_PROBE_TEST_VERBOSE") || seen.lines != kTotal)
        std::fprintf(stderr,
                     "  [%s] presented %d, wrong [%s], misuse %d; content enabled %s replayed %s blocked %s images %s/%s "
                     "memory %s/%s live %s/%s note \"%s\"; crossings %s fallbacks %s\n",
                     name.c_str(), seen.lines, framesOf(seen.wrong).c_str(), seen.lastMisuse,
                     r.json[c + "enabled"].c_str(), r.json[c + "cmdsReplayed"].c_str(), r.json[c + "cmdsBlocked"].c_str(),
                     r.json[c + "imagesMirrored"].c_str(), r.json[c + "imagesNotMirrored"].c_str(),
                     r.json[c + "memoryMirrored"].c_str(), r.json[c + "memoryNotMirrored"].c_str(),
                     r.json[c + "liveTwinImages"].c_str(), r.json[c + "liveTwinMemory"].c_str(),
                     r.json[c + "note"].c_str(), r.json["layer.device.crossings"].c_str(),
                     r.json["layer.device.fallbacks"].c_str());
    const std::string fr = "layer.device.frames.";
    if (std::getenv("O2G_PROBE_TEST_VERBOSE") || seen.lines != kTotal)
        std::fprintf(stderr,
                     "  [%s] frames: gpu1 %s moved %s split %s held %s caughtUp %s broadcasts %s (warm-up %s) stale "
                     "gpu1 %s gpu0 %s tracked %s kept %s, buffers %s kept %s; routed %s/%s; checks %s failed %s\n",
                     name.c_str(), r.json[fr + "framesGpu1"].c_str(), r.json[fr + "framesMoved"].c_str(),
                     r.json[fr + "framesSplit"].c_str(), r.json[fr + "submitsHeld"].c_str(),
                     r.json[fr + "cmdBuffersCaughtUp"].c_str(), r.json[fr + "broadcasts"].c_str(),
                     r.json[fr + "warmupBroadcasts"].c_str(), r.json[fr + "staleGpu1"].c_str(),
                     r.json[fr + "staleGpu0"].c_str(), r.json[fr + "imagesTracked"].c_str(),
                     r.json[fr + "imagesKept"].c_str(), r.json[fr + "buffersTracked"].c_str(),
                     r.json[fr + "buffersKept"].c_str(), r.json["layer.device.routedGpu0"].c_str(),
                     r.json["layer.device.routedGpu1"].c_str(), r.json["pixelChecks.done"].c_str(),
                     r.json["pixelChecks.failed"].c_str());
    return r;
}

void testContent() {
    const std::string c = "layer.device.content.";
    Presented seen;
    // Every frame shows its own colour: GPU1's frames (odd) are the app's
    // real frame, replayed on the twin with the twin's handles.
    begin("content_copy");
    Result r = runContent("content_copy", {"--content", "--scene=copy"}, seen);
    CHECK(r.rc == 0);
    checkFullRun(r);
    CHECK(seen.lines == kTotal && seen.wrong.empty() && seen.lastMisuse == 0);
    CHECK(r.json.n(c + "enabled") == 1 &&
          r.json[c + "note"] == "on: replayed on GPU1; host memory shared; first block: vkCmdCopyImageToBuffer: a "
                                "write into host memory (a read-back) stays on GPU0");
    CHECK(r.json.n("layer.device.crossings") == kTotal / 2 && r.json.n("layer.device.fallbacks") == 0 &&
          r.json.n("layer.device.routedGpu1") == kTotal / 2);
    // per frame 6 replayed: 4 barriers, the clear and the copy (odd frames); the even frames'
    // read-back replays its barrier, then its copy to a host buffer blocks that twin command
    // buffer (the frame is GPU0's anyway) and the last barrier is not recorded on GPU1
    CHECK(r.json.n(c + "cmdsReplayed") == 6 * kTotal && r.json.n(c + "cmdsBlocked") == kTotal / 2);
    // the 3 offscreen images and their device-local memory; the 3 read-back buffers get twins, and
    // their host memory is shared by both devices (pages imported into each)
    CHECK(r.json.n(c + "imagesMirrored") == 3 && r.json.n(c + "imagesNotMirrored") == 0 &&
          r.json.n(c + "memoryMirrored") == 3 && r.json.n(c + "memoryNotMirrored") == 0 &&
          r.json.n(c + "memoryShared") == 3 && r.json.n(c + "buffersMirrored") == 3 &&
          r.json.n(c + "buffersNotMirrored") == 0);
    CHECK(r.json.n(c + "liveTwinImages") == 3 && r.json.n(c + "liveTwinMemory") == 6 &&
          r.json.n(c + "liveTwinBuffers") == 3);
    CHECK(r.json["layerAfter.device"] == "null" && r.json.n("layerAfter.counters.liveDevices") == 0);
    // per frame (src/frame_track.h): frame 0's read-back keeps the warm-up on GPU0; frame 1 is the
    // first GPU1 frame to write its slot's offscreen image, not yet seen to be per-frame, so GPU0
    // runs it too; from frame 3 the slots' images are known per-frame and nothing else is doubled
    const std::string fr = "layer.device.frames.";
    CHECK(r.json.n(fr + "framesGpu1") == kTotal / 2 && r.json.n(fr + "broadcasts") == 1 &&
          r.json.n(fr + "warmupBroadcasts") == 0 && r.json.n(fr + "framesMoved") == 0 &&
          r.json.n(fr + "framesSplit") == 0 && r.json.n(fr + "staleGpu1") == 0 && r.json.n(fr + "staleGpu0") == 0 &&
          r.json.n(fr + "imagesTracked") == 3 && r.json.n(fr + "imagesKept") == 0);

    // The same app without the switch: GPU1's frames are empty, and the log sees it.
    begin("copy_no_content");
    r = runContent("copy_no_content", {"--scene=copy"}, seen);
    CHECK(r.rc == 0);  // the probe checks only GPU0's frames
    CHECK(seen.lines == kTotal && seen.wrong.size() == size_t(kTotal / 2) && seen.lastMisuse == 0);
    for (size_t i = 0; i < seen.wrong.size(); ++i) CHECK(seen.wrong[i] == 2 * int(i) + 1);
    CHECK(r.json.n(c + "enabled") == 0 && r.json[c + "note"] == "off: no OPEN2GPU_AFR_CONTENT=1" &&
          r.json.n(c + "cmdsReplayed") == 0);
    CHECK(r.json.n("layer.device.crossings") == kTotal / 2);

    // The clear straight into the swapchain image: the image GPU1 renders is the stand-in.
    begin("content_clear");
    r = runContent("content_clear", {"--content"}, seen);
    CHECK(r.rc == 0);
    checkFullRun(r);
    CHECK(seen.lines == kTotal && seen.wrong.empty() && seen.lastMisuse == 0);
    CHECK(r.json.n(c + "cmdsReplayed") == 3 * kTotal && r.json.n(c + "cmdsBlocked") == kTotal / 2 &&
          r.json.n(c + "imagesMirrored") == 0 && r.json.n("layer.device.crossings") == kTotal / 2);

    // Reading every frame back: a copy to a host buffer blocks the twin, so
    // every frame stays on GPU0 (fallbacks), and every frame is checked right.
    begin("content_readback");
    r = runContent("content_readback", {"--content", "--scene=copy", "--check-all"}, seen);
    CHECK(r.rc == 0);
    CHECK(r.json.n("pixelChecks.done") == kTotal && r.json.n("pixelChecks.failed") == 0);
    CHECK(seen.lines == kTotal && seen.wrong.empty() && seen.lastMisuse == 0);
    CHECK(r.json.n("layer.device.crossings") == 0 && r.json.n("layer.device.fallbacks") == kTotal / 2 &&
          r.json.n(c + "cmdsBlocked") == kTotal);

    // A command the layer's headers do not know (a newer driver's): once the
    // app asks for it, nothing GPU1 records can be trusted, so every frame
    // stays on GPU0 and the note says why.
    begin("content_future_cmd");
    r = runContent("content_future_cmd", {"--content", "--scene=copy", "--lookup=vkCmdO2gTestFutureCommand"}, seen);
    CHECK(r.rc == 0 && r.json["lookupFound"] == "true");
    CHECK(seen.lines == kTotal && seen.wrong.empty() && seen.lastMisuse == 0);
    CHECK(r.json.n(c + "enabled") == 1 &&
          r.json[c + "note"] == "stopped: vkCmdO2gTestFutureCommand is not known to this build");
    CHECK(r.json.n("layer.device.crossings") == 0 && r.json.n("layer.device.fallbacks") == kTotal / 2 &&
          r.json.n(c + "cmdsBlocked") == kTotal && r.json.n(c + "cmdsReplayed") == 0);

    // ---- per-frame rules (docs/p5-gpu1-frame-content.md sections 5 and 6)
    // A one-off upload: an asset image cleared in a submit of its own at frames 0, 6, 12 and 18
    // (GPU0 frames), copied into every frame. Warm-up runs frame 0's update on both GPUs; once
    // frame 1 read the asset before writing it, its contents live across frames and every
    // later update runs on both too, so GPU1's frames show it and all 11 cross.
    begin("content_upload");
    r = runContent("content_upload", {"--content", "--scene=upload"}, seen);
    CHECK(r.rc == 0);
    checkFullRun(r);
    CHECK(r.json.n("frames.extraSubmits") == 4);
    CHECK(seen.lines == kTotal && seen.wrong.empty() && seen.lastMisuse == 0);
    CHECK(r.json.n("layer.device.crossings") == kTotal / 2 && r.json.n("layer.device.fallbacks") == 0);
    CHECK(r.json.n(fr + "broadcasts") == 4 && r.json.n(fr + "warmupBroadcasts") == 1 &&
          r.json.n(fr + "staleGpu1") == 0 && r.json.n(fr + "staleGpu0") == 0 && r.json.n(fr + "imagesKept") == 1 &&
          r.json.n(fr + "framesMoved") == 0 && r.json.n(fr + "submitsHeld") == 0);

    // The same with updates every 5th frame: frames 5 and 15 are GPU1 frames, whose update
    // also runs on GPU0 (the next frame, on GPU0, shows it).
    begin("content_upload_odd");
    r = runContent("content_upload_odd", {"--content", "--scene=upload", "--upload-every=5"}, seen);
    CHECK(r.rc == 0);
    checkFullRun(r);
    CHECK(seen.lines == kTotal && seen.wrong.empty() && seen.lastMisuse == 0);
    CHECK(r.json.n("layer.device.crossings") == kTotal / 2 && r.json.n(fr + "broadcasts") == 5 &&
          r.json.n(fr + "staleGpu1") == 0 && r.json.n(fr + "staleGpu0") == 0);

    // A staged texture upload (build-order step 2's test): the CPU writes the colour into a host
    // buffer whose pages both devices import, and a copy takes it into the asset. GPU1 records
    // the copy from its own twin of the host buffer (the same bytes), the update runs on both
    // GPUs like the clear above, and GPU1's frames show the upload: all 11 cross.
    begin("content_staged");
    r = runContent("content_staged", {"--content", "--scene=staged"}, seen);
    CHECK(r.rc == 0);
    checkFullRun(r);
    CHECK(seen.lines == kTotal && seen.wrong.empty() && seen.lastMisuse == 0);
    CHECK(r.json.n("layer.device.crossings") == kTotal / 2 && r.json.n("layer.device.fallbacks") == 0 &&
          r.json.n(fr + "staleGpu1") == 0 && r.json.n(fr + "broadcasts") == 4 && r.json.n(fr + "warmupBroadcasts") == 1 &&
          r.json.n(fr + "staleGpu0") == 0 && r.json.n(fr + "imagesKept") == 1);
    // 3 staging buffers and 3 read-back buffers, all in shared host memory: nothing to track per GPU
    CHECK(r.json.n(c + "memoryShared") == 6 && r.json.n(c + "buffersMirrored") == 6 &&
          r.json.n(fr + "buffersTracked") == 0);

    // A device-local buffer asset: each update fills buffer A (every second one writes its first
    // 64 KiB with vkCmdUpdateBuffer and fills the rest), copies A into B, and every frame copies B
    // into its image. B is read in frames before they write it: it lives across frames, so each
    // update runs on both GPUs, and GPU1's frames show it.
    begin("content_buffer");
    r = runContent("content_buffer", {"--content", "--scene=buffer"}, seen);
    CHECK(r.rc == 0);
    checkFullRun(r);
    CHECK(r.json.n("frames.extraSubmits") == 4);
    CHECK(seen.lines == kTotal && seen.wrong.empty() && seen.lastMisuse == 0);
    CHECK(r.json.n("layer.device.crossings") == kTotal / 2 && r.json.n("layer.device.fallbacks") == 0);
    CHECK(r.json.n(fr + "broadcasts") == 4 && r.json.n(fr + "warmupBroadcasts") == 1 && r.json.n(fr + "staleGpu1") == 0 &&
          r.json.n(fr + "staleGpu0") == 0 && r.json.n(fr + "buffersTracked") == 2 && r.json.n(fr + "imagesTracked") == 0);
    // B is kept (read before written); so is A, conservatively: the update at frame 6 starts with
    // a partial write (vkCmdUpdateBuffer of 64 KiB), and the layer does not add up ranges
    CHECK(r.json.n(fr + "buffersKept") == 2);
    CHECK(r.json.n(c + "buffersMirrored") == 5 && r.json.n(c + "memoryMirrored") == 2 && r.json.n(c + "memoryShared") == 3);

    // The same with updates every 5th frame: two of them in GPU1 frames, also run on GPU0.
    begin("content_buffer_odd");
    r = runContent("content_buffer_odd", {"--content", "--scene=buffer", "--upload-every=5"}, seen);
    CHECK(r.rc == 0);
    checkFullRun(r);
    CHECK(seen.lines == kTotal && seen.wrong.empty() && seen.lastMisuse == 0);
    CHECK(r.json.n("layer.device.crossings") == kTotal / 2 && r.json.n(fr + "broadcasts") == 5 &&
          r.json.n(fr + "staleGpu1") == 0 && r.json.n(fr + "staleGpu0") == 0);

    // Each update also reads B back into a host buffer: the read-back blocks the twin, so the
    // update runs on GPU0 only and GPU1's B is out of date; every GPU1 frame reads it and stays
    // on GPU0. The picture is right.
    begin("content_buffer_readback");
    r = runContent("content_buffer_readback", {"--content", "--scene=buffer-readback"}, seen);
    CHECK(r.rc == 0);
    checkFullRun(r);
    CHECK(seen.lines == kTotal && seen.wrong.empty() && seen.lastMisuse == 0);
    CHECK(r.json.n("layer.device.crossings") == 0 && r.json.n("layer.device.fallbacks") == kTotal / 2 &&
          r.json.n(fr + "staleGpu1") == kTotal / 2 && r.json.n(fr + "broadcasts") == 0 &&
          r.json.n(fr + "buffersKept") == 2);

    // Two submits per frame (clear, then copy): both halves on the frame's GPU.
    begin("content_split");
    r = runContent("content_split", {"--content", "--scene=split"}, seen);
    CHECK(r.rc == 0);
    checkFullRun(r);
    CHECK(r.json.n("frames.extraSubmits") == kTotal);
    CHECK(seen.lines == kTotal && seen.wrong.empty() && seen.lastMisuse == 0);
    CHECK(r.json.n("layer.device.crossings") == kTotal / 2 && r.json.n("layer.device.routedGpu1") == kTotal &&
          r.json.n(fr + "framesGpu1") == kTotal / 2 && r.json.n(fr + "framesMoved") == 0 &&
          r.json.n(fr + "framesSplit") == 0);
    // frame 0: warm-up on both (the first half; the second reads back); frame 1: the first
    // GPU1 write of its slot's image, on both
    CHECK(r.json.n(fr + "broadcasts") == 2 && r.json.n(fr + "warmupBroadcasts") == 1);

    // ... with every frame read back: a GPU1 frame's second half cannot run on GPU1, so the
    // frame moves to GPU0, which first runs the half GPU1 already ran (catch-up). Nothing
    // crosses, and every frame is right and checked.
    begin("content_split_readback");
    r = runContent("content_split_readback", {"--content", "--scene=split", "--check-all"}, seen);
    CHECK(r.rc == 0);
    CHECK(r.json.n("pixelChecks.done") == kTotal && r.json.n("pixelChecks.failed") == 0);
    CHECK(seen.lines == kTotal && seen.wrong.empty() && seen.lastMisuse == 0);
    CHECK(r.json.n("layer.device.crossings") == 0 && r.json.n(fr + "framesGpu1") == kTotal / 2 &&
          r.json.n(fr + "framesMoved") == kTotal / 2 && r.json.n(fr + "framesSplit") == 0);
    // frame 1's first half ran on both GPUs (above): nothing to catch up there
    CHECK(r.json.n(fr + "cmdBuffersCaughtUp") == kTotal / 2 - 1);

    // The switch off on its own terms: routing off (no timeline semaphores).
    begin("content_no_routing");
    r = runContent("content_no_routing", {"--content", "--scene=copy", "--no-timeline"}, seen);
    CHECK(r.rc == 0 && r.json.n(c + "enabled") == 0 && r.json[c + "note"] == "off: routing is off" &&
          r.json.n(c + "imagesMirrored") == 0);
    CHECK(seen.lines == kTotal && seen.wrong.empty());  // all frames on GPU0
}

void testCases() {
    // ---- S0: no layer
    begin("off");
    Result r = run({"off", {"--afr=off"}, {}});
    CHECK(r.rc == 0);
    checkFullRun(r);
    checkPacing(r);
    CHECK(r.json["loaderLoaded"] == "true" && r.json["layerLoaded"] == "false");
    CHECK(r.json["layer"] == "null" && r.json["layerAfter"] == "null");
    CHECK(r.json.n("gpu.shown") == 2 && r.json["gpu.shownPci[1]"] == "0000:07:00.0");
    CHECK(r.json["exitName"] == "ok" && r.json["exitReason"].empty());

    // ---- S1: the layer loaded, pass-through
    begin("pass");
    r = run({"pass", {"--afr=pass", kLayerArgs}, {}});
    CHECK(r.rc == 0);
    checkFullRun(r);
    CHECK(r.json["layerLoaded"] == "true" && r.json["layer.format"] == "o2g-afr-layer-dump");
    CHECK(r.json.n("layer.instance.gate") == 3 && r.json["layer.instance.gateName"] == "off: no OPEN2GPU_AFR_TEST_HOOKS=1");
    CHECK(r.json.n("layer.instance.gpusBelow") == 0);  // pass-through: the layer does not list GPUs
    CHECK(r.json.n("layer.device.twinCreated") == 0 && r.json.n("layer.device.routeState") == 0);
    CHECK(routeHistory(r.json, 0, 0, 0, 0));  // off from vkCreateDevice to the end
    CHECK(r.json.n("gpu.shown") == 2);

    // ---- S2: the twin, no routing (no timeline semaphores)
    begin("twin");
    r = run({"twin", {"--afr=hooks", kLayerArgs, "--no-timeline"}, {}});
    CHECK(r.rc == 0);
    checkFullRun(r);
    CHECK(r.json.n("layer.instance.gate") == 0 && r.json.n("layer.instance.gpusBelow") == 2 &&
          r.json.n("layer.instance.gpusShown") == 1 && r.json.n("gpu.shown") == 1);
    CHECK(r.json.n("layer.device.twinCreated") == 1 && r.json.n("layer.device.twinQueueReady") == 1 &&
          r.json.n("layer.device.twinMissingExtensions") == 0 && r.json.n("layer.device.twinLive") == 1);
    CHECK(r.json.n("layer.device.routeState") == 0 && r.json.n("layer.device.routedGpu1") == 0);
    CHECK(routeHistory(r.json, 0, 0, 0, 0));
    CHECK(r.json["layer.device.routeNote"].find("timeline") != std::string::npos);
    CHECK(r.json.n("layer.device.presentedImages") == kTotal && r.json.n("layer.device.frame") == kTotal);
    CHECK(r.json.n("layerAfter.counters.liveDevices") == 0 && r.json["layerAfter.device"] == "null");
    if (r.json["layer.device.routeNote"].find("timeline") == std::string::npos)
        std::fprintf(stderr, "  route note: %s\n", r.json["layer.device.routeNote"].c_str());

    // ---- S3: routing 1:1
    begin("routed");
    r = run({"routed", {"--afr=hooks", kLayerArgs}, {}});
    CHECK(r.rc == 0);
    checkFullRun(r);  // GPU0 (even) frames read back right through the layer's game lane
    const Json& j = r.json;
    CHECK(j.n("layer.device.routeState") == 1 && j["layer.device.routeStateName"] == "on");
    CHECK(routeHistory(j, 1, 1, 1, 0));  // on for the whole run, measured
    // the source commit: the probe's own and the loaded layer's, both this build's
    CHECK(j["build.commit"] == O2G_SOURCE_COMMIT && j["layer.build.commit"] == O2G_SOURCE_COMMIT &&
          j["layerAfter.build.commit"] == O2G_SOURCE_COMMIT);
    // ... and as one marker string in each file (run-stage.sh reads it from there)
    for (const char* f : {O2G_PROBE_BIN, O2G_LAYER_LIB}) {
        std::ifstream in(f, std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const std::string marker = O2G_SOURCE_COMMIT_MARKER;
        const size_t at = bytes.find(marker);
        CHECK(at != std::string::npos && at + marker.size() < bytes.size() && bytes[at + marker.size()] == '\0');
        if (at == std::string::npos) std::fprintf(stderr, "  no commit marker in %s\n", f);
    }
    CHECK(j.n("layer.device.submits") == kTotal && j.n("layer.device.routedGpu1") == kTotal / 2 &&
          j.n("layer.device.routedGpu0") == kTotal / 2);
    CHECK(j.n("layer.device.crossings") == kTotal / 2 && j.n("layer.device.crossSkipped") == 0 &&
          j.n("layer.device.fallbacks") == 0 && j.n("layer.device.linkCopies") == kTotal / 2);
    CHECK(j.n("layer.device.handoffs") >= kTotal / 2 && j.n("layer.device.presentedImages") == kTotal);
    CHECK(j.n("layer.device.linkHostBytes") == 3 * 640 * 360 * 4);
    CHECK(j["layer.device.routeNote"].find("teardown:") == std::string::npos);
    const std::string td = j["layerAfter.counters.lastTeardown"];
    CHECK(td.find("drain link") != std::string::npos && td.find("presenter") != std::string::npos &&
          td.find("(failed)") == std::string::npos && td.find("(abandoned)") == std::string::npos);
    if (j.n("layer.device.routeState") != 1) std::fprintf(stderr, "  route note: %s\n", j["layer.device.routeNote"].c_str());

    // ---- exit 3: device lost (the 5th submit), JSON still written
    begin("lost");
    r = run({"lost", {"--afr=off"}, {{"O2G_FAKE_ICD_LOSE_AT_SUBMIT", "5"}}});
    CHECK(r.rc == 3 && r.json.ok && r.json.n("exitCode") == 3 && r.json["exitName"] == "device lost");
    CHECK(r.json["exitReason"].find("vkQueueSubmit: VK_ERROR_DEVICE_LOST") != std::string::npos);
    CHECK(r.json.n("frames.submitted") == 4 && r.json.n("frames.presented") == 4 && r.csv.size() == 5);

    begin("lost_routed");  // the device is lost under routing: the game's submit sees it
    r = run({"lost_routed", {"--afr=hooks", kLayerArgs}, {{"O2G_FAKE_ICD_LOSE_AT_SUBMIT", "6"}}});
    CHECK(r.rc == 3 && r.json["exitName"] == "device lost" && r.json.n("frames.presented") < kTotal);
    CHECK(r.json["layerAfter.counters.lastTeardown"] != "(missing)");
    // The history shows the order (the final state alone says only "lost"): the fake driver counts
    // submits over both GPUs, so the 6th is the twin's in frame 1 (GPU0 only from there), and the
    // next one, GPU0's in frame 2, loses the device; the probe stops in that frame.
    CHECK(routeHistory(r.json, 1, 1, 3, 2));
    CHECK(r.json.n("layer.device.routeChanges[0].frame") == 1 && r.json["layer.device.routeChanges[0].fromName"] == "on" &&
          r.json["layer.device.routeChanges[0].toName"] == "gpu0 only");
    CHECK(r.json.n("layer.device.routeChanges[1].frame") == 2 && r.json["layer.device.routeChanges[1].toName"] == "lost" &&
          r.json.n("frames.presented") == 2);

    // ---- exit 4: a GPU0 frame reads back wrong
    begin("corrupt");
    r = run({"corrupt", {"--afr=off"}, {{"O2G_FAKE_ICD_CORRUPT", "1"}}});
    CHECK(r.rc == 4 && r.json["exitName"] == "pixel check failed");
    checkFullRun(r, false);
    CHECK(r.json.n("pixelChecks.failed") == kTotal / 2 && r.json.n("pixelChecks.firstFailFrame") == 0);
    CHECK(r.json["pixelChecks.firstFail"].rfind("frame 0 texel 0:", 0) == 0);

    // ---- exit 6: the wrong GPU, or no PCI information
    // The driver lists GPU1 first: the loader sorts GPUs by PCI address below
    // the layer (seen with loader 1.4.363), so the layer still shows 01:00.0
    // and puts the twin on 07:00.0.
    begin("pci_order_hooks");
    r = run({"pci_order_hooks", {"--afr=hooks", kLayerArgs}, {{"O2G_FAKE_ICD_PCI", "0000:07:00.0,0000:01:00.0"}}});
    CHECK(r.rc == 0 && r.json["gpu.shownPci[0]"] == "0000:01:00.0" && r.json.n("gpu.shown") == 1 &&
          r.json.n("layer.device.twinCreated") == 1 && r.json.n("layer.device.routeState") == 1);
    begin("pci_hidden");  // asking for the GPU the layer keeps for the twin
    r = run({"pci_hidden", {"--afr=hooks", kLayerArgs, "--pci=0000:07:00.0"}, {}});
    CHECK(r.rc == 6 && r.json["exitName"] == "wrong gpu" && r.json["gpu.shownPci[0]"] == "0000:01:00.0" &&
          r.json.n("gpu.shown") == 1 && r.json.n("frames.submitted") == 0 && r.json["layer"] == "null");
    begin("pci_order_off");  // without the layer both are shown and the probe takes 01:00.0
    r = run({"pci_order_off", {"--afr=off"}, {{"O2G_FAKE_ICD_PCI", "0000:07:00.0,0000:01:00.0"}}});
    CHECK(r.rc == 0 && r.json["gpu.pci"] == "0000:01:00.0");
    begin("no_pci");
    r = run({"no_pci", {"--afr=off"}, {{"O2G_FAKE_ICD_PCI", ""}}});
    CHECK(r.rc == 6 && r.json["gpu.shownPci[0]"] == "unknown" && r.json["exitReason"].find("not shown") != std::string::npos);
    begin("any_gpu");  // --pci= takes the first GPU, PCI info or not
    r = run({"any_gpu", {"--afr=off", "--pci="}, {{"O2G_FAKE_ICD_PCI", ""}}});
    CHECK(r.rc == 0 && r.json["gpu.pci"].empty());

    // ---- one GPU: --afr=hooks (S2, S3) refused before any device; pass and off run
    begin("hooks_one_gpu");
    r = run({"hooks_one_gpu", {"--afr=hooks", kLayerArgs}, {{"O2G_FAKE_ICD_GPUS", "1"}, {"O2G_FAKE_ICD_PCI", "0000:01:00.0"}}});
    CHECK(r.rc == 5 && r.json["exitName"] == "refused" && r.json["loaderLoaded"] == "true");
    CHECK(r.json["exitReason"].find("needs two GPUs") != std::string::npos &&
          r.json["exitReason"].find("the layer lists 1") != std::string::npos);
    CHECK(r.json.n("frames.submitted") == 0 && r.json["layer"] == "null");
    begin("hooks_one_gpu_no_timeline");
    r = run({"hooks_one_gpu_no_timeline", {"--afr=hooks", kLayerArgs, "--no-timeline"},
             {{"O2G_FAKE_ICD_GPUS", "1"}, {"O2G_FAKE_ICD_PCI", "0000:01:00.0"}}});
    CHECK(r.rc == 5 && r.json["exitReason"].find("needs two GPUs") != std::string::npos);
    begin("pass_one_gpu");
    r = run({"pass_one_gpu", {"--afr=pass", kLayerArgs}, {{"O2G_FAKE_ICD_GPUS", "1"}, {"O2G_FAKE_ICD_PCI", "0000:01:00.0"}}});
    CHECK(r.rc == 0 && r.json["gpu.pci"] == "0000:01:00.0" && r.json.n("frames.submitted") > 0);
    begin("off_one_gpu");
    r = run({"off_one_gpu", {"--afr=off"}, {{"O2G_FAKE_ICD_GPUS", "1"}, {"O2G_FAKE_ICD_PCI", "0000:01:00.0"}}});
    CHECK(r.rc == 0 && r.json.n("gpu.shown") == 1 && r.json.n("frames.submitted") > 0);

    // ---- exit 5: refused before the Vulkan loader is loaded
    for (const char* var : {"OPEN2GPU_AFR", "OPEN2GPU_AFR_TEST_HOOKS", "OPEN2GPU_AFR_CONTENT", "VK_ADD_IMPLICIT_LAYER_PATH"}) {
        begin(std::string("inherited_") + var);
        r = run({gCase, {"--afr=off"}, {{var, "1"}}});
        CHECK(r.rc == 5 && r.json["exitName"] == "refused" && r.json["loaderLoaded"] == "false");
        CHECK(r.json["safety.refusal"].find(var) != std::string::npos && r.json.n("frames.submitted") == 0);
    }
    begin("xcb_outside_gamescope");
    r = run({"xcb_outside_gamescope", {"--afr=off", "--surface=xcb"}, {}});
    CHECK(r.rc == 5 && r.json["safety.refusal"].find("gamescope") != std::string::npos && r.json["loaderLoaded"] == "false");
    begin("xcb_preflight");  // inside "gamescope" the guard lets it through; --preflight stops before Vulkan
    r = run({"xcb_preflight", {"--afr=off", "--surface=xcb", "--preflight"}, {{"GAMESCOPE_WAYLAND_DISPLAY", "gamescope-0"}}});
    CHECK(r.rc == 0 && r.json["safety.ok"] == "true" && r.json["loaderLoaded"] == "false" && r.csv.size() == 1);
    // a real driver (no driver list = the system's): refused unless both switches allow it
    const std::string out = "--out=" + outDir("real");
    begin("real_no_switch");
    r = run({"real", {"--surface=xcb", out}, {{"GAMESCOPE_WAYLAND_DISPLAY", "gamescope-0"}}, false});
    CHECK(r.rc == 5 && r.json["safety.fakeDriverOnly"] == "false" &&
          r.json["safety.refusal"].find("O2G_PROBE_REAL=1 is not set") != std::string::npos && r.json["loaderLoaded"] == "false");
    begin("real_no_stop_file");
    r = run({"real", {"--surface=xcb", out}, {{"GAMESCOPE_WAYLAND_DISPLAY", "gamescope-0"}, {"O2G_PROBE_REAL", "1"}}, false});
    CHECK(r.rc == 5 && r.json["safety.refusal"].find("O2G_PROBE_STOP_FILE") != std::string::npos);
    begin("real_stop_flag");
    const std::string flag = outDir("real") + "/GPU_STOP";
    std::fclose(std::fopen(flag.c_str(), "w"));
    r = run({"real", {"--surface=xcb", out},
             {{"GAMESCOPE_WAYLAND_DISPLAY", "gamescope-0"}, {"O2G_PROBE_REAL", "1"}, {"O2G_PROBE_STOP_FILE", flag}}, false});
    CHECK(r.rc == 5 && r.json["safety.refusal"].find("stop flag exists") != std::string::npos && r.json["loaderLoaded"] == "false");
    unlink(flag.c_str());
    begin("real_preflight");  // flag gone, both switches: allowed (preflight only: nothing real is touched)
    r = run({"real", {"--surface=xcb", "--preflight", out},
             {{"GAMESCOPE_WAYLAND_DISPLAY", "gamescope-0"}, {"O2G_PROBE_REAL", "1"}, {"O2G_PROBE_STOP_FILE", flag}}, false});
    CHECK(r.rc == 0 && r.json["safety.ok"] == "true" && r.json["safety.fakeDriverOnly"] == "false" &&
          r.json["loaderLoaded"] == "false");
    begin("real_headless");
    r = run({"real", {"--surface=headless", out}, {{"O2G_PROBE_REAL", "1"}, {"O2G_PROBE_STOP_FILE", flag}}, false});
    CHECK(r.rc == 5 && r.json["safety.refusal"].find("only --surface=xcb") != std::string::npos);
    begin("parent_has_layer");  // the parent (here a helper that loaded the layer) is checked
    r = run({"parent_has_layer", {"--afr=off"}, {}}, []() {
        if (!dlopen(O2G_LAYER_LIB, RTLD_NOW | RTLD_LOCAL)) _exit(125);
        pid_t inner = fork();
        if (inner > 0) {  // the helper stays the parent of the probe
            int st = 0;
            waitpid(inner, &st, 0);
            _exit(WIFEXITED(st) ? WEXITSTATUS(st) : 124);
        }
    });
    CHECK(r.rc == 5 && r.json["safety.refusal"].find("parent process has the layer") != std::string::npos);

    // ---- exit 8: SIGTERM between frames: torn down, outputs written
    begin("sigterm");
    r = run({"sigterm", {"--afr=hooks", kLayerArgs, "--ramp-s=60", "--ramp-fps=5"}, {}}, nullptr, 900);
    CHECK(r.rc == 8 && r.json["exitName"] == "stopped by signal");
    CHECK(r.json.n("frames.presented") >= 1 && r.json.n("frames.presented") <= 8);  // 5 fps ramp, TERM at 0.9 s
    CHECK(r.csv.size() == size_t(r.json.n("frames.presented")) + 1);
    CHECK(r.json.n("layerAfter.counters.liveDevices") == 0);

    // ---- exit 2 and 7
    begin("bad_args");
    r = run({"bad_args", {"--frames=x"}, {}});
    CHECK(r.rc == 2);
    begin("out_fails");
    r = run({"out_fails", {"--afr=off", "--out=/nonexistent/o2g"}, {}});
    CHECK(r.rc == 7 && r.out.find("OUTPUT NOT WRITTEN") != std::string::npos);
}

}  // namespace

int main() {
    std::string problem = sandboxProblem();
    if (!problem.empty()) {
        std::fprintf(stderr, "not in the GPU-free sandbox (%s): refusing; run through run_loader_test.sh\n",
                     problem.c_str());
        return 77;
    }
    testCases();
    testContent();
    std::printf("layer_probe_test: %d checks, %d failed\n", gChecks, gFailed);
    return gFailed ? 1 : 0;
}
