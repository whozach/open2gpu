// Open2GPU: the source commit a build was made from, for the layer and the
// probe. SPDX-License-Identifier: MIT
//
// The build writes o2g_source_commit.h at every build
// (layer/cmake/source_commit.cmake: the hash of HEAD, "-dirty" when tracked
// files differ, "unknown" without git). A file compiled alone (the include
// check) gets "unknown". Each binary keeps the whole marker
// "o2g-source-commit=<commit>" as one string (O2G_SOURCE_COMMIT_MARKER), so a
// tool can read the commit from the file without running it
// (tools/layerprobe/run-stage.sh).
#pragma once

#if defined(__has_include)
#if __has_include("o2g_source_commit.h")
#include "o2g_source_commit.h"
#endif
#endif
#ifndef O2G_SOURCE_COMMIT
#define O2G_SOURCE_COMMIT "unknown"
#endif

#define O2G_SOURCE_COMMIT_PREFIX "o2g-source-commit="
#define O2G_SOURCE_COMMIT_MARKER O2G_SOURCE_COMMIT_PREFIX O2G_SOURCE_COMMIT

namespace o2g {

// The commit part of a marker made with O2G_SOURCE_COMMIT_MARKER.
inline const char* sourceCommitOf(const char* marker) { return marker + sizeof(O2G_SOURCE_COMMIT_PREFIX) - 1; }

}  // namespace o2g
