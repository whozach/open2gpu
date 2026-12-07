// Open2GPU: title profile tool (docs/title-profiles.md). SPDX-License-Identifier: MIT
//
//   o2g_profile check FILE [--runs-root ROOT]
//       strict load; with ROOT also re-reads every entry's evidence run folder:
//       refuses a simulated one, and the step F logs must hash and count as recorded
//   o2g_profile build --runs-root ROOT --run REL --id ID --name NAME --exe EXE --api API
//                     --budget-mib X|none [--tested YYYY-MM-DD] [--notes TEXT] [--into FILE] --out FILE
//       one entry from the step F logs in ROOT/REL (the DXVK fork, O2G_DETECT=1); --into
//       merges it into an existing file (same id replaced); the result is checked, then written
//   o2g_profile decide [FILE] --exe EXE --api API
//       what the render build does for that executable (no FILE: the file in O2G_TITLE_PROFILES)
// Exit: 0 ok, 1 invalid file or evidence mismatch, 2 unusable run folder or logs,
//       7 simulated run (never evidence), 64 usage.
#include "profile/title_profile.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

using namespace o2g::core::profile;
namespace fs = std::filesystem;

static int usage() {
    std::fprintf(stderr,
                 "usage: o2g_profile check FILE [--runs-root ROOT]\n"
                 "       o2g_profile build --runs-root ROOT --run REL --id ID --name NAME --exe EXE --api API\n"
                 "                         --budget-mib X|none [--tested YYYY-MM-DD] [--notes TEXT] [--into FILE] --out FILE\n"
                 "       o2g_profile decide [FILE] --exe EXE --api API   (no FILE: $O2G_TITLE_PROFILES)\n"
                 "exit: 0 ok, 1 invalid or mismatch, 2 unusable run folder, 7 simulated run, 64 usage\n");
    return 64;
}

static bool opts(int argc, char** argv, int from, std::map<std::string, std::string>& o,
                 const std::vector<std::string>& allowed) {
    for (int i = from; i < argc; ++i) {
        std::string k = argv[i];
        bool ok = false;
        for (auto& a : allowed) ok = ok || k == a;
        if (!ok || i + 1 >= argc || o.count(k)) return false;
        o[k] = argv[++i];
    }
    return true;
}

static int checkEvidence(const Profiles& p, const std::string& root) {
    int rc = 0;
    for (auto& t : p.titles) {
        if (!t.evidence) continue;
        const Evidence& e = *t.evidence;
        std::string dir = (fs::u8path(root) / fs::u8path(e.run)).u8string();
        auto sim = simulatedReasons(dir, root);
        if (!sim.empty()) {
            std::printf("REFUSED %s: evidence run %s is SIMULATED (%s)\n", t.id.c_str(), e.run.c_str(), sim[0].c_str());
            return 7;
        }
        DetectionLogs logs = readDetectionLogs(dir);
        if (!logs.error.empty() || logs.files.empty()) {
            std::printf("MISSING %s: %s\n", t.id.c_str(), logs.error.empty() ? "no step F log in the run folder" : logs.error.c_str());
            rc = rc ? rc : 2;
            continue;
        }
        if (logs.sha256 != e.logSha256) {
            std::printf("MISMATCH %s: step F logs hash %s, the entry records %s\n", t.id.c_str(), logs.sha256.c_str(),
                        e.logSha256.c_str());
            rc = 1;
            continue;
        }
        Detection d = parseDetectionLog(logs.text);
        if (d.summaries != 1 || d.frames != e.frames || d.framesWith != e.framesWithCross || d.resources != e.resources ||
            d.maxReads != e.maxReads) {
            std::printf("MISMATCH %s: the run's step F counts differ from the entry\n", t.id.c_str());
            rc = 1;
            continue;
        }
        std::printf("ok %s: evidence %s (%zu log file(s))\n", t.id.c_str(), e.run.c_str(), logs.files.size());
    }
    return rc;
}

static int cmdCheck(int argc, char** argv) {
    if (argc < 3) return usage();
    std::map<std::string, std::string> o;
    if (!opts(argc, argv, 3, o, {"--runs-root"})) return usage();
    LoadResult r = load(argv[2]);
    if (!r.ok) {
        std::printf("INVALID %s\n", r.error.c_str());
        return 1;
    }
    size_t n[3] = {0, 0, 0};
    for (auto& t : r.profiles.titles) ++n[int(t.afr)];
    std::printf("valid: %zu title(s): %zu allowed, %zu refused, %zu untested\n", r.profiles.titles.size(), n[0], n[1], n[2]);
    if (o.count("--runs-root")) return checkEvidence(r.profiles, o["--runs-root"]);
    return 0;
}

