// Open2GPU P0 link test: how a frame moves from GPU1 to GPU0 without
// SLI/NVLink/P2P, and what it costs. Headless (no window, no swapchain).
// SPDX-License-Identifier: MIT
#include "common.h"

#include <dirent.h>

#include <cstring>

namespace lt {

static void esc(std::string& out, const std::string& s) {
    out += '"';
    for (char c : s) {
        if (c == '"' || c == '\\') { out += '\\'; out += c; }
        else if (c == '\n') out += "\\n";
        else if ((unsigned char)c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); out += b; }
        else out += c;
    }
    out += '"';
}

static void dumpTo(const J& j, std::string& out, int ind, int lvl) {
    std::string pad = ind ? std::string(size_t(ind * (lvl + 1)), ' ') : "";
    std::string padEnd = ind ? std::string(size_t(ind * lvl), ' ') : "";
    const char* nl = ind ? "\n" : "";
    switch (j.t) {
        case J::NUL: out += "null"; break;
        case J::BOOL: out += j.b ? "true" : "false"; break;
        case J::INT: out += std::to_string(j.i); break;
        case J::NUM: {
            if (!std::isfinite(j.d)) { out += "null"; break; }
            char b[64];
            snprintf(b, sizeof b, "%.6g", j.d);
            out += b;
            break;
        }
        case J::STR: esc(out, j.s); break;
        case J::ARR: {
            bool simple = true;
            for (auto& e : j.a) if (e.t == J::ARR || e.t == J::OBJ) simple = false;
            out += '[';
            for (size_t i = 0; i < j.a.size(); i++) {
                if (!simple) { out += nl; out += pad; }
                dumpTo(j.a[i], out, ind, lvl + 1);
                if (i + 1 < j.a.size()) out += simple ? ", " : ",";
            }
            if (!simple && !j.a.empty()) { out += nl; out += padEnd; }
            out += ']';
            break;
        }
        case J::OBJ: {
            out += '{';
            for (size_t i = 0; i < j.o.size(); i++) {
                out += nl; out += pad;
                esc(out, j.o[i].first);
                out += ind ? ": " : ":";
                dumpTo(j.o[i].second, out, ind, lvl + 1);
                if (i + 1 < j.o.size()) out += ',';
            }
            if (!j.o.empty()) { out += nl; out += padEnd; }
            out += '}';
            break;
        }
    }
}

std::string J::dump(int ind) const {
    std::string s;
    dumpTo(*this, s, ind, 0);
    return s;
}

double r3(double v, int digits) {
    if (!std::isfinite(v)) return v;
    double m = std::pow(10.0, digits);
    return std::round(v * m) / m;
}

Stats stats(std::vector<double> v) {
    Stats s;
    s.n = int(v.size());
    if (v.empty()) return s;
    std::sort(v.begin(), v.end());
    auto pct = [&](double p) {
        double idx = p * (v.size() - 1);
        size_t lo = size_t(idx);
        size_t hi = std::min(lo + 1, v.size() - 1);
        double f = idx - lo;
        return v[lo] * (1 - f) + v[hi] * f;
    };
    double sum = 0;
    for (double x : v) sum += x;
    s.mean = sum / v.size();
    s.p50 = pct(0.5); s.p95 = pct(0.95); s.p99 = pct(0.99);
    s.min = v.front(); s.max = v.back();
    return s;
}

J statsJ(const Stats& s, int d) {
    return J::obj().set("n", s.n).set("mean", r3(s.mean, d)).set("p50", r3(s.p50, d))
        .set("p95", r3(s.p95, d)).set("p99", r3(s.p99, d)).set("min", r3(s.min, d)).set("max", r3(s.max, d));
}

uint16_t halfOfSmallInt(uint32_t v) {
    if (v == 0) return 0;
    int e = 31 - __builtin_clz(v);           // floor(log2 v)
    uint32_t mant = (v << (10 - e)) & 0x3ff;  // exact for v < 2048
    return uint16_t(((e + 15) << 10) | mant);
}

