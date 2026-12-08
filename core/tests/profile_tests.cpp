// Open2GPU core: per-title profile tests (CPU only). SPDX-License-Identifier: MIT
//
// The shared case files (core/profile/cases, also read by the app's importer), SHA-256
// known answers, round trips, the step F log reader on lines copied from a real
// O2G_DETECT=1 run, the entry builder's decisions and refusals, the SIMULATED check on
// run folders, the size cap, and random byte mutations and truncations of a valid file
// (never a crash; an accepted file always round-trips and passes the entry rules).
//
// Usage: o2g_profile_tests CASES_DIR
#include "profile/title_profile.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using namespace o2g::core::profile;
namespace fs = std::filesystem;

static int g_fail = 0, g_checks = 0;
#define CHECK(c)                                                          \
    do {                                                                  \
        ++g_checks;                                                       \
        if (!(c)) {                                                       \
            ++g_fail;                                                     \
            std::printf("FAIL %s:%d  %s\n", __func__, __LINE__, #c);     \
        }                                                                 \
    } while (0)

static std::string readFile(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}
static void writeFile(const fs::path& p, const std::string& s) {
    fs::create_directories(p.parent_path());
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << s;
}
static std::string errPath(const std::string& e) { return e.substr(0, e.find(": ")); }

// Copied from a real O2G_DETECT=1 run of d3d11smoke --history (tools/d3d11smoke/test_stepf_report.py).
static const char* kHistoryLog =
    "info:  O2G: step F detection on (O2G_DETECT=1): logging reads of data only the other GPU has\n"
    "warn:  O2G: step F: GPU0 reads texture2d 1280x720 x1 format 28 mips 1 samples 1, bind 0x8 (3840 KiB) via PS SRV "
    "in frame 2; last written on GPU1 in frame 1: AFR reads stale data here\n"
    "info:  O2G: step F detection summary: 1 resources read on a GPU without their current contents; 118 of 120 frames "
    "had such reads; per frame avg 0.983333 reads (max 1), 3.6875 MiB\n";
static const char* kPlainLog =
    "info:  O2G: step F detection on (O2G_DETECT=1): logging reads of data only the other GPU has\n"
    "info:  O2G: step F detection summary: 0 resources read on a GPU without their current contents; 0 of 120 frames "
    "had such reads; per frame avg 0 reads (max 0), 0 MiB\n";
static const char* kBufferLine =
    "warn:  O2G: step F: GPU1 reads buffer 65536 bytes, bind 0x80, misc 0x20 (64 KiB) via CS UAV in frame 7; last "
    "written on GPU0 in frame 4: AFR reads stale data here\n";

static void testSha() {
    CHECK(sha256Hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(sha256Hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(sha256Hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
          "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    CHECK(sha256Hex(std::string(1000000, 'a')) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

static std::string g_base;  // ok-base.json

static void testCases(const fs::path& dir) {
    std::ifstream f(dir / "expected.tsv");
    std::string line;
    int ok = 0, rejected = 0;
    while (std::getline(f, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ls(line);
        std::string file, want, path;
        std::getline(ls, file, '\t');
        std::getline(ls, want, '\t');
        std::getline(ls, path, '\t');
        LoadResult r = load((dir / file).u8string());
        if (want == "ok") {
            ++ok;
            if (!r.ok) std::printf("  %s: %s\n", file.c_str(), r.error.c_str());
            CHECK(r.ok);
            // canonical form is stable and loads to the same thing
            std::string s1 = serialize(r.profiles);
            LoadResult r2 = parse(s1);
            CHECK(r2.ok);
            CHECK(serialize(r2.profiles) == s1);
            CHECK(r2.profiles.titles.size() == r.profiles.titles.size());
        } else {
            ++rejected;
            bool prefix = !path.empty() && path.back() == '*';
            std::string want_path = prefix ? path.substr(0, path.size() - 1) : path;
            std::string got = errPath(r.error);
            bool match = prefix ? got.rfind(want_path, 0) == 0 : got == want_path;
            if (r.ok || !match) std::printf("  %s: want reject at %s, got %s\n", file.c_str(), path.c_str(), r.ok ? "accepted" : r.error.c_str());
            CHECK(!r.ok);
            CHECK(match);
            CHECK(r.profiles.titles.empty());  // nothing from a rejected file
        }
    }
    std::printf("case files: %d ok, %d reject\n", ok, rejected);
    CHECK(ok >= 8 && rejected >= 50);
    g_base = readFile(dir / "ok-base.json");
    CHECK(!g_base.empty());
}

static void testLoaderDetails() {
    LoadResult r = parse(g_base);
    CHECK(r.ok);
    CHECK(r.profiles.titles.size() == 3);
    const Title& a = r.profiles.titles[0];
    CHECK(a.id == "example-allowed" && a.afr == Afr::Allowed && a.api == Api::D3D11);
    CHECK(a.copyBudgetMib && *a.copyBudgetMib == 16);
    CHECK(a.rule(ResClass::Texture) == Action::Copy);
    CHECK(a.rule(ResClass::RenderTarget) == Action::Recompute);
    CHECK(a.rule(ResClass::UavBuffer) == Action::Copy);  // missing = copy (strict default)
    CHECK(a.evidence && a.evidence->frames == 1200 && a.evidence->classesSeen.size() == 1);
    CHECK(!a.evidence->unclearedFirstReads && !a.evidence->mirroredWriteMib);
    // decisions
    CHECK(decide(r.profiles, "ExampleA.exe", Api::D3D11).afr);
    CHECK(decide(r.profiles, "EXAMPLEA.EXE", Api::D3D11).afr);   // case-insensitive
    CHECK(!decide(r.profiles, "ExampleA.exe", Api::D3D12).afr);  // other API: no entry
    CHECK(!decide(r.profiles, "ExampleB.exe", Api::D3D12).afr);  // refused
    CHECK(decide(r.profiles, "ExampleB.exe", Api::D3D12).why.find("refused") == 0);
    CHECK(!decide(r.profiles, "ExampleC.exe", Api::Vulkan).afr);  // untested
    CHECK(!decide(r.profiles, "Other.exe", Api::D3D11).afr);
    CHECK(decide(r.profiles, "Other.exe", Api::D3D11).title == nullptr);
    // size cap: refused before reading, from text and from a file
    std::string big = g_base;
    big.insert(big.size() - 2, std::string(kMaxFileBytes, ' '));
    CHECK(!parse(big).ok);
    fs::path tmp = fs::temp_directory_path() / ("o2g-profile-test-" + std::to_string(std::random_device{}()));
    writeFile(tmp / "big.json", big);
    LoadResult rb = load((tmp / "big.json").u8string());
    CHECK(!rb.ok && rb.error.find("larger than") != std::string::npos);
    CHECK(!load(tmp.u8string()).ok);                        // a folder
    CHECK(!load((tmp / "missing.json").u8string()).ok);     // missing
    writeFile(tmp / "base.json", g_base);
    CHECK(load((tmp / "base.json").u8string()).ok);
    fs::remove_all(tmp);
    // nesting is limited before it can exhaust the stack
    LoadResult deep = parse(std::string(100000, '['));
    CHECK(!deep.ok && deep.error.find("nested too deep") != std::string::npos);
    std::string deepNotes = g_base;
    deepNotes.replace(deepNotes.find("\"notes\": \"example data\""), 23, "\"notes\": [[[[[[[[[]]]]]]]]]");
    LoadResult dn = parse(deepNotes);
    CHECK(!dn.ok && dn.error.find("nested too deep") != std::string::npos);
    // escapes that would make broken UTF-8 are refused where they are read
    std::string low = g_base;
    low.replace(low.find("Example title A"), 15, "Example \\udc00 A");
    LoadResult rl = parse(low);
    CHECK(!rl.ok && rl.error.find("lone low surrogate") != std::string::npos);
    // the counters round-trip
    Title t = a;
    t.evidence->unclearedFirstReads = 3;
    t.evidence->mirroredWriteMib = std::array<double, kWriteClasses>{0.5, 1.25, 0, 0.125};
    Profiles p;
    p.titles.push_back(t);
    LoadResult rc = parse(serialize(p));
    CHECK(rc.ok);
    CHECK(rc.ok && rc.profiles.titles[0].evidence->unclearedFirstReads == 3u);
    CHECK(rc.ok && (*rc.profiles.titles[0].evidence->mirroredWriteMib)[1] == 1.25);
    // a simulated entry is never written by the serializer's caller unnoticed: parse rejects it
    t.evidence->simulated = true;
    Profiles ps;
    ps.titles.push_back(t);
    LoadResult rs = parse(serialize(ps));
    CHECK(!rs.ok && rs.error.find("SIMULATED") != std::string::npos);
    CHECK(validate(t).find("SIMULATED") != std::string::npos);
}

static void testDetection() {
    Detection d = parseDetectionLog(kHistoryLog);
    CHECK(d.on && d.summaries == 1 && d.brokenSummaries == 0);
    CHECK(d.resources == 1 && d.framesWith == 118 && d.frames == 120 && d.maxReads == 1);
    CHECK(d.mibPerFrame == 3.6875);
    CHECK(d.crosses.size() == 1);
    const Cross& c = d.crosses[0];
    CHECK(c.gpu == 0 && c.writer == 1 && c.frame == 2 && c.writtenFrame == 1 && c.kib == 3840);
    CHECK(c.kind == "texture2d" && c.hasBind && c.bind == 0x8 && c.via == "PS SRV");
    CHECK(classify(c) == ResClass::Texture);
    Detection b = parseDetectionLog(kBufferLine);
    CHECK(b.crosses.size() == 1 && b.crosses[0].kind == "buffer" && b.crosses[0].bind == 0x80);
    CHECK(classify(b.crosses[0]) == ResClass::UavBuffer);
    CHECK(b.crosses[0].frame == 7 && b.crosses[0].writtenFrame == 4 && b.crosses[0].gpu == 1);
    // classification by bind flags
    Cross x;
    x.kind = "texture2d"; x.hasBind = true;
    x.bind = 0x28; CHECK(classify(x) == ResClass::RenderTarget);
    x.bind = 0x48; CHECK(classify(x) == ResClass::DepthStencil);
    x.bind = 0x88; CHECK(classify(x) == ResClass::UavTexture);
    x.bind = 0xA8; CHECK(classify(x) == ResClass::RenderTarget);
    x.kind = "buffer";
    x.bind = 0x10; CHECK(classify(x) == ResClass::StreamOut);
    x.bind = 0x90; CHECK(classify(x) == ResClass::StreamOut);
    x.bind = 0x80; CHECK(classify(x) == ResClass::UavBuffer);
    x.bind = 0x4; CHECK(classify(x) == ResClass::Buffer);
    x.hasBind = false; CHECK(classify(x) == ResClass::Other);
    x.kind = "resource"; x.hasBind = true; CHECK(classify(x) == ResClass::Other);
    // CRLF and other log prefixes
    std::string crlf = kHistoryLog;
    for (size_t p = 0; (p = crlf.find('\n', p)) != std::string::npos; p += 2) crlf.insert(p, "\r");
    Detection dc = parseDetectionLog(crlf);
    CHECK(dc.summaries == 1 && dc.crosses.size() == 1 && dc.crosses[0].via == "PS SRV");
    // a broken summary
    Detection bs = parseDetectionLog("info:  O2G: step F detection summary: x resources\n");
    CHECK(bs.summaries == 0 && bs.brokenSummaries == 1);
    // the later counters
    Detection k = parseDetectionLog(std::string(kPlainLog) +
                                    "info:  O2G: step F clear check: 4 render targets/UAVs first read without a prior clear\n"
                                    "info:  O2G: mirrored writes per frame: constant 0.5 MiB, vertex-index 1.25 MiB, "
                                    "texture 0 MiB, persistent 0.125 MiB\n");
    CHECK(k.clearLines == 1 && k.unclearedFirstReads == 4);
    CHECK(k.mirroredLines == 1 && k.mirroredWriteMib[0] == 0.5 && k.mirroredWriteMib[3] == 0.125);
    Detection kb = parseDetectionLog("O2G: mirrored writes per frame: constant 0.5 MiB, texture 1 MiB\n");
    CHECK(kb.brokenCounterLines == 1);
    // the work and first-cross-position lines (the fork's formats, docs/logical-owner-mode.md): report only
    Detection w = parseDetectionLog(std::string(kPlainLog) +
                                    "info:  O2G: step F work per frame: draws 812.500 (indirect 12.000), dispatches "
                                    "40.250 (indirect 3.000); 600 frames\n"
                                    "info:  O2G: step F first cross position: 598 frames, min 0.000, median 0.125, p90 0.900\n");
    CHECK(w.workLines == 1 && w.draws == 812.5 && w.drawsIndirect == 12.0 && w.dispatches == 40.25 &&
          w.dispatchesIndirect == 3.0 && w.workFrames == 600u && w.brokenCounterLines == 0);
    CHECK(w.crossPosLines == 1 && w.crossPosFrames == 598u && w.crossPosMin == 0.0 && w.crossPosMedian == 0.125 &&
          w.crossPosP90 == 0.9);
    Detection wn = parseDetectionLog("O2G: step F first cross position: 0 frames, none\n");
    CHECK(wn.crossPosLines == 1 && wn.crossPosFrames == 0u && wn.brokenCounterLines == 0);
    for (const char* bad : {
             "O2G: step F work per frame: draws 5 (indirect 6), dispatches 1 (indirect 0); 10 frames",   // indirect > all
             "O2G: step F work per frame: draws 5 (indirect 1), dispatches 1 (indirect 2); 10 frames",
             "O2G: step F work per frame: draws -5 (indirect 0), dispatches 1 (indirect 0); 10 frames",
             "O2G: step F work per frame: draws 5 (indirect 1), dispatches 1; 10 frames",
             "O2G: step F work per frame: draws 5 (indirect 1), dispatches 1 (indirect 0); 10 frames x",
             "O2G: step F work per frame: draws nan (indirect 0), dispatches 1 (indirect 0); 10 frames",
             "O2G: step F first cross position: 0 frames, min 0.000, median 0.100, p90 0.200",  // 0 frames: none
             "O2G: step F first cross position: 5 frames, none",
             "O2G: step F first cross position: 5 frames, min 0.300, median 0.200, p90 0.900",   // not ordered
             "O2G: step F first cross position: 5 frames, min 0.100, median 0.200, p90 1.500",   // past the end
             "O2G: step F first cross position: 5 frames, min 0.100, median 0.200",
         }) {
        Detection b = parseDetectionLog(std::string(bad) + "\n");
        if (b.brokenCounterLines != 1) std::printf("  not refused: %s\n", bad);
        CHECK(b.brokenCounterLines == 1 && b.workLines == 0 && b.crossPosLines == 0);
    }
}

static BuildInput input(std::optional<double> budget) {
    BuildInput in;
    in.id = "smoke-history";
    in.name = "d3d11smoke history";
    in.exe = "d3d11smoke.exe";
    in.api = Api::D3D11;
    in.budgetMib = budget;
    in.runRef = "p2/smoke-history";
    in.logSha256 = sha256Hex(kHistoryLog);
    in.tested = "2026-12-05";
    return in;
}

static void testBuild() {
    Detection hist = parseDetectionLog(kHistoryLog);
    BuildResult r = buildTitle(input(4.0), hist);
    CHECK(r.ok);
    const Title& t = r.title;
    CHECK(t.afr == Afr::Allowed && t.reason.empty());
    CHECK(t.evidence && t.evidence->maxCopyMib == 3.751);  // (3840 + 1) KiB, rounded up to 0.001 MiB
    CHECK(t.evidence->classesSeen.size() == 1 && t.evidence->classesSeen[0] == ResClass::Texture);
    CHECK(t.rule(ResClass::Texture) == Action::Copy);
    CHECK(t.rule(ResClass::RenderTarget) == Action::Recompute);
    CHECK(!t.evidence->unclearedFirstReads && !t.evidence->mirroredWriteMib);
    CHECK(validate(t).empty());
    // over the budget: refused, with the numbers in the reason
    BuildResult over = buildTitle(input(3.0), hist);
    CHECK(over.ok && over.title.afr == Afr::Refused);
    CHECK(over.title.reason.find("3.751 MiB") != std::string::npos);
    BuildResult none = buildTitle(input(std::nullopt), hist);  // no budget = 0
    CHECK(none.ok && none.title.afr == Afr::Refused);
    BuildResult between = buildTitle(input(3.7), hist);  // above the average (3.6875), below the worst case
    CHECK(between.ok && between.title.afr == Afr::Refused);
    BuildResult exact = buildTitle(input(3.751), hist);
    CHECK(exact.ok && exact.title.afr == Afr::Allowed);
    // nothing crosses: allowed with no budget
    BuildResult plain = buildTitle(input(std::nullopt), parseDetectionLog(kPlainLog));
    CHECK(plain.ok && plain.title.afr == Afr::Allowed && plain.title.evidence->resources == 0);
    CHECK(plain.ok && plain.title.rule(ResClass::Texture) == Action::Recompute);
    // the entry round-trips through a file
    Profiles p;
    p.titles = {r.title, over.title, plain.title};
    p.titles[1].id = "smoke-history-small";
    p.titles[1].exe = "d3d11smoke-small.exe";
    p.titles[2].id = "smoke-plain";
    p.titles[2].exe = "d3d11smoke-plain.exe";
    LoadResult lr = parse(serialize(p));
    if (!lr.ok) std::printf("  %s\n", lr.error.c_str());
    CHECK(lr.ok && lr.profiles.titles.size() == 3);
    CHECK(lr.ok && serialize(lr.profiles) == serialize(p));
    // counters are carried into the evidence
    Detection k = parseDetectionLog(std::string(kHistoryLog) +
                                    "O2G: step F clear check: 2 render targets/UAVs first read without a prior clear\n");
    BuildResult rk = buildTitle(input(4.0), k);
    CHECK(rk.ok && rk.title.evidence->unclearedFirstReads == 2u);
    // the work and first-cross lines never change an entry; a broken or second one refuses it (fail closed)
    const std::string workLine = "O2G: step F work per frame: draws 100.000 (indirect 2.000), dispatches 4.000 (indirect 0.000); 600 frames\n";
    const std::string posLine = "O2G: step F first cross position: 590 frames, min 0.000, median 0.050, p90 0.100\n";
    BuildResult rw = buildTitle(input(4.0), parseDetectionLog(std::string(kHistoryLog) + workLine + posLine));
    CHECK(rw.ok && serialize(Profiles{{rw.title}}) == serialize(Profiles{{r.title}}));
    BuildResult rw2 = buildTitle(input(4.0), parseDetectionLog(std::string(kHistoryLog) + workLine + workLine));
    CHECK(!rw2.ok && rw2.error.find("more than one") == 0);
    BuildResult rp2 = buildTitle(input(4.0), parseDetectionLog(std::string(kHistoryLog) + posLine + posLine));
    CHECK(!rp2.ok && rp2.error.find("more than one") == 0);
    BuildResult rwb = buildTitle(input(4.0), parseDetectionLog(std::string(kHistoryLog) +
                                 "O2G: step F work per frame: draws 1 (indirect 2), dispatches 0 (indirect 0); 9 frames\n"));
    CHECK(!rwb.ok && rwb.error.find("could not be read") != std::string::npos);
    // refusals
    BuildInput sim = input(4.0);
    sim.simulated = true;
    BuildResult rs = buildTitle(sim, hist);
    CHECK(!rs.ok && rs.error.find("SIMULATED") != std::string::npos);
    // logical owners on one GPU (O2G_AFR=logical): diagnosis only, never an entry, whatever the numbers
    CHECK(!hist.logical && !parseDetectionLog(kPlainLog).logical);
    const std::string onLine = "info:  O2G: step F detection on (O2G_DETECT=1)";
    std::string logicalOn = kHistoryLog;
    CHECK(logicalOn.find(onLine) != std::string::npos);
    logicalOn.replace(logicalOn.find(onLine), onLine.size(),
                      "info:  O2G: step F detection on (O2G_DETECT=1, logical owners: one GPU, no second device)");
    Detection lo = parseDetectionLog(logicalOn);
    CHECK(lo.logical && lo.on && lo.summaries == 1);
    BuildResult rl = buildTitle(input(4.0), lo);
    CHECK(!rl.ok && rl.error.find("logical owners on one GPU") == 0);
    Detection lm = parseDetectionLog(std::string(kPlainLog) + "info:  O2G: step F owners: logical\n");
    CHECK(lm.logical && !buildTitle(input(std::nullopt), lm).ok);  // nothing crossed: still no entry
    Detection mixed = parseDetectionLog(std::string(kHistoryLog) + "O2G: step F owners: logical\n");
    CHECK(mixed.logical && !buildTitle(input(4.0), mixed).ok);
    CHECK(!buildTitle(input(4.0), parseDetectionLog("info: DXVK: v2\n")).ok);
    CHECK(buildTitle(input(4.0), parseDetectionLog("info: DXVK: v2\n")).error.find("no step F output") == 0);
    std::string cut = std::string(kHistoryLog).substr(0, std::string(kHistoryLog).find("info:  O2G: step F detection summary"));
    CHECK(buildTitle(input(4.0), parseDetectionLog(cut)).error.find("no summary") != std::string::npos);
    CHECK(buildTitle(input(4.0), parseDetectionLog(std::string(kHistoryLog) + kHistoryLog)).error.find("summary lines") != std::string::npos);
    std::string few = kPlainLog;
    few.replace(few.find("0 of 120"), 8, "0 of 99");
    CHECK(buildTitle(input(4.0), parseDetectionLog(few)).error.find("frames detected") != std::string::npos);
    std::string extra = std::string(kHistoryLog) + kBufferLine;  // 2 crossing lines, summary says 1
    CHECK(buildTitle(input(4.0), parseDetectionLog(extra)).error.find("log cut or mixed") != std::string::npos);
    std::string broken = std::string(kPlainLog) + "O2G: step F detection summary: garbage\n";
    CHECK(buildTitle(input(4.0), parseDetectionLog(broken)).error.find("could not be read") != std::string::npos);
    BuildInput badId = input(4.0);
    badId.id = "Bad Id";
    CHECK(!buildTitle(badId, hist).ok);
    BuildInput badRun = input(4.0);
    badRun.runRef = "../outside";
    CHECK(!buildTitle(badRun, hist).ok);
}

static void testRunFolders() {
    fs::path base = fs::temp_directory_path() / ("o2g-profile-runs-" + std::to_string(std::random_device{}()));
    fs::path root = base / "root";
    fs::path run = root / "series" / "run1";
    writeFile(run / "dxvk" / "game_d3d11.log", kHistoryLog);
    writeFile(run / "dxvk" / "other.log", "info: nothing here\n");
    writeFile(run / "notes.txt", "O2G: step F detection summary: not a log file\n");
    writeFile(run / "summary.json", "{\"simulated\": false, \"config\": {\"simulated\": 0}}");
    CHECK(simulatedReasons(run.u8string(), root.u8string()).empty());
    DetectionLogs l = readDetectionLogs(run.u8string());
    CHECK(l.error.empty() && l.files.size() == 1 && l.files[0] == "dxvk/game_d3d11.log");
    CHECK(l.sha256 == sha256Hex(std::string("dxvk/game_d3d11.log\n") + std::to_string(std::string(kHistoryLog).size()) +
                                "\n" + kHistoryLog));
    CHECK(parseDetectionLog(l.text).summaries == 1);
    writeFile(run / "dxvk" / "game_d3d11.log", std::string(kHistoryLog) + "info: one more line\n");
    CHECK(readDetectionLogs(run.u8string()).sha256 != l.sha256);
    CHECK(!readDetectionLogs((root / "nope").u8string()).error.empty());
    // markers
    auto simWith = [&](const fs::path& file, const std::string& text) {
        writeFile(file, text);
        bool s = !simulatedReasons(run.u8string(), root.u8string()).empty();
        fs::remove(file);
        return s;
    };
    CHECK(simWith(run / "SIMULATED", ""));
    CHECK(simWith(run / "dxvk" / "SIMULATED", ""));
    CHECK(simWith(root / "series" / "SIMULATED", ""));  // a parent up to the root
    CHECK(simWith(root / "SIMULATED", ""));             // the root itself
    CHECK(!simWith(base / "SIMULATED", ""));          // above the root: not this tree
    CHECK(simWith(run / "x" / "summary.json", "{\"simulated\": true}"));
    CHECK(simWith(run / "x" / "run.json", "{\"simulated\": \"yes\"}"));
    CHECK(simWith(run / "x" / "run-meta.json", "{\"a\": 1, \"simulated\" : 1}"));
    CHECK(simWith(run / "x" / "run.json", "{\"config\": {\"simulated\": true}}"));  // nested: fail closed
    CHECK(simWith(run / "x" / "run.json", "{\"simulated\": "));                    // cut file: fail closed
    CHECK(!simWith(run / "x" / "run.json", "{\"simulated\": \"no\"}"));
    CHECK(!simWith(run / "x" / "run.json", "{\"simulated\": null}"));
    CHECK(!simWith(run / "x" / "other.json", "{\"simulated\": true}"));  // only the three run files count
    fs::remove_all(base);
}

static uint64_t g_seed = 1;
static void testFuzz() {
    std::mt19937_64 rng(g_seed);
    const char pool[] = "{}[]\",:0123456789.-+eE \\u\x01\x7f\xc3\xa9\xe2\x80\xae\xff";
    int accepted = 0;
    for (int i = 0; i < 20000; ++i) {
        std::string s = g_base;
        int edits = 1 + int(rng() % 3);
        for (int e = 0; e < edits; ++e) {
            size_t p = rng() % s.size();
            switch (rng() % 3) {
                case 0: s[p] = pool[rng() % (sizeof pool - 1)]; break;
                case 1: s.erase(p, 1 + rng() % 4); break;
                default: s.insert(p, 1, pool[rng() % (sizeof pool - 1)]); break;
            }
            if (s.empty()) s = "{";
        }
        LoadResult r = parse(s);
        if (!r.ok) {
            CHECK(!r.error.empty());
            CHECK(r.profiles.titles.empty());
            continue;
        }
        ++accepted;
        for (auto& t : r.profiles.titles) {
            CHECK(validate(t).empty());
            CHECK(!(t.evidence && t.evidence->simulated));
            CHECK(t.afr != Afr::Allowed || t.evidence.has_value());
        }
        std::string c = serialize(r.profiles);
        LoadResult r2 = parse(c);
        CHECK(r2.ok && serialize(r2.profiles) == c);
    }
    // every cut of the file before its last '}' is rejected
    size_t end = g_base.rfind('}');
    int cuts = 0;
    for (size_t n = 0; n <= end; ++n, ++cuts) CHECK(!parse(g_base.substr(0, n)).ok);
    std::printf("fuzz: 20000 mutated files (%d accepted, all valid and stable), %d cuts rejected\n", accepted, cuts);
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: o2g_profile_tests CASES_DIR\n");
        return 64;
    }
    if (const char* s = std::getenv("O2G_FUZZ_SEED")) g_seed = std::strtoull(s, nullptr, 10);
    testSha();
    testCases(fs::u8path(argv[1]));
    if (g_base.empty()) {
        std::printf("profile: no ok-base.json in %s\n", argv[1]);
        return 1;
    }
    testLoaderDetails();
    testDetection();
    testBuild();
    testRunFolders();
    testFuzz();
    std::printf("profile: %d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
