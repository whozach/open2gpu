// P0 gap: host memory -> GPU1 copy-in (copyin.h) on the second GPU.
// SPDX-License-Identifier: MIT
//
// linktest copyin [--sizes=a,b,c | --bytes=N] [--seconds=4 (per size)] [--slots=2]
//                 [--rate=0] [--verify-every=32] [--queue=copy|gfx] [--per-copy-link]
//                 [--stop-file=<file>[,<file>...]] [--out=<folder>/copyin.json] [--csv=<file>]
// Writes copyin.json (--out; also printed) and copyin.csv (--csv, default next
// to --out). --per-copy-link reads GPU1's link generation from the port above
// it (sysfs, never across the link) at each submit and when each copy is seen
// done. No NVML call. --stop-file: any of the files existing refuses the run
// before Vulkan is loaded (exit 4) and ends it if one appears. Fewer than two
// GPUs visible: refused (exit 2).
#include "common.h"
#include "copyin.h"

#include <sys/stat.h>

namespace lt {

using namespace o2g;

static bool fileExists(const std::string& p) {
    struct stat st;
    return !p.empty() && stat(p.c_str(), &st) == 0;
}

static void writeText(const std::string& path, const std::string& text) {
    if (path.empty()) return;
    FILE* f = fopen(path.c_str(), "w");
    if (!f) { fprintf(stderr, "cannot write %s\n", path.c_str()); return; }
    fputs(text.c_str(), f);
    fclose(f);
}

int cmdCopyIn(const Args& a) {
    linktest::CopyInRun run;
    linktest::CopyInOptions& o = run.options;
    o.slots = uint32_t(a.num("slots", o.slots));
    o.seconds = a.num("seconds", o.seconds);
    o.verifyEvery = uint32_t(a.num("verify-every", o.verifyEvery));
    o.rateHz = a.num("rate", 0);
    run.queue = a.get("queue", "copy");
    run.linkRead = a.flag("per-copy-link");
    const std::string stopFile = a.get("stop-file");
    const std::string out = a.get("out");
    std::string csv = a.get("csv");
    if (csv.empty() && !out.empty()) {
        const size_t slash = out.rfind('/');
        csv = (slash == std::string::npos ? std::string() : out.substr(0, slash + 1)) + "copyin.csv";
    }
    auto finish = [&](int rc) {
        const std::string j = linktest::copyInJson(run);
        printf("%s", j.c_str());
        writeText(out, j);
        writeText(csv, linktest::copyInCsv(run));
        return rc;
    };

    std::string bad = linktest::parseCopyInSizes(a.get("sizes", a.get("bytes", std::to_string(o.bytes))), o.seconds, run.sizes);
    if (bad.empty()) {
        o.bytes = run.sizes.front();
        bad = linktest::checkCopyInOptions(o);
    }
    if (bad.empty() && run.queue != "copy" && run.queue != "gfx") bad = "queue must be copy or gfx";
    if (!bad.empty()) { run.error = bad; return finish(1); }
    // the stop files: refused before any Vulkan call, and looked at again during the run
    const std::vector<std::string> stopFiles = linktest::splitCopyInStopFiles(stopFile);
    const std::string present = linktest::firstCopyInStopFile(stopFiles, fileExists);
    if (!present.empty()) { run.refusal = "refused: the stop file exists (" + present + ")"; return finish(4); }
    if (!stopFiles.empty())
        o.stop = [&stopFiles] { return !linktest::firstCopyInStopFile(stopFiles, fileExists).empty(); };

    Context ctx;
    std::string err;
    if (!createContext(ctx, a.get("gpu0"), a.get("gpu1"), err)) {
        // one GPU visible: refused (no device was made; the instance only listed the GPUs)
        run.refusal = linktest::copyInGpuCountRefusal(err);
        if (run.refusal.empty()) run.error = err;
        return finish(2);
    }
    Gpu& g = ctx.gpus[1];
    const uint64_t align = std::max<uint64_t>(g.minHostAlign, 4096);
    uint64_t biggest = 0;
    for (uint64_t s : run.sizes) biggest = std::max(biggest, s);
    const uint64_t needMiB = ((uint64_t(o.slots) * biggest) >> 20) + 64;
    std::string msg;
    if (!checkVram(ctx, 0, needMiB, msg, false)) { run.error = msg; return finish(3); }
    LinkState start;
    if (readLink(g.pci.str(), start)) run.linkWidth = start.curWidth;
    LinkReader reader(0);  // every call reads (the port above GPU1)
    if (run.linkRead) {
        run.linkSource = "sysfs: the port above GPU1, current_link_speed";
        const std::string pci = g.pci.str();
        o.linkGen = [&reader, pci] {
            LinkState l;
            return reader.read(pci, l) ? l.curGen : 0;
        };
    }

    linktest::CopyInDevice d;
    d.dev = g.dev;
    const bool copyQ = run.queue == "copy";
    d.queue = copyQ ? g.xferQ : g.gfxQ;
    d.family = copyQ ? g.xferFam : g.gfxFam;
    d.mem = g.memProps;
    d.timestampPeriodNs = g.tsPeriodNs;
    uint32_t nf = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(g.phys, &nf, nullptr);
    std::vector<VkQueueFamilyProperties> qf(nf);
    vkGetPhysicalDeviceQueueFamilyProperties(g.phys, &nf, qf.data());
    if (d.family < nf) d.timestampValidBits = qf[d.family].timestampValidBits;
    if (!d.queue) { run.error = "no queue for --queue=" + run.queue; return finish(2); }
    // GPU facts (no PCI address) to the console only; the result file keeps the run
    fprintf(stderr, "%s\n", gpuJ(g, nullptr).dump(0).c_str());

    linktest::CopyInVk v;
    const std::string missing = linktest::loadCopyInVk(v, vkGetDeviceProcAddr, g.dev);
    if (!missing.empty()) { run.error = "missing " + missing; return finish(2); }
    linktest::CopyInOptions largest = o;
    largest.bytes = biggest;
    HostRegion hr = allocHostRegion(size_t(linktest::copyInHostBytes(largest, align)), size_t(align), false);
    if (!hr.ptr) { run.error = "host memory allocation failed"; return finish(2); }
    for (uint64_t size : run.sizes) {
        o.bytes = size;
        run.results.push_back(linktest::runCopyIn(v, d, o, hr.ptr, align));
        if (!run.results.back().ok) break;  // a failed or stopped size ends the run
    }
    freeHostRegion(hr);
    run.linkReads = reader.files();
    for (const auto& r : run.results)
        if (r.stopped) return finish(4);
    return finish(linktest::copyInRunOk(run) ? 0 : 2);
}

}  // namespace lt
