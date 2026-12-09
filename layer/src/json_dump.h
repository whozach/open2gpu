// Open2GPU layer: the layer's counters as one JSON object (o2gAfrLayerDumpJson).
// Pure formatting, no Vulkan. SPDX-License-Identifier: MIT
//
// Output (one line, keys in the order of the structs in afr_layer.h):
//   {"format":"o2g-afr-layer-dump","version":1,
//    "counters":{...},
//    "instance":{...} | null,      (null: no instance given, or one the layer does not know)
//    "device":{...} | null}
// The device section ends with the route history when the caller has it:
//   "routeStateInitial","routeStateMin","routeStateMax" (states, numbers),
//   "routeStateChanges" (every change since vkCreateDevice returned),
//   "routeChangesDropped" (changes not in the list),
//   "routeChanges":[{"frame":F,"from":S,"fromName":"..","to":S,"toName":".."},...]
//     (the first changes, in order; frame = presents seen before the change).
// Without it these keys are absent (a layer from before the history).
// Then, when the caller has it, the content slice (O2gAfrContentInfo):
//   "content":{"enabled":..,"cmdsReplayed":..,"cmdsBlocked":..,"imagesMirrored":..,
//              "imagesNotMirrored":..,"memoryMirrored":..,"memoryNotMirrored":..,
//              "liveTwinImages":..,"liveTwinMemory":..,"buffersMirrored":..,
//              "buffersNotMirrored":..,"memoryShared":..,"liveTwinBuffers":..,"note":".."}
// Then, when the caller has it, per-frame routing (O2gAfrFrameInfo):
//   "frames":{"framesGpu1":..,"framesMoved":..,"framesSplit":..,"submitsHeld":..,
//             "cmdBuffersCaughtUp":..,"broadcasts":..,"warmupBroadcasts":..,"staleGpu1":..,
//             "staleGpu0":..,"imagesTracked":..,"imagesKept":..,"buffersTracked":..,
//             "buffersKept":..}
// Last, when the caller gives it: "build":{"commit":".."} (the source commit
// the layer was built from, src/source_commit.h).
// Numbers are plain integers (uint32/uint64), strings are escaped JSON
// strings, gates and route states also come with their names
// ("gateName", "routeStateName"). A new field in a struct must be added to
// the lists below; layer_logic_test checks every listed field reaches the
// output and pins the struct sizes so a new field cannot be missed.
#pragma once

#include "afr_layer.h"
#include "gate.h"

#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <string>

namespace o2g::layer {

#define O2G_DUMP_COUNTERS(X) \
    X(instancesCreated)      \
    X(activeInstances)       \
    X(devicesCreated)        \
    X(activeDevices)         \
    X(presents)              \
    X(liveInstances)         \
    X(liveDevices)

#define O2G_DUMP_INSTANCE(X) \
    X(gate)                  \
    X(enumerateCalls)        \
    X(groupCalls)            \
    X(gpusBelow)             \
    X(gpusShown)             \
    X(groupsBelow)           \
    X(groupsShown)

#define O2G_DUMP_DEVICE(X)       \
    X(active)                    \
    X(gate)                      \
    X(twinPlanned)               \
    X(twinCreated)               \
    X(twinQueueReady)            \
    X(twinLive)                  \
    X(physicalDeviceCount)       \
    X(gameGpuIndex)              \
    X(twinGpuIndex)              \
    X(twinRequestedExtensions)   \
    X(twinMissingExtensions)     \
    X(gameExtensionsAdded)       \
    X(queuesSeen)                \
    X(frame)                     \
    X(submits)                   \
    X(submitBatches)             \
    X(submitsWouldGpu0)          \
    X(submitsWouldGpu1)          \
    X(submitsForwarded)          \
    X(swapchainsLive)            \
    X(swapchainImages)           \
    X(acquires)                  \
    X(presentedImages)           \
    X(swapchainAnomalies)        \
    X(routeState)                \
    X(routeReserved)             \
    X(routedGpu0)                \
    X(routedGpu1)                \
    X(bridges)                   \
    X(handoffs)                  \
    X(acquireWaitsMoved)         \
    X(twinCmdBuffers)            \
    X(fallbacks)                 \
    X(otherQueueSubmits)         \
    X(crossings)                 \
    X(crossSkipped)              \
    X(twinImages)                \
    X(linkHostBytes)             \
    X(linkCopies)                \
    X(linkReuses)

inline const char* routeStateName(uint32_t s) {
    switch (s) {
        case 0: return "off";
        case 1: return "on";
        case 2: return "gpu0 only";
        case 3: return "lost";
    }
    return "?";
}

// A JSON string of a fixed-size char field: up to the first NUL or n bytes.
inline void jsonString(std::string& out, const char* s, size_t n) {
    out += '"';
    for (size_t i = 0; i < n && s[i]; ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20 || c == 0x7f) {
                    char b[8];
                    std::snprintf(b, sizeof b, "\\u%04x", c);
                    out += b;
                } else {
                    out += static_cast<char>(c);  // UTF-8 passes through unchanged
                }
        }
    }
    out += '"';
}

