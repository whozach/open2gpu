// Open2GPU P0 link test - shared helpers. SPDX-License-Identifier: MIT
#pragma once

#include "link/gpu_monitor.h"
#include "p0/host_shared.h"
#include "p0/link_vk.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace lt {

// ---- tiny ordered JSON value -------------------------------------------
struct J {
    enum T { NUL, NUM, INT, STR, BOOL, ARR, OBJ } t = NUL;
    double d = 0;
    long long i = 0;
    std::string s;
    bool b = false;
    std::vector<J> a;
    std::vector<std::pair<std::string, J>> o;
    J() {}
    J(double v) : t(NUM), d(v) {}
    J(float v) : t(NUM), d(v) {}
    J(int v) : t(INT), i(v) {}
    J(long v) : t(INT), i(v) {}
    J(long long v) : t(INT), i(v) {}
    J(unsigned v) : t(INT), i(v) {}
    J(unsigned long v) : t(INT), i((long long)v) {}
    J(unsigned long long v) : t(INT), i((long long)v) {}
    J(bool v) : t(BOOL), b(v) {}
    J(const char* v) : t(STR), s(v) {}
    J(const std::string& v) : t(STR), s(v) {}
    static J obj() { J j; j.t = OBJ; return j; }
    static J arr() { J j; j.t = ARR; return j; }
    J& set(const std::string& k, J v) {
        for (auto& p : o) if (p.first == k) { p.second = std::move(v); return *this; }
        o.emplace_back(k, std::move(v));
        return *this;
    }
    J& push(J v) { a.push_back(std::move(v)); return *this; }
    std::string dump(int ind = 0) const;
};

// ---- stats -------------------------------------------------------------
struct Stats {
    int n = 0;
    double mean = NAN, p50 = NAN, p95 = NAN, p99 = NAN, min = NAN, max = NAN;
};
Stats stats(std::vector<double> v);
J statsJ(const Stats& s, int digits = 3);
double r3(double v, int digits = 3);

// ---- frame pattern (must match shaders/pattern.comp) --------------------
inline uint32_t hashU(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352dU; x ^= x >> 15; x *= 0x846ca68bU; x ^= x >> 16;
    return x;
}
uint16_t halfOfSmallInt(uint32_t v);  // exact fp16 of 0..255
// Compare a tightly packed frame (RGBA8: 4 B/px, RGBA16F: 8 B/px) to the
// expected pattern for 'frame'. Returns number of bad pixels; first bad index in *first.
uint64_t checkFrame(const void* data, uint32_t w, uint32_t h, bool fp16, uint32_t frame, int64_t* first);
// Byte pattern for plain buffers.
void fillPattern(void* dst, size_t bytes, uint32_t seed);
uint64_t checkPattern(const void* src, size_t bytes, uint32_t seed, int64_t* firstBad);

// ---- misc ----------------------------------------------------------------
struct Args {
    std::map<std::string, std::string> kv;
    std::string get(const std::string& k, const std::string& def = "") const {
        auto it = kv.find(k);
        return it == kv.end() ? def : it->second;
    }
    double num(const std::string& k, double def) const {
        auto it = kv.find(k);
        return it == kv.end() ? def : atof(it->second.c_str());
    }
    bool flag(const std::string& k) const { return kv.count(k) > 0; }
};

J gpuJ(o2g::Gpu& g, o2g::Nvml* nvml);  // per-GPU facts (no PCI address, no UUID)
// PCIe link of every NVIDIA display device, read from sysfs before any
// VkDevice is opened (opening one wakes the link). Keyed by PCI address.
J preVulkanLinks();
std::string memFlagsStr(VkMemoryPropertyFlags f);
// Fails (returns false + message) if free VRAM on any GPU is below needMiB.
// Free VRAM from VK_EXT_memory_budget; from NVML only with useNvml
// (--nvml-at-start: a firmware call to each GPU at the run's start).
bool checkVram(o2g::Context& ctx, uint64_t needMiB0, uint64_t needMiB1, std::string& msg, bool useNvml = false);
// The GPU sampler's options from the command line (docs/link-aer-risks.md
// items 1 and 3): --monitor-ms (1000), --nvml-gpu0-ms / --nvml-gpu1-ms
// (0 = no NVML call to that GPU), --nvml-min-ms (5000), --pcie-counters.
o2g::MonitorOptions monitorOptions(const Args& a);
// The sampler's settings and call counts for a result file.
J monitorJ(const o2g::MonitorOptions& o, o2g::GpuMonitor& mon);

// ---- subcommands -------------------------------------------------------
int cmdInfo(const Args& a);
int cmdImport(const Args& a);
int cmdBw(const Args& a);
int cmdSync(const Args& a);
int cmdBda(const Args& a);
int cmdCoherency(const Args& a);
int cmdCopyIn(const Args& a);  // host -> GPU1 copy-in (copyin.h)

// Writes JSON to --out (if given) and to stdout.
void emit(const Args& a, const J& j);

}  // namespace lt
