// Open2GPU core platform layer: anonymous host memory (see host_memory.h). SPDX-License-Identifier: MIT
#include "platform/host_memory.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#endif

namespace o2g::core::platform {

namespace {
void setErr(std::string* err, const std::string& m) {
    if (err) *err = m;
}
size_t roundUp(size_t v, size_t a) { return (v + a - 1) / a * a; }
}  // namespace

#ifdef _WIN32

size_t pageSize() {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwPageSize ? si.dwPageSize : 4096;
}

size_t allocationAlignment() {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwAllocationGranularity ? si.dwAllocationGranularity : 65536;
}

namespace {
std::string winError(const char* what) { return std::string(what) + " (error " + std::to_string(GetLastError()) + ")"; }

// Raise (or lower, delta < 0) the working-set minimum and maximum by 'delta' bytes.
bool growWorkingSet(long long delta) {
    SIZE_T mn = 0, mx = 0;
    HANDLE self = GetCurrentProcess();
    if (!GetProcessWorkingSetSize(self, &mn, &mx)) return false;
    const long long nmn = (long long)mn + delta, nmx = (long long)mx + delta;
    if (nmn <= 0 || nmx < nmn) return false;
    return SetProcessWorkingSetSize(self, SIZE_T(nmn), SIZE_T(nmx)) != 0;
}
}  // namespace

HostMemory allocHostMemory(size_t bytes, bool lock, std::string* err) {
    HostMemory m;
    if (!bytes) return m;
    const size_t page = pageSize();
    const size_t n = roundUp(bytes, page);
    void* p = VirtualAlloc(nullptr, n, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!p) {
        setErr(err, winError(("VirtualAlloc of " + std::to_string(n) + " bytes failed").c_str()));
        return m;
    }
    // Committed pages are zero but not yet backed: touch each one now (as MAP_POPULATE does).
    volatile unsigned char* c = static_cast<unsigned char*>(p);
    for (size_t o = 0; o < n; o += page) c[o] = 0;
    m.base = p;
    m.bytes = n;
    if (lock) {
        if (!growWorkingSet((long long)n)) {
            setErr(err, winError("SetProcessWorkingSetSize failed; memory not locked"));
        } else if (!VirtualLock(p, n)) {
            setErr(err, winError("VirtualLock failed; memory not locked"));
            growWorkingSet(-(long long)n);
        } else {
            m.locked = true;
        }
    }
    return m;
}

void freeHostMemory(HostMemory& m) {
    if (!m.base) return;
    if (m.locked) {
        VirtualUnlock(m.base, m.bytes);
        growWorkingSet(-(long long)m.bytes);
    }
    VirtualFree(m.base, 0, MEM_RELEASE);
    m = HostMemory{};
}

#else

size_t pageSize() {
    const long p = sysconf(_SC_PAGESIZE);
    return p > 0 ? size_t(p) : 4096;
}

size_t allocationAlignment() { return pageSize(); }

HostMemory allocHostMemory(size_t bytes, bool lock, std::string* err) {
    HostMemory m;
    if (!bytes) return m;
    const size_t n = roundUp(bytes, pageSize());
    void* p = mmap(nullptr, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    if (p == MAP_FAILED) {
        setErr(err, "mmap of " + std::to_string(n) + " bytes failed: " + std::strerror(errno));
        return m;
    }
    m.base = p;
    m.bytes = n;
    if (lock) {
        if (mlock(p, n) == 0)
            m.locked = true;
        else
            setErr(err, std::string("mlock failed (RLIMIT_MEMLOCK?); memory not locked: ") + std::strerror(errno));
    }
    return m;
}

void freeHostMemory(HostMemory& m) {
    if (!m.base) return;
    if (m.locked) munlock(m.base, m.bytes);
    munmap(m.base, m.bytes);
    m = HostMemory{};
}

#endif

}  // namespace o2g::core::platform