inline void jsonField(std::string& out, bool& first, const char* key, uint64_t v) {
    char b[64];
    std::snprintf(b, sizeof b, "%s\"%s\":%" PRIu64, first ? "" : ",", key, v);
    out += b;
    first = false;
}

inline void jsonKey(std::string& out, bool& first, const char* key) {
    out += first ? "\"" : ",\"";
    out += key;
    out += "\":";
    first = false;
}

inline void jsonRouteHistory(std::string& out, bool& first, const O2gAfrRouteHistory& h) {
    jsonField(out, first, "routeStateInitial", h.initial);
    jsonField(out, first, "routeStateMin", h.min);
    jsonField(out, first, "routeStateMax", h.max);
    jsonField(out, first, "routeStateChanges", h.changes);
    const uint32_t kept = h.kept < 16 ? h.kept : 16;
    jsonField(out, first, "routeChangesDropped", h.changes >= kept ? h.changes - kept : 0);
    jsonKey(out, first, "routeChanges");
    out += '[';
    for (uint32_t k = 0; k < kept; ++k) {
        const O2gAfrRouteChange& e = h.first[k];
        out += k ? ",{" : "{";
        bool f = true;
        jsonField(out, f, "frame", e.frame);
        jsonField(out, f, "from", e.from);
        jsonKey(out, f, "fromName");
        const char* fn = routeStateName(e.from);
        jsonString(out, fn, std::strlen(fn));
        jsonField(out, f, "to", e.to);
        jsonKey(out, f, "toName");
        const char* tn = routeStateName(e.to);
        jsonString(out, tn, std::strlen(tn));
        out += '}';
    }
    out += ']';
}

#define O2G_DUMP_CONTENT(X) \
    X(enabled)              \
    X(cmdsReplayed)         \
    X(cmdsBlocked)          \
    X(imagesMirrored)       \
    X(imagesNotMirrored)    \
    X(memoryMirrored)       \
    X(memoryNotMirrored)    \
    X(liveTwinImages)       \
    X(liveTwinMemory)       \
    X(buffersMirrored)      \
    X(buffersNotMirrored)   \
    X(memoryShared)         \
    X(liveTwinBuffers)

inline void jsonContent(std::string& out, bool& first, const O2gAfrContentInfo& c) {
    jsonKey(out, first, "content");
    out += '{';
    bool f = true;
#define O2G_X(k) jsonField(out, f, #k, static_cast<uint64_t>(c.k));
    O2G_DUMP_CONTENT(O2G_X)
#undef O2G_X
    jsonKey(out, f, "note");
    jsonString(out, c.note, sizeof c.note);
    out += '}';
}

#define O2G_DUMP_FRAMES(X) \
    X(framesGpu1)          \
    X(framesMoved)         \
    X(framesSplit)         \
    X(submitsHeld)         \
    X(cmdBuffersCaughtUp)  \
    X(broadcasts)          \
    X(warmupBroadcasts)    \
    X(staleGpu1)           \
    X(staleGpu0)           \
    X(imagesTracked)       \
    X(imagesKept)          \
    X(buffersTracked)      \
    X(buffersKept)

inline void jsonFrames(std::string& out, bool& first, const O2gAfrFrameInfo& fi) {
    jsonKey(out, first, "frames");
    out += '{';
    bool f = true;
#define O2G_X(k) jsonField(out, f, #k, static_cast<uint64_t>(fi.k));
    O2G_DUMP_FRAMES(O2G_X)
#undef O2G_X
    out += '}';
}

// The GPU hand-off (src/sem_handoff.h) of one device. Only in the dump: the
// exported structs keep their layout.
#define O2G_DUMP_HANDOFF(X) \
    X(relayPosted)          \
    X(relayRelayed)         \
    X(relayForced)          \
    X(relaySignalErrors)    \
    X(relayPending)         \
    X(relayPostFailed)      \
    X(relayWakeToSignalNsSum) \
    X(relayWakeToSignalNsMax)