uint64_t checkFrame(const void* data, uint32_t w, uint32_t h, bool fp16, uint32_t frame, int64_t* first) {
    uint64_t bad = 0;
    if (first) *first = -1;
    const uint32_t* p32 = (const uint32_t*)data;
    const uint16_t* p16 = (const uint16_t*)data;
    uint64_t n = uint64_t(w) * h;
    for (uint64_t i = 0; i < n; i++) {
        uint32_t x = uint32_t(i % w), y = uint32_t(i / w);
        uint32_t hv = hashU(x + y * w + frame * 0x9E3779B9U);
        bool ok;
        if (!fp16) ok = p32[i] == hv;
        else
            ok = p16[i * 4 + 0] == halfOfSmallInt(hv & 255) && p16[i * 4 + 1] == halfOfSmallInt((hv >> 8) & 255) &&
                 p16[i * 4 + 2] == halfOfSmallInt((hv >> 16) & 255) && p16[i * 4 + 3] == halfOfSmallInt(hv >> 24);
        if (!ok) { if (first && *first < 0) *first = int64_t(i); bad++; }
    }
    return bad;
}

void fillPattern(void* dst, size_t bytes, uint32_t seed) {
    uint32_t* p = (uint32_t*)dst;
    for (size_t i = 0; i < bytes / 4; i++) p[i] = hashU(uint32_t(i) ^ (seed * 0x85ebca6bU));
}
uint64_t checkPattern(const void* src, size_t bytes, uint32_t seed, int64_t* firstBad) {
    const uint32_t* p = (const uint32_t*)src;
    uint64_t bad = 0;
    if (firstBad) *firstBad = -1;
    for (size_t i = 0; i < bytes / 4; i++)
        if (p[i] != hashU(uint32_t(i) ^ (seed * 0x85ebca6bU))) { if (firstBad && *firstBad < 0) *firstBad = int64_t(i * 4); bad++; }
    return bad;
}

std::string memFlagsStr(VkMemoryPropertyFlags f) {
    std::string s;
    auto add = [&](VkMemoryPropertyFlags b, const char* n) { if (f & b) { if (!s.empty()) s += "|"; s += n; } };
    add(VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, "DEVICE_LOCAL");
    add(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, "HOST_VISIBLE");
    add(VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, "HOST_COHERENT");
    add(VK_MEMORY_PROPERTY_HOST_CACHED_BIT, "HOST_CACHED");
    return s.empty() ? "0" : s;
}

J gpuJ(o2g::Gpu& g, o2g::Nvml* nvml) {
    J j = J::obj();
    j.set("gpu", g.index).set("name", g.name).set("driver", g.driverName + " " + g.driverInfo);
    char api[32];
    snprintf(api, sizeof api, "%u.%u.%u", VK_API_VERSION_MAJOR(g.apiVersion), VK_API_VERSION_MINOR(g.apiVersion),
             VK_API_VERSION_PATCH(g.apiVersion));
    j.set("vulkan_api", api);
    o2g::LinkState l;
    if (o2g::readLink(g.pci.str(), l))
        j.set("pcie_now", "Gen" + std::to_string(l.curGen) + " x" + std::to_string(l.curWidth))
            .set("pcie_max", "Gen" + std::to_string(l.maxGen) + " x" + std::to_string(l.maxWidth));
    uint64_t bud = 0, use = 0;
    g.vramBudget(bud, use);
    j.set("vk_budget_mib", (long long)(bud >> 20)).set("vk_usage_mib", (long long)(use >> 20));
    if (nvml) {
        uint64_t t, f, u;
        if (nvml->memInfo(nvml->handle(g.pci.str()), t, f, u))
            j.set("vram_total_mib", (long long)(t >> 20)).set("vram_free_mib", (long long)(f >> 20));
    }
    j.set("gfx_family", g.gfxFam).set("copy_family", g.xferFam).set("copy_engine_queue", g.xferFam != g.gfxFam);
    j.set("timestamp_period_ns", g.tsPeriodNs).set("calibrated_timestamps", g.calibrated);
    j.set("min_host_ptr_align", (long long)g.minHostAlign);
    return j;
}

