// Open2GPU layer probe: tests of the parts without Vulkan (probe_logic.h).
// SPDX-License-Identifier: MIT
#include "probe_logic.h"

#include <algorithm>
#include <cstdio>
#include <iterator>
#include <map>
#include <set>

using namespace o2g::probe;

namespace {
int gChecks = 0, gFailed = 0;
const char* gTest = "";
#define CHECK(cond)                                                                            \
    do {                                                                                       \
        ++gChecks;                                                                             \
        if (!(cond)) {                                                                         \
            ++gFailed;                                                                         \
            std::fprintf(stderr, "FAIL [%s] %s:%d: %s\n", gTest, __FILE__, __LINE__, #cond);   \
        }                                                                                      \
    } while (0)

bool parse(std::vector<std::string> v, Args& a, std::string* why = nullptr) {
    std::vector<char*> argv{const_cast<char*>("probe")};
    for (auto& s : v) argv.push_back(s.data());
    std::string err;
    a = Args{};
    bool ok = parseArgs(int(argv.size()), argv.data(), a, err);
    if (why) *why = err;
    return ok;
}

// GCC 16 at -O2 warns -Wfree-nonheap-object ("operator delete called on pointer with nonzero offset")
// inside libstdc++'s vector destructor for the brace-list temporaries below. The code is correct: an
// ASan+UBSan build at the same -O2 runs these checks with no report. A compiler false positive, silenced
// for this block only (clang does not have this warning, hence the GCC guard).
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wfree-nonheap-object"
#endif
void testArgs() {
    gTest = "args";
    Args a;
    CHECK(parse({}, a) && a.frames == 600 && a.afr == "off" && a.surface == "xcb" && a.pci == "0000:01:00.0" &&
          a.timeline && a.checkEvery == 30 && a.width == 1280 && a.height == 720 && !a.preflight && !a.content &&
          a.scene == "clear" && !a.checkAll && a.uploadEvery == 6);
    CHECK(parse({"--afr=hooks", "--layer-dir=/x", "--no-timeline", "--frames=12", "--ramp-s=0.5", "--ramp-fps=20",
                 "--surface=headless", "--width=640", "--height=360", "--pci=0000:07:00.0", "--check-every=1",
                 "--out=/tmp/o", "--preflight"},
                a));
    CHECK(a.afr == "hooks" && a.layerDir == "/x" && !a.timeline && a.frames == 12 && a.rampS == 0.5 &&
          a.rampFps == 20 && a.surface == "headless" && a.width == 640 && a.height == 360 && a.pci == "0000:07:00.0" &&
          a.checkEvery == 1 && a.out == "/tmp/o" && a.preflight);
    CHECK(parse({"--pci="}, a) && a.pci.empty());  // any GPU
    CHECK(parse({"--afr=hooks", "--layer-dir=/x", "--content", "--scene=copy", "--check-all"}, a) && a.content &&
          a.scene == "copy" && a.checkAll);
    CHECK(parse({"--scene=copy"}, a) && a.scene == "copy" && !a.content);  // a copy scene without the layer
    CHECK(parse({"--lookup=vkCmdDraw"}, a) && a.lookup == "vkCmdDraw");
    for (const char* sc : {"upload", "staged", "split", "buffer", "buffer-readback"})
        CHECK(parse({std::string("--scene=") + sc, "--upload-every=5"}, a) && a.scene == sc && a.uploadEvery == 5);
    std::string why;
    // each of these is refused
    for (std::vector<std::string> bad : std::vector<std::vector<std::string>>{
             {"--frames=-1"}, {"--frames=x"}, {"--frames="}, {"--frames"}, {"--frames=1000001"},
             {"--ramp-s=-1"}, {"--ramp-s=61"}, {"--ramp-s=nan"}, {"--ramp-s=inf"}, {"--ramp-fps=0"},
             {"--afr=on"}, {"--afr=pass"},  // pass without a layer folder
             {"--layer-dir=/x"},            // a layer folder with the layer off
             {"--afr=hooks", "--layer-dir="}, {"--surface=wayland"}, {"--width=8"}, {"--height=99999"},
             {"--pci=01:00.0"}, {"--pci=0000:01:00.8"}, {"--pci=0000:0G:00.0"}, {"--pci=0000:01:00.0x"},
             {"--no-timeline=1"}, {"--preflight=yes"}, {"--out="}, {"frames=3"}, {"--unknown"},
             {"--content"},                                   // content without the layer
             {"--afr=pass", "--layer-dir=/x", "--content"},  // content needs the test hooks
             {"--content=1", "--afr=hooks", "--layer-dir=/x"}, {"--scene=draw"}, {"--scene="}, {"--check-all=1"},
             {"--lookup="}, {"--lookup=CmdDraw"}, {"--lookup"}, {"--upload-every=0"}, {"--upload-every=x"},
             {"--upload-every"}, {"--scene=Upload"}, {"--scene=buffers"}, {"--scene=buffer-"}}) {
        bool ok = parse(bad, a, &why);
        CHECK(!ok && !why.empty());
        if (ok) std::fprintf(stderr, "  accepted: %s\n", bad[0].c_str());
    }
    CHECK(validPci("0000:01:00.0") && validPci("abcd:ff:1f.7") && !validPci("0000:01:00.0 ") && !validPci("ABCD:01:00.0"));
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

// A fake world for decide(): environment, files, the parent's maps.
struct World {
    std::map<std::string, std::string> env, files;
    std::set<std::string> exists;
    std::string parentMaps;
    bool mapsRead = true;
    Safety decide(const Args& a) const {
        return o2g::probe::decide(
            a,
            [this](const char* n) -> const char* {
                auto it = env.find(n);
                return it == env.end() ? nullptr : it->second.c_str();
            },
            [this](const std::string& p) { return exists.count(p) > 0; },
            [this](const std::string& p, std::string& out) {
                auto it = files.find(p);
                if (it == files.end()) return false;
                out = it->second;
                return true;
            },
            parentMaps, mapsRead);
    }
};
const char* kFakeManifest = R"({ "file_format_version": "1.0.1", "ICD": { "library_path": "/b/layer/libo2g_fake_icd.so", "api_version": "1.3.0" } })";
const char* kRealManifest = R"({"file_format_version":"1.0.1","ICD":{"library_path":"libGLX_nvidia.so.0","api_version":"1.4.0"}})";

World fakeWorld() {
    World w;
    w.env["VK_DRIVER_FILES"] = "/b/fake.json";
    w.files["/b/fake.json"] = kFakeManifest;
    w.parentMaps = "7f00-7f01 r-xp 0 0:0 0 /usr/lib/libc.so.6\n";
    return w;
}

void testSafety() {
    gTest = "safety";
    Args head;
    head.surface = "headless";
    Args xcb;  // the default surface
    // the fake driver, headless: ok, nothing else needed
    World w = fakeWorld();
    Safety s = w.decide(head);
    CHECK(s.ok && s.fake && s.refusal.empty());
    // VK_ICD_FILENAMES (older name) and a list of fake manifests
    w = fakeWorld();
    w.env.erase("VK_DRIVER_FILES");
    w.env["VK_ICD_FILENAMES"] = "/b/fake.json:/b/fake.json";
    CHECK(w.decide(head).ok && w.decide(head).fake);
    // the layer's variables inherited: refused, whatever the driver (the content switch is one of them)
    CHECK(std::count_if(std::begin(kOwnVars), std::end(kOwnVars),
                        [](const char* v) { return std::string(v) == "OPEN2GPU_AFR_CONTENT"; }) == 1);
    for (const char* v : kOwnVars) {
        w = fakeWorld();
        w.env[v] = "1";
        s = w.decide(head);
        CHECK(!s.ok && s.refusal.find(v) != std::string::npos);
        w.env[v] = "";  // even empty: it was set on the parent
        CHECK(!w.decide(head).ok);
    }
    // the parent has the layer mapped: refused; unreadable maps: a note
    w = fakeWorld();
    w.parentMaps += "7f02-7f03 r-xp 0 0:0 0 /b/manifest/libVkLayer_open2gpu_afr.so\n";
    s = w.decide(head);
    CHECK(!s.ok && s.refusal.find("parent") != std::string::npos);
    w.mapsRead = false;
    s = w.decide(head);
    CHECK(s.ok && !s.notes.empty() && s.notes[0].find("not readable") != std::string::npos);
    // xcb only inside gamescope, on the fake driver too
    w = fakeWorld();
    s = w.decide(xcb);
    CHECK(!s.ok && s.refusal.find("gamescope") != std::string::npos);
    w.env["GAMESCOPE_WAYLAND_DISPLAY"] = "";
    CHECK(!w.decide(xcb).ok);
    w.env["GAMESCOPE_WAYLAND_DISPLAY"] = "gamescope-0";
    CHECK(w.decide(xcb).ok);
    // anything but only-the-fake-driver counts as real, and real is refused without the switches
    std::vector<World> real;
    World r0;  // no driver list: the system's drivers
    real.push_back(r0);
    World r1 = fakeWorld();  // an added list
    r1.env["VK_ADD_DRIVER_FILES"] = "/usr/share/vulkan/icd.d/nvidia_icd.json";
    real.push_back(r1);
    World r2 = fakeWorld();  // a real manifest in the list
    r2.env["VK_DRIVER_FILES"] = "/b/fake.json:/r/nvidia.json";
    r2.files["/r/nvidia.json"] = kRealManifest;
    real.push_back(r2);
    World r3 = fakeWorld();  // a folder or unreadable file
    r3.env["VK_DRIVER_FILES"] = "/usr/share/vulkan/icd.d";
    real.push_back(r3);
    World r4 = fakeWorld();  // a manifest without a library
    r4.files["/b/fake.json"] = "{}";
    real.push_back(r4);
    World r5 = fakeWorld();  // a library whose folder, not file, has the name
    r5.files["/b/fake.json"] = R"({"ICD":{"library_path":"/o2g_fake_icd/libvulkan_lvp.so"}})";
    real.push_back(r5);
    World r6 = fakeWorld();  // an empty list
    r6.env["VK_DRIVER_FILES"] = "::";
    real.push_back(r6);
    for (World& rw : real) {
        rw.env["GAMESCOPE_WAYLAND_DISPLAY"] = "gamescope-0";
        s = rw.decide(xcb);
        CHECK(!s.ok && !s.fake && s.refusal.find("O2G_PROBE_REAL") != std::string::npos);
        // O2G_PROBE_REAL=1 alone is not enough: the stop flag must be named
        rw.env["O2G_PROBE_REAL"] = "1";
        s = rw.decide(xcb);
        CHECK(!s.ok && s.refusal.find("O2G_PROBE_STOP_FILE") != std::string::npos);
        rw.env["O2G_PROBE_STOP_FILE"] = "/t/GPU_STOP";
        rw.exists.insert("/t/GPU_STOP");
        s = rw.decide(xcb);
        CHECK(!s.ok && s.refusal.find("stop flag exists") != std::string::npos);
        rw.exists.clear();
        s = rw.decide(xcb);
        CHECK(s.ok && !s.fake);
        CHECK(!rw.decide(head).ok);  // a real driver: only xcb in gamescope
        rw.env["O2G_PROBE_REAL"] = "true";  // exactly 1
        CHECK(!rw.decide(xcb).ok);
    }
    CHECK(manifestLibrary(kFakeManifest) == "/b/layer/libo2g_fake_icd.so" && manifestLibrary("{}").empty());
    // --afr=hooks: two GPUs below the layer, from its instance record
    CHECK(hooksGpuRefusal(true, 1, 2).empty());
    CHECK(hooksGpuRefusal(true, 3, 4).empty());
    CHECK(hooksGpuRefusal(true, 1, 1).find("needs two GPUs") != std::string::npos);
    CHECK(hooksGpuRefusal(true, 1, 1).find("the layer lists 1") != std::string::npos);
    CHECK(hooksGpuRefusal(true, 1, 0).find("the layer lists 0") != std::string::npos);
    CHECK(hooksGpuRefusal(true, 0, 2).find("hook was not called") != std::string::npos);  // no record: not two
    CHECK(hooksGpuRefusal(false, 1, 2).find("gave none") != std::string::npos);
}

void testFrames() {
    gTest = "frames";
    Args a;
    Schedule s = schedule(a);
    CHECK(s.rampFrames == 20 && s.mainFrames == 600 && s.total() == 640);
    CHECK(s.phase(0) == 0 && s.phase(19) == 0 && s.phase(20) == 1 && s.phase(619) == 1 && s.phase(620) == 2 &&
          s.phase(639) == 2);
    a.rampS = 0;
    CHECK(schedule(a).total() == 600 && schedule(a).phase(0) == 1);
    // colours: neighbours differ, a wrapped low byte differs, alpha opaque
    std::set<uint32_t> seen;
    for (uint64_t f = 0; f < 70000; ++f) {
        Rgba8 c = colourOf(f);
        seen.insert(uint32_t(c.r) | uint32_t(c.g) << 8 | uint32_t(c.b) << 16);
        CHECK(c.a == 0xff);
    }
    CHECK(seen.size() == 65536);  // r and g are the frame's low 16 bits
    Rgba8 c = colourOf(258);
    uint8_t px[4];
    pixelBytes(c, true, px);
    CHECK(px[0] == c.b && px[1] == c.g && px[2] == c.r && px[3] == 0xff && c.r == 2 && c.g == 1);
    pixelBytes(c, false, px);
    CHECK(px[0] == c.r && px[2] == c.b);
    // even frames only, every n-th even frame
    CHECK(checkFrame(0, 30) && !checkFrame(30, 30) && checkFrame(60, 30) && !checkFrame(61, 1) && checkFrame(2, 1));
    CHECK(!checkFrame(0, 0));
    // --check-all: every n-th frame of either parity
    CHECK(checkFrame(1, 1, true) && checkFrame(0, 1, true) && checkFrame(3, 3, true) && !checkFrame(4, 3, true) &&
          !checkFrame(1, 0, true));
    // the colour a frame shows: its own, or the asset's last update
    CHECK(shownFrame("clear", 7, 6) == 7 && shownFrame("copy", 7, 6) == 7 && shownFrame("split", 13, 6) == 13);
    CHECK(shownFrame("upload", 0, 6) == 0 && shownFrame("upload", 5, 6) == 0 && shownFrame("upload", 6, 6) == 6 &&
          shownFrame("staged", 13, 6) == 12 && shownFrame("staged", 14, 5) == 10 && shownFrame("upload", 9, 1) == 9);
    CHECK(hasAsset("upload") && hasAsset("staged") && !hasAsset("copy") && !hasAsset("split") && !hasAsset("buffer"));
    CHECK(shownFrame("buffer", 13, 6) == 12 && shownFrame("buffer-readback", 9, 5) == 5 && shownFrame("buffer", 0, 6) == 0);
    CHECK(isBufferScene("buffer") && isBufferScene("buffer-readback") && !isBufferScene("staged") &&
          !isBufferScene("upload") && !isBufferScene("clear"));
}

void testOutputs() {
    gTest = "outputs";
    CHECK(jsonEscape("a\"b\\c\nd\te\x01") == "\"a\\\"b\\\\c\\nd\\te\\u0001\"");
    JsonObj o;
    o.str("s", "x").num("n", -3).real("r", 0.5).flag("f", true).raw("l", jsonList({"a", "b"}));
    CHECK(o.done() == "{\"s\":\"x\",\"n\":-3,\"r\":0.5,\"f\":true,\"l\":[\"a\",\"b\"]}");
    JsonObj inf;
    inf.real("r", 1.0 / 0.0);
    CHECK(inf.done() == "{\"r\":null}");
    FrameRow r;
    r.frame = 7;
    r.phase = 2;
    r.acquireNs = 10;
    r.presentNs = 20;
    r.presentResult = 1000001003;
    r.checked = true;
    CHECK(csvRow(r) == "7,ramp-down,1,10,20,1000001003,1,0\n");
    CHECK(std::string(kCsvHeader) == "frame,phase,afr_gpu,acquire_ns,present_ns,present_result,checked,check_ok\n");
    for (int c = 0; c <= 8; ++c) CHECK(std::string(exitName(c)) != "?");
    CHECK(std::string(exitName(9)) == "?");
}
}  // namespace

int main() {
    testArgs();
    testSafety();
    testFrames();
    testOutputs();
    std::printf("probe_logic_test: %d checks, %d failed\n", gChecks, gFailed);
    return gFailed ? 1 : 0;
}
