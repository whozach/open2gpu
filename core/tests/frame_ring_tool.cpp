// Open2GPU core: writes a frame ring for the Python reader's tests (CPU only).
// Usage: o2g_frame_ring_tool [--in-place] PATH COUNT [SLOTS] [FIRST_FRAME]
//   Creates a new ring at PATH (as a writer restart would) and publishes COUNT
//   records whose fields follow from the frame number (see frame_ring_tests.cpp).
//   --in-place: restart by re-initialising the file in place (always so on Windows).
// SPDX-License-Identifier: MIT
#include "metrics/frame_ring.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>

int main(int argc, char** argv) {
    auto how = o2g::core::kDefaultRingRestart;
    if (argc > 1 && !std::strcmp(argv[1], "--in-place")) {
        how = o2g::core::RingRestart::InPlace;
        --argc;
        ++argv;
    }
    if (argc < 3) {
        std::fprintf(stderr, "usage: o2g_frame_ring_tool [--in-place] PATH COUNT [SLOTS] [FIRST_FRAME]\n");
        return 2;
    }
    const unsigned long long count = std::strtoull(argv[2], nullptr, 10);
    const unsigned long long slots = argc > 3 ? std::strtoull(argv[3], nullptr, 10) : 4096;
    const unsigned long long first = argc > 4 ? std::strtoull(argv[4], nullptr, 10) : 0;
    try {
        o2g::core::FrameRingWriter w;
        w.open(argv[1], slots, how);
        for (unsigned long long i = 0; i < count; ++i) {
            const uint64_t f = first + i;
            o2g::core::FeedRecord r;
            r.frame = f;
            r.presentNs = int64_t(f) * 7'000'003 + 11;
            r.gpu = int32_t(f % 2);
            r.presentCallNs = r.presentNs - 5;
            r.gpuDoneNs = r.presentNs - 9;
            r.copyNs = r.gpu ? int64_t(2'500'000 + f % 1000) : 0;
            r.fields = o2g::core::FeedRecord::kPresentCall | o2g::core::FeedRecord::kGpuDone |
                       (r.gpu ? o2g::core::FeedRecord::kCopy : 0u);
            w.publish(r);
        }
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
    return 0;
}