bool checkVram(o2g::Context& ctx, uint64_t need0, uint64_t need1, std::string& msg, bool useNvml) {
    // Free VRAM from Vulkan (VK_EXT_memory_budget): no firmware call at the
    // run's start (docs/link-aer-risks.md item 2). NVML only when asked.
    o2g::Nvml nv;
    if (useNvml) nv.load();
    for (auto& g : ctx.gpus) {
        uint64_t need = g.index == 0 ? need0 : need1;
        uint64_t freeMiB = 0;
        uint64_t t, f, u;
        if (useNvml && nv.memInfo(nv.handle(g.pci.str()), t, f, u)) freeMiB = f >> 20;
        else { uint64_t b, us; g.vramBudget(b, us); freeMiB = (b - std::min(b, us)) >> 20; }
        if (freeMiB < need + 256) {  // keep 256 MiB margin for the driver / other apps
            msg = "GPU" + std::to_string(g.index) + " has " + std::to_string(freeMiB) + " MiB free, test needs " +
                  std::to_string(need) + " MiB + 256 MiB margin. Not running.";
            return false;
        }
    }
    return true;
}

o2g::MonitorOptions monitorOptions(const Args& a) {
    o2g::MonitorOptions o;
    o.periodMs = int(a.num("monitor-ms", 1000));
    o.nvmlIntervalMs = {int(a.num("nvml-gpu0-ms", 0)), int(a.num("nvml-gpu1-ms", 0))};
    o.minNvmlIntervalMs = int(a.num("nvml-min-ms", 5000));
    o.pcieCounters = a.flag("pcie-counters");
    return o;
}

J monitorJ(const o2g::MonitorOptions& o, o2g::GpuMonitor& mon) {
    J iv = J::arr();
    for (int ms : o.nvmlIntervalMs) iv.push(J(ms));
    return J::obj()
        .set("period_ms", o.periodMs)
        .set("link_every_ms", o.linkEveryMs)
        .set("nvml_interval_ms", iv)
        .set("nvml_min_interval_ms", o.minNvmlIntervalMs)
        .set("pcie_counters", o.pcieCounters)
        .set("nvml", mon.nvmlOk())
        .set("nvml_calls", (long long)mon.nvmlCalls())
        .set("link_sysfs_files", (long long)mon.linkFiles());
}

void emit(const Args& a, const J& j) {
    std::string s = j.dump(2);
    printf("%s\n", s.c_str());
    std::string out = a.get("out");
    if (!out.empty()) {
        FILE* f = fopen(out.c_str(), "w");
        if (f) { fprintf(f, "%s\n", s.c_str()); fclose(f); }
    }
}

// sysfs scan of NVIDIA display-class devices; keyed by PCI address (kept
// out of the JSON output by the caller, which maps it to GPU0/GPU1).
J preVulkanLinks() {
    J j = J::obj();
    const std::string dirp = "/sys/bus/pci/devices";
    DIR* d = opendir(dirp.c_str());
    if (!d) return j;
    while (dirent* e = readdir(d)) {
        std::string a(e->d_name);
        if (a.empty() || a[0] == '.') continue;
        std::string base = dirp + "/" + a + "/";
        FILE* v = fopen((base + "vendor").c_str(), "r");
        FILE* c = fopen((base + "class").c_str(), "r");
        unsigned vendor = 0, cls = 0;
        if (v) { if (fscanf(v, "%x", &vendor) != 1) vendor = 0; fclose(v); }
        if (c) { if (fscanf(c, "%x", &cls) != 1) cls = 0; fclose(c); }
        if (vendor != 0x10de || (cls >> 16) != 0x03) continue;
        o2g::LinkState l;
        if (o2g::readLink(a, l)) j.set(a, "Gen" + std::to_string(l.curGen) + " x" + std::to_string(l.curWidth));
    }
    closedir(d);
    return j;
}