struct HandoffDump {
    std::string backend;     // "sync_fd", "win32-stub" or "host-relay"
    bool relay = false;      // a host relay runs (routing was set up with it)
#define O2G_X(k) uint64_t k = 0;
    O2G_DUMP_HANDOFF(O2G_X)
#undef O2G_X
    std::string relayLastError;
    std::string d3d12Fence;  // the gated D3D12_FENCE query
};
inline void jsonHandoff(std::string& out, bool& first, const HandoffDump& h) {
    jsonKey(out, first, "handoff");
    out += '{';
    bool f = true;
    jsonKey(out, f, "backend");
    jsonString(out, h.backend.c_str(), h.backend.size());
    jsonField(out, f, "relay", h.relay ? 1 : 0);
#define O2G_X(k) jsonField(out, f, #k, h.k);
    O2G_DUMP_HANDOFF(O2G_X)
#undef O2G_X
    jsonKey(out, f, "relayLastError");
    jsonString(out, h.relayLastError.c_str(), h.relayLastError.size());
    jsonKey(out, f, "d3d12Fence");
    jsonString(out, h.d3d12Fence.c_str(), h.d3d12Fence.size());
    out += '}';
}

inline std::string dumpJson(const O2gAfrLayerCounters& c, const O2gAfrInstanceInfo* inst, const O2gAfrDeviceInfo* dev,
                            const O2gAfrRouteHistory* hist = nullptr, const char* commit = nullptr,
                            const O2gAfrContentInfo* content = nullptr, const O2gAfrFrameInfo* frames = nullptr,
                            const HandoffDump* handoff = nullptr) {
    std::string out = "{\"format\":\"o2g-afr-layer-dump\",\"version\":1,\"counters\":{";
    bool first = true;
#define O2G_X(f) jsonField(out, first, #f, static_cast<uint64_t>(c.f));
    O2G_DUMP_COUNTERS(O2G_X)
#undef O2G_X
    jsonKey(out, first, "lastTeardown");
    jsonString(out, c.lastTeardown, sizeof c.lastTeardown);
    out += "},\"instance\":";
    if (inst) {
        out += '{';
        first = true;
#define O2G_X(f) jsonField(out, first, #f, static_cast<uint64_t>(inst->f));
        O2G_DUMP_INSTANCE(O2G_X)
#undef O2G_X
        jsonKey(out, first, "gateName");
        const char* gn = gateName(static_cast<Gate>(inst->gate));
        jsonString(out, gn, std::strlen(gn));
        out += '}';
    } else {
        out += "null";
    }
    out += ",\"device\":";
    if (dev) {
        out += '{';
        first = true;
#define O2G_X(f) jsonField(out, first, #f, static_cast<uint64_t>(dev->f));
        O2G_DUMP_DEVICE(O2G_X)
#undef O2G_X
        jsonKey(out, first, "gateName");
        const char* gn = gateName(static_cast<Gate>(dev->gate));
        jsonString(out, gn, std::strlen(gn));
        jsonKey(out, first, "routeStateName");
        const char* rn = routeStateName(dev->routeState);
        jsonString(out, rn, std::strlen(rn));
        jsonKey(out, first, "routeNote");
        jsonString(out, dev->routeNote, sizeof dev->routeNote);
        jsonKey(out, first, "twinNote");
        jsonString(out, dev->twinNote, sizeof dev->twinNote);
        if (handoff) jsonHandoff(out, first, *handoff);
        if (hist) jsonRouteHistory(out, first, *hist);
        if (content) jsonContent(out, first, *content);
        if (frames) jsonFrames(out, first, *frames);
        out += '}';
    } else {
        out += "null";
    }
    if (commit) {
        out += ",\"build\":{\"commit\":";
        jsonString(out, commit, std::strlen(commit));
        out += '}';
    }
    out += '}';
    return out;
}

// snprintf-style copy: returns the full length (without the NUL); writes at
// most size-1 bytes and a NUL when size > 0.
inline size_t copyOut(const std::string& s, char* buf, size_t size) {
    if (buf && size) {
        size_t k = s.size() < size - 1 ? s.size() : size - 1;
        std::memcpy(buf, s.data(), k);
        buf[k] = 0;
    }
    return s.size();
}

}  // namespace o2g::layer
