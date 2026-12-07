// Open2GPU core/link tests: a fake NVML library (CPU only, no GPU, no driver).
// SPDX-License-Identifier: MIT
//
// Exports the NVML functions core/link/gpu_monitor.cpp loads, answering for
// the devices a test sets up with o2gFakeNvmlSet(), and counts the calls per
// device (o2gFakeNvmlCalls) so a test can check how often a GPU was queried.
#include <cstdio>
#include <iterator>
#include <map>
#include <mutex>
#include <string>

#ifdef _WIN32
#define FAKE_API extern "C" __declspec(dllexport)
#else
#define FAKE_API extern "C" __attribute__((visibility("default")))
#endif

namespace {
struct Dev {
    unsigned gen = 0, width = 0, maxGen = 0, maxWidth = 0, replays = 0;
    unsigned util = 0, powerMw = 0;
    unsigned long long memTotal = 0, memUsed = 0;
    unsigned calls = 0;
};
struct State {
    std::mutex mu;
    std::map<std::string, Dev> devs;  // NVML bus id ("00000000:0a:00.0") -> device
    bool failInit = false;
    int inits = 0;
    unsigned initCalls = 0;  // nvmlInit_v2 calls since the last reset
};
State& st() {
    static State s;
    return s;
}
constexpr int kOk = 0, kUninit = 1, kInvalid = 2, kNotFound = 6;
Dev* dev(void* h) { return static_cast<Dev*>(h); }
}  // namespace

// The same struct names as core/link/gpu_monitor.cpp: Clang's function-type
// sanitizer compares the parameter types of a call made through a pointer
// with the function's own, so the fake's structs must be the caller's types.
namespace o2g {
struct NvmlMemory {
    unsigned long long total, free, used;
};
struct NvmlUtil {
    unsigned int gpu, memory;
};
}  // namespace o2g
using o2g::NvmlMemory;
using o2g::NvmlUtil;

namespace {
template <class F>
int onDev(void* h, F f) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.inits) return kUninit;
    if (!h) return kInvalid;
    ++dev(h)->calls;
    f(*dev(h));
    return kOk;
}
}  // namespace

// ---- test control ----------------------------------------------------------
FAKE_API void o2gFakeNvmlReset() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    s.devs.clear();
    s.failInit = false;
    s.initCalls = 0;
}
FAKE_API void o2gFakeNvmlFailInit(int fail) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    s.failInit = fail != 0;
}
// Adds or updates a device. busId in NVML's form ("00000000:0a:00.0").
FAKE_API void o2gFakeNvmlSet(const char* busId, unsigned gen, unsigned width, unsigned maxGen, unsigned maxWidth,
                             unsigned replays) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    Dev& d = s.devs[busId];
    d.gen = gen;
    d.width = width;
    d.maxGen = maxGen;
    d.maxWidth = maxWidth;
    d.replays = replays;
    d.util = 40;
    d.powerMw = 123000;
    d.memTotal = 16ull << 30;
    d.memUsed = 1ull << 30;
}
FAKE_API void o2gFakeNvmlRemove(const char* busId) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    s.devs.erase(busId);
}
// Calls that reached the device (handle lookups included).
FAKE_API unsigned o2gFakeNvmlCalls(const char* busId) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    auto it = s.devs.find(busId);
    return it == s.devs.end() ? 0 : it->second.calls;
}

// nvmlInit_v2 calls since the last reset (a sampler that must not load NVML).
FAKE_API unsigned o2gFakeNvmlInitCalls() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    return s.initCalls;
}