int cmdInfo(const Args& a) {
    J pre = preVulkanLinks();
    o2g::Context ctx;
    std::string err;
    J j = J::obj().set("test", "info");
    if (!o2g::createContext(ctx, a.get("gpu0"), a.get("gpu1"), err)) {
        j.set("ok", false).set("error", err);
        emit(a, j);
        return 2;
    }
    // NVML (a firmware call to each GPU) only with --nvml-at-start
    const bool useNvml = a.flag("nvml-at-start");
    o2g::Nvml nv;
    if (useNvml) nv.load();
    J gs = J::arr();
    for (auto& g : ctx.gpus) {
        J gj = gpuJ(g, useNvml ? &nv : nullptr);
        for (auto& kv : pre.o) if (kv.first == g.pci.str()) gj.set("pcie_before_vulkan_open", kv.second);
        gs.push(gj);
    }
    j.set("gpus", gs);
    j.set("same_device_uuid", memcmp(ctx.gpus[0].deviceUUID, ctx.gpus[1].deviceUUID, 16) == 0);
    j.set("same_driver_uuid", memcmp(ctx.gpus[0].driverUUID, ctx.gpus[1].driverUUID, 16) == 0);
    std::string msg;
    bool vramOk = checkVram(ctx, uint64_t(a.num("need-mib", 512)), uint64_t(a.num("need-mib", 512)), msg, useNvml);
    j.set("nvml_calls", (long long)nv.calls());
    j.set("vram_ok_for_tests", vramOk);
    if (!vramOk) j.set("vram_message", msg);
    j.set("ok", true);
    // PCI addresses go to stderr only (selection aid; kept out of result files)
    for (auto& g : ctx.gpus) fprintf(stderr, "GPU%d = %s at PCI %s\n", g.index, g.name.c_str(), g.pci.str().c_str());
    emit(a, j);
    return vramOk ? 0 : 3;
}

}  // namespace lt

static void usage() {
    fprintf(stderr,
            "usage: linktest <command> [--key=value ...]\n"
            "  info                          GPUs, driver, PCIe link, free VRAM (M1)\n"
            "  import --case=<c>             one cross-device import case (M2), run each in a fresh process\n"
            "         cases: host, host-refused, opaque-vram, opaque-sysmem, dmabuf-vram, dmabuf-sysmem\n"
            "         --dir=10 (GPU1->GPU0, default) or 01; --same (control: export+import on one GPU)\n"
            "  bw --fmt=rgba8|rgba16f --mode=pipelined|serial --path=hostptr|memcpy\n"
            "     --seconds=4 --rate=0(max)|82.5 --slots=3 --load=none|gpu0|gpu1 --csv=samples.csv (M3/M4)\n"
            "  sync --method=cpu-fence|cpu-timeline|cpu-spin|syncfd|opaque-timeline (M5 i)\n"
            "  bda                           same device address on both GPUs via capture/replay (M5 ii)\n"
            "  coherency                     host-pointer memory without flush/invalidate (M5 iii)\n"
            "  copyin --sizes=65536,1048576,14745600 (or --bytes=N) --seconds=4 (per size) --slots=2 --rate=0(max)\n"
            "         --verify-every=32 --queue=copy|gfx --per-copy-link --stop-file=<file> --csv=copyin.csv\n"
            "                                host memory -> GPU1's own memory (P0 gap); refuses while the stop file exists\n"
            "common: --gpu0=BB:DD.F --gpu1=BB:DD.F (or env O2G_GPU0/O2G_GPU1; default: sorted by PCI address)\n"
            "        --out=file.json\n");
}

int main(int argc, char** argv) {
    if (argc < 2) { usage(); return 1; }
    std::string cmd = argv[1];
    lt::Args a;
    for (int i = 2; i < argc; i++) {
        std::string s = argv[i];
        if (s.rfind("--", 0) != 0) { fprintf(stderr, "bad arg %s\n", s.c_str()); return 1; }
        s = s.substr(2);
        auto eq = s.find('=');
        if (eq == std::string::npos) a.kv[s] = "1";
        else a.kv[s.substr(0, eq)] = s.substr(eq + 1);
    }
    try {
        if (cmd == "info") return lt::cmdInfo(a);
        if (cmd == "import") return lt::cmdImport(a);
        if (cmd == "bw") return lt::cmdBw(a);
        if (cmd == "sync") return lt::cmdSync(a);
        if (cmd == "bda") return lt::cmdBda(a);
        if (cmd == "coherency") return lt::cmdCoherency(a);
        if (cmd == "copyin") return lt::cmdCopyIn(a);
    } catch (const std::exception& e) {
        lt::J j = lt::J::obj().set("test", cmd).set("ok", false).set("error", e.what());
        lt::emit(a, j);
        return 2;
    }
    usage();
    return 1;
}
