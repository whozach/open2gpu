// Open2GPU core tests: memory probe that also works in sanitizer builds.
// SPDX-License-Identifier: MIT
//
// Normal builds: resident set size (VmRSS). Under ASan or TSan the RSS also
// holds the sanitizer's own memory (freed blocks kept in quarantine, shadow
// and history pages), which grows on its own; there the probe reads the live
// heap bytes from the sanitizer's allocator instead. Same unit (KiB), same
// "does it grow" rules.
#pragma once

#include <cstdio>

#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define O2G_SANITIZER_HEAP 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define O2G_SANITIZER_HEAP 1
#endif

#ifdef O2G_SANITIZER_HEAP
#include <cstddef>
// From the ASan / TSan runtime (declared here: not every compiler ships the
// sanitizer headers).
extern "C" size_t __sanitizer_get_current_allocated_bytes(void);
#endif

namespace o2g::test {

inline const char* memProbeName() {
#ifdef O2G_SANITIZER_HEAP
    return "live heap (sanitizer build)";
#else
    return "RSS";
#endif
}

// KiB; 0 if unknown.
inline long memKib() {
#ifdef O2G_SANITIZER_HEAP
    return long(__sanitizer_get_current_allocated_bytes() / 1024);
#else
    long kib = 0;
    if (FILE* f = std::fopen("/proc/self/status", "r")) {
        char line[256];
        while (std::fgets(line, sizeof line, f))
            if (std::sscanf(line, "VmRSS: %ld kB", &kib) == 1) break;
        std::fclose(f);
    }
    return kib;
#endif
}

}  // namespace o2g::test