static int cmdBuild(int argc, char** argv) {
    std::map<std::string, std::string> o;
    if (!opts(argc, argv, 2, o, {"--runs-root", "--run", "--id", "--name", "--exe", "--api", "--budget-mib", "--tested",
                                 "--notes", "--into", "--out"}))
        return usage();
    for (const char* k : {"--runs-root", "--run", "--id", "--name", "--exe", "--api", "--budget-mib", "--out"})
        if (!o.count(k)) {
            std::fprintf(stderr, "missing %s\n", k);
            return usage();
        }
    BuildInput in;
    in.id = o["--id"];
    in.name = o["--name"];
    in.exe = o["--exe"];
    auto api = parseApi(o["--api"]);
    if (!api) {
        std::fprintf(stderr, "unknown --api %s\n", o["--api"].c_str());
        return 64;
    }
    in.api = *api;
    if (o["--budget-mib"] != "none") {
        char* end = nullptr;
        double b = std::strtod(o["--budget-mib"].c_str(), &end);
        if (!end || *end || !(b >= 0 && b <= kMaxBudgetMib)) {
            std::fprintf(stderr, "--budget-mib must be 0..%g or none\n", kMaxBudgetMib);
            return 64;
        }
        in.budgetMib = b;
    }
    in.tested = o["--tested"];
    in.notes = o["--notes"];
    fs::path runArg = fs::u8path(o["--run"]);
    if (runArg.is_absolute() || runArg.has_root_name() || runArg.has_root_directory()) {  // "/x" on Windows too
        std::fprintf(stderr, "--run is relative to --runs-root\n");
        return 64;
    }
    in.runRef = fs::u8path(o["--run"]).lexically_normal().generic_u8string();
    if (in.runRef == ".." || in.runRef.rfind("../", 0) == 0 || in.runRef == ".") {
        std::fprintf(stderr, "--run must name a folder below --runs-root\n");
        return 64;
    }
    while (!in.runRef.empty() && in.runRef.back() == '/') in.runRef.pop_back();
    std::string root = o["--runs-root"];
    std::string dir = (fs::u8path(root) / fs::u8path(in.runRef)).u8string();
    std::error_code ec;
    if (!fs::is_directory(fs::u8path(dir), ec)) {
        std::printf("UNUSABLE: no run folder %s\n", dir.c_str());
        return 2;
    }
    auto sim = simulatedReasons(dir, root);
    if (!sim.empty()) {
        std::printf("REFUSED: the run is SIMULATED (%zu marker(s), first: %s); a rehearsal is never evidence, nothing written\n",
                    sim.size(), sim[0].c_str());
        return 7;
    }
    DetectionLogs logs = readDetectionLogs(dir);
    if (!logs.error.empty()) {
        std::printf("UNUSABLE: %s\n", logs.error.c_str());
        return 2;
    }
    in.logSha256 = logs.sha256;
    BuildResult b = buildTitle(in, parseDetectionLog(logs.text));
    if (!b.ok) {
        std::printf("UNUSABLE: %s\n", b.error.c_str());
        return 2;
    }
    Profiles out;
    if (o.count("--into")) {
        LoadResult cur = load(o["--into"]);
        if (!cur.ok) {
            std::printf("INVALID --into %s\n", cur.error.c_str());
            return 1;
        }
        for (auto& t : cur.profiles.titles)
            if (t.id != b.title.id) out.titles.push_back(t);
    }
    out.titles.push_back(b.title);
    std::string text = serialize(out);
    LoadResult again = parse(text);  // the written file must load
    if (!again.ok) {
        std::printf("INVALID result %s\n", again.error.c_str());
        return 1;
    }
    std::string dst = o["--out"], tmp = dst + ".tmp";
    {
        std::ofstream f(fs::u8path(tmp), std::ios::binary | std::ios::trunc);
        f << text;
        if (!f.good()) {
            std::printf("cannot write %s\n", tmp.c_str());
            return 2;
        }
    }
    fs::rename(fs::u8path(tmp), fs::u8path(dst), ec);
    if (ec) {
        std::printf("cannot write %s\n", dst.c_str());
        return 2;
    }
    const Title& t = b.title;
    std::printf("%s %s: afr %s; %llu of %llu frames with cross-GPU reads, %llu resource(s), up to %.3f MiB per frame; %s\n",
                o.count("--into") ? "merged" : "wrote", t.id.c_str(), name(t.afr),
                static_cast<unsigned long long>(t.evidence->framesWithCross),
                static_cast<unsigned long long>(t.evidence->frames),
                static_cast<unsigned long long>(t.evidence->resources), t.evidence->maxCopyMib,
                t.reason.empty() ? "no reason needed" : t.reason.c_str());
    return 0;
}

static int cmdDecide(int argc, char** argv) {
    if (argc < 3) return usage();
    bool fromEnv = std::strncmp(argv[2], "--", 2) == 0;
    std::map<std::string, std::string> o;
    if (!opts(argc, argv, fromEnv ? 2 : 3, o, {"--exe", "--api"}) || !o.count("--exe") || !o.count("--api")) return usage();
    auto api = parseApi(o["--api"]);
    if (!api) return usage();
    if (fromEnv) {
        Decision d = decideFromEnv(o["--exe"], *api);
        std::printf("afr %s: %s\n", d.afr ? "on" : "off", d.why.c_str());
        return 0;
    }
    LoadResult r = load(argv[2]);
    if (!r.ok) {
        std::printf("afr off: the profile file is invalid (%s)\n", r.error.c_str());
        return 1;
    }
    Decision d = decide(r.profiles, o["--exe"], *api);
    std::printf("afr %s: %s\n", d.afr ? "on" : "off", d.why.c_str());
    return 0;
}

int main(int argc, char** argv) {
    if (argc < 2) return usage();
    std::string c = argv[1];
    if (c == "check") return cmdCheck(argc, argv);
    if (c == "build") return cmdBuild(argc, argv);
    if (c == "decide") return cmdDecide(argc, argv);
    return usage();
}