// ---- NVML ------------------------------------------------------------------
FAKE_API int nvmlInit_v2() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    ++s.initCalls;
    if (s.failInit) return 9;  // NVML_ERROR_DRIVER_NOT_LOADED
    ++s.inits;
    return kOk;
}
FAKE_API int nvmlShutdown() {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.inits) return kUninit;
    --s.inits;
    return kOk;
}
FAKE_API int nvmlDeviceGetHandleByPciBusId_v2(const char* busId, void** out) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.inits) return kUninit;
    if (!busId || !out) return kInvalid;
    auto it = s.devs.find(busId);
    if (it == s.devs.end()) return kNotFound;
    ++it->second.calls;
    *out = &it->second;
    return kOk;
}
FAKE_API int nvmlDeviceGetMemoryInfo(void* h, NvmlMemory* m) {
    return onDev(h, [&](Dev& d) { *m = {d.memTotal, d.memTotal - d.memUsed, d.memUsed}; });
}
FAKE_API int nvmlDeviceGetUtilizationRates(void* h, NvmlUtil* u) {
    return onDev(h, [&](Dev& d) { *u = {d.util, 0}; });
}
FAKE_API int nvmlDeviceGetPcieThroughput(void* h, int counter, unsigned* v) {
    return onDev(h, [&](Dev&) { *v = counter == 0 ? 1000u : 2000u; });
}
FAKE_API int nvmlDeviceGetPowerUsage(void* h, unsigned* mw) {
    return onDev(h, [&](Dev& d) { *mw = d.powerMw; });
}
FAKE_API int nvmlDeviceGetCurrPcieLinkGeneration(void* h, unsigned* v) {
    return onDev(h, [&](Dev& d) { *v = d.gen; });
}
FAKE_API int nvmlDeviceGetCurrPcieLinkWidth(void* h, unsigned* v) {
    return onDev(h, [&](Dev& d) { *v = d.width; });
}
FAKE_API int nvmlDeviceGetMaxPcieLinkGeneration(void* h, unsigned* v) {
    return onDev(h, [&](Dev& d) { *v = d.maxGen; });
}
FAKE_API int nvmlDeviceGetMaxPcieLinkWidth(void* h, unsigned* v) {
    return onDev(h, [&](Dev& d) { *v = d.maxWidth; });
}
FAKE_API int nvmlDeviceGetPcieReplayCounter(void* h, unsigned* v) {
    return onDev(h, [&](Dev& d) { *v = d.replays; });
}

// ---- the rest of what tools/bench's ctypes NVML wrapper may call (Python tests
// of the NVML policy, docs/nvml-policy.md): each one that names a device is
// counted on it, so a test sees any call that reaches a GPU it must not ask.
FAKE_API int nvmlSystemGetDriverVersion(char* buf, unsigned size) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.inits) return kUninit;
    if (!buf || size < 8) return kInvalid;
    std::snprintf(buf, size, "%s", "0.0.fake");
    return kOk;
}
FAKE_API int nvmlDeviceGetCount_v2(unsigned* n) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.inits) return kUninit;
    if (!n) return kInvalid;
    *n = unsigned(s.devs.size());
    return kOk;
}
// By index in bus-id order (NVML's default order): counted on that device.
FAKE_API int nvmlDeviceGetHandleByIndex_v2(unsigned index, void** out) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.inits) return kUninit;
    if (!out || index >= s.devs.size()) return kInvalid;
    auto it = std::next(s.devs.begin(), long(index));
    ++it->second.calls;
    *out = &it->second;
    return kOk;
}
FAKE_API int nvmlDeviceGetName(void* h, char* buf, unsigned size) {
    return onDev(h, [&](Dev&) { if (buf && size) std::snprintf(buf, size, "%s", "Fake GPU"); });
}
FAKE_API int nvmlDeviceGetClockInfo(void* h, int, unsigned* v) {
    return onDev(h, [&](Dev&) { *v = 1200; });
}
FAKE_API int nvmlDeviceGetTemperature(void* h, int, unsigned* v) {
    return onDev(h, [&](Dev&) { *v = 45; });
}
// The PCIe byte counters (field values) are not offered: the wrapper falls
// back to nvmlDeviceGetPcieThroughput. The call still reaches the device.
FAKE_API int nvmlDeviceGetFieldValues(void* h, int, void*) {
    State& s = st();
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.inits) return kUninit;
    if (!h) return kInvalid;
    ++dev(h)->calls;
    return 3;  // NVML_ERROR_NOT_SUPPORTED
}
