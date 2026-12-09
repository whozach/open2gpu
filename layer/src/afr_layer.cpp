// Open2GPU implicit Vulkan layer (P5). SPDX-License-Identifier: MIT
//
// See docs/p5-vulkan-layer.md for the design and layer/README.md for how to
// load and turn off the layer. What this version does:
// - loader interface version 2: the only exported Vulkan symbol is
//   vkNegotiateLoaderLayerInterfaceVersion; the entry points reach the loader
//   through the negotiate struct, so no symbol lookup in the game's process
//   can bind to this library by name;
// - vkCreateInstance / vkCreateDevice read the next layer's entry points from
//   the loader's chain info, advance the chain, call down once and fill a
//   dispatch table (dispatch.h). The layer never creates an instance or a
//   device of its own;
// - with the gate on (gate.h: OPEN2GPU_AFR=1 and OPEN2GPU_AFR_TEST_HOOKS=1,
//   not disabled, engine not DXVK/vkd3d) it hooks queue retrieval, queue
//   submission, the swapchain calls and present. The hooks only record (twin
//   device plan, AFR routing decision, swapchain images) and call down with
//   the same arguments, returning the driver's result;
// - otherwise, and for every other command, the next layer's pointer is
//   returned unchanged: pure pass-through;
// - OPEN2GPU_LOG=1 writes "O2G:" lines (start, device, end) to stderr and to
//   OPEN2GPU_LOG_FILE when set; =2 also times presents (on a device without
//   the hooks that is one hook on vkQueuePresentKHR). Unset: nothing is
//   written and no hook is added (src/log_line.h, layer/README.md).
#include "afr_layer.h"
#include "chain_copy.h"
#include "dispatch.h"
#include "gate.h"
#include "image_link.h"
#include "json_dump.h"
#include "log_line.h"
#include "real_twin_gate.h"
#include "route_history.h"
#include "source_commit.h"
#include "link/frame_link.h"
#include "link/host_relay.h"
#include "platform/host_memory.h"
#include "vk/check.h"
#include "routing.h"
#include "sem_handoff.h"
#include "submit_plan.h"
#include "twin_content.h"
#include "frame_track.h"
#include "vk_cmd_list.h"
#include "swapchain_book.h"
#include "twin_plan.h"

#include <vulkan/vk_layer.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <ctime>
#include <fcntl.h>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iterator>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <type_traits>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#if defined(_WIN32)
// Exported through src/exports.def (the same list as src/exports.map): a
// dllexport here would be added to vk_layer.h's own declaration of
// vkNegotiateLoaderLayerInterfaceVersion.
#define O2G_LAYER_EXPORT extern "C"
#else
#define O2G_LAYER_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace {

using namespace o2g::layer;

// Dispatchable handles start with the loader's dispatch pointer. Objects that
// belong to one instance (physical devices) or one device (queues, command
// buffers) share it, so it is the key for per-instance and per-device data.
using Key = void*;
inline Key keyOf(const void* handle) { return *static_cast<void* const*>(handle); }

// Non-dispatchable handles are pointers on 64-bit builds, integers otherwise.
template <typename H>
uint64_t h64(H h) {
    if constexpr (std::is_pointer_v<H>)
        return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(h));
    else
        return static_cast<uint64_t>(h);
}

struct InstanceState {
    VkInstance instance = VK_NULL_HANDLE;
    InstanceDispatch next;
    Gate gate = Gate::OffNoEnv;
    uint32_t apiVersion = VK_API_VERSION_1_0;  // the game's, from its application info
    // The loader's callbacks for a device the layer creates itself.
    PFN_vkLayerCreateDevice layerCreateDevice = nullptr;
    PFN_vkLayerDestroyDevice layerDestroyDevice = nullptr;
    // OPEN2GPU_LOG at vkCreateInstance (src/log_line.h)
    LogLevel log = LogLevel::Off;
    uint64_t logId = 0;    // this instance's number in the lines
    uint64_t startNs = 0;  // CPU clock at vkCreateInstance
    // What the game sees of the GPU list (gate on only).
    std::mutex m;
    O2gAfrInstanceInfo seen{};
};

// The layer's own device on the second GPU (only with the gate on, only on
// the test driver unless built with O2G_LAYER_ALLOW_REAL_TWIN and allowed at
// run time, see real_twin_gate.h).
struct TwinDevice {
    VkDevice device = VK_NULL_HANDLE;
    PFN_vkGetDeviceProcAddr gdpa = nullptr;
    PFN_vkDestroyDevice destroy = nullptr;
    PFN_vkLayerDestroyDevice layerDestroy = nullptr;
    VkQueue queue = VK_NULL_HANDLE;
    bool queueReady = false;  // dispatch pointer set through the loader's callback
    std::string note;
};

// One-shot binary semaphores for sync_fd hand-offs between the GPUs. One
// whose import may still be waited is reused only once `counter` reached the
// value of the batch that waits it.
struct SemPool {
    std::vector<VkSemaphore> free;
    std::deque<std::pair<VkSemaphore, uint64_t>> busy;  // (semaphore, reusable at counter >= value)
    std::vector<VkSemaphore> all;                       // every semaphore made, for teardown
};

// Lost: a submit on GPU0 failed with an error that is not out-of-memory (in practice
// VK_ERROR_DEVICE_LOST): no more routing, every later call goes down unchanged.
enum class RouteState : uint32_t { Off = 0, On = 1, Gpu0Only = 2, Lost = 3 };

// AFR submission routing for one game device (src/submit_plan.h). Only with
// the gate on, a live twin, the link's extensions on both devices, timeline
// semaphores enabled by the game and a spare queue for the order lane.
struct Route {
    std::atomic<RouteState> state{RouteState::Off};  // changed under `submit` (setRoute); read without it to pick the path
    RouteHistory hist;                    // every change of `state` (under `submit`; src/route_history.h)
    std::atomic<uint64_t> presents{0};    // presents seen: the frame a change happened in
    std::string note = "off";
    // set up at vkCreateDevice
    bool orderQueueAdded = false;
    uint32_t family = 0;              // the routed queue family (the twin's queue is in it too)
    uint32_t orderIndex = 0;          // the order queue: (family, orderIndex) on the game's device
    VkQueue orderQueue = VK_NULL_HANDLE;
    VkQueue gameQueue = VK_NULL_HANDLE;  // the routed game queue (the first one the game submits to)
    DeviceDispatch twin;                 // the twin device's commands
    VkSemaphore done0 = VK_NULL_HANDLE, twinSeen = VK_NULL_HANDLE, twinDone = VK_NULL_HANDLE;
    SemPool bridgeSrc, bridgeDst, handSrc, handDst;  // game, twin, twin, game
    // the host-relay hand-off (src/sem_handoff.h, HostRelay): one timeline per side and direction,
    // valued by the plan's marker numbers (bridge number GPU0 -> GPU1, GPU1 batch number GPU1 -> GPU0)
    VkSemaphore relayOut0 = VK_NULL_HANDLE, relayIn1 = VK_NULL_HANDLE;  // game, twin
    VkSemaphore relayOut1 = VK_NULL_HANDLE, relayIn0 = VK_NULL_HANDLE;  // twin, game
    std::unique_ptr<o2g::link::HostRelay> relay;  // also carries the present path's link hand-offs
    uint64_t relayPostFailed = 0;                 // posts refused (relay stopped): the plan fell back
    SubmitPlanner planner;
    std::mutex submit;  // one routed submission at a time (the game syncs its queue; this covers the order lane)
    // twin command buffers (guarded by DeviceState::m)
    std::unordered_map<uint64_t, VkCommandPool> twinPools;  // game pool -> twin pool
    struct TwinCmd {
        VkCommandBuffer twin;
        uint64_t pool;
        bool ok;          // begin/end mirrored without error (content switch: and every command recorded again)
        std::string why;  // content switch: the first command that blocked it since its begin
        uint64_t gen = 0; // recordings begun or reset (a catch-up needs the recording it saw at submit)
        CmdUses uses;     // content switch: what its recording does to images (src/frame_track.h)
    };
    std::unordered_map<uint64_t, TwinCmd> twinCmds;  // game command buffer -> twin
    std::unordered_set<uint64_t> acquired;            // acquire semaphores not waited yet
    uint64_t twinSubmitted = 0;  // last GPU1 batch number the twin's queue took
    uint64_t done0Submitted = 0;     // highest done0 value a submitted batch signals (teardown waits it)
    uint64_t twinSeenSubmitted = 0;  // highest twinSeen value a submitted relay signals
    // present path (under `submit`)
    struct SwapTwin {
        std::unique_ptr<ImageLink> link;    // GPU1 -> GPU0 for this swapchain's images (core/link FrameLink)
        VkExtent2D extent{};
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkImageUsageFlags usage = 0;        // the game's usage (the stand-ins add transfer source)
        uint32_t layers = 1;
        std::vector<VkImage> images;        // the game's swapchain images (GPU0)
        std::vector<VkImage> twins;         // stand-ins on GPU1, where a GPU1 frame renders
        std::vector<VkDeviceMemory> memory;
        std::vector<VkSemaphore> ready;     // per image: the present waits this (GPU0, binary)
        uint64_t lastLink = 0;              // last link value into this swapchain
        uint64_t lastPresent = 0;           // presentTl value of its last crossed present
    };
    VkSemaphore presentTl = VK_NULL_HANDLE;  // GPU0 timeline: crossed presents ready (the presenter's own)
    uint64_t presentsCrossed = 0;
    VkSemaphore gateTl = VK_NULL_HANDLE;  // GPU0 timeline: acquires no submit waited, waited before a copy-in
    uint64_t gates = 0;
    std::unordered_map<uint64_t, SwapTwin> swaps;
    bool frameGpu1 = false;  // the current frame's submits ran on GPU1
    // per-frame routing (src/frame_track.h; under `submit`)
    int8_t frameGpu = -1;    // the current frame's GPU (-1: no routed submit yet)
    bool frameSplit = false; // the current frame could not be caught up
    std::vector<std::pair<uint64_t, uint64_t>> frameGpu1Only;  // (game command buffer, gen) that ran on GPU1 only
    uint64_t framesGpu1 = 0, framesMoved = 0, framesSplit = 0, submitsHeld = 0, cmdBuffersCaughtUp = 0,
             broadcasts = 0, warmupBroadcasts = 0, staleGpu1 = 0, staleGpu0 = 0;
    uint64_t crossings = 0, crossSkipped = 0, linkCopies = 0, linkReuses = 0;
    // acquire semaphores not waited yet -> (swapchain, image) (guarded by DeviceState::m)
    std::unordered_map<uint64_t, std::pair<uint64_t, uint32_t>> acquiredImage;
    // counters (under `submit`)
    uint64_t routedGpu0 = 0, routedGpu1 = 0, bridges = 0, handoffs = 0, acquireMoved = 0, fallbacks = 0,
             otherQueueSubmits = 0;
    // the last emitPlan ran the game's batches on the order lane (GPU0) and the twin's lane never
    // went: that call's work went to GPU0 only, whatever the plan said (under `submit`)
    bool replayedOnGpu0 = false;
};

// ---- every vkCmd* of the headers, by number (src/vk_cmd_list.h) -----------------------
enum CmdId : uint32_t {
#define O2G_X(n) kCmd_##n,
    O2G_VK_CMDS(O2G_X)
#undef O2G_X
        kCmdCount
};
static_assert(kCmdCount <= 512, "more vkCmd* than DeviceState::cmdNext holds");
#ifdef O2G_VK_CMDS_GENERATED
static_assert(kCmdCount == O2G_VK_CMDS_GENERATED && kCmdCount > 100, "the generated vkCmd* list");
#endif
const char* const kCmdNames[] = {
#define O2G_X(n) #n,
    O2G_VK_CMDS(O2G_X)
#undef O2G_X
};
int32_t cmdIdOf(const char* name) {
    for (uint32_t i = 0; i < kCmdCount; ++i)
        if (!std::strcmp(kCmdNames[i], name)) return static_cast<int32_t>(i);
    return -1;
}

// Every change of the route state goes through here (the caller holds
// `submit`, or the device is not published yet), so the history sees it.
void setRoute(Route& rt, RouteState s) {
    rt.state = s;
    rt.hist.set(static_cast<uint32_t>(s), rt.presents.load(std::memory_order_relaxed));
}

// Plan markers for the hand-offs (never real handles).
constexpr uint64_t kHandOut1 = 1, kHandIn0 = 2, kHandOut0 = 3, kHandIn1 = 4;

struct DeviceState {
    VkDevice device = VK_NULL_HANDLE;
    DeviceDispatch next;
    bool active = false;
    Gate gate = Gate::OffNoEnv;
    bool timePresents = false;  // OPEN2GPU_LOG=2 on a device without the hooks: the timing hook on present
    std::mutex m;  // guards everything below
    RoutingTable routing;
    SwapchainBook book;
    std::unordered_map<uint64_t, std::pair<uint32_t, uint32_t>> queues;  // queue -> (family, index)
    TwinPlan twin;
    uint32_t physicalDeviceCount = 0;
    std::vector<VkPhysicalDevice> physicalDevices;  // as the layer below lists them
    bool twinOnTestDriver = false;                  // both GPUs report the test driver's vendor ID
    bool twinPermitted = false;                     // twinAllowed() at this vkCreateDevice
    std::string twinPermitNote;                     // why not (real GPU), see real_twin_gate.h
    GpuDesc gameGpu;                                // the game's GPU as the layer below reports it
    std::vector<std::string> gameExtAdded;          // link extensions added to the game's device
    bool linkExtOnGame = false;                     // the game's device has every link extension
    std::string gameNote;
    PFN_vkSetDeviceLoaderData setLoaderData = nullptr;
    TwinDevice twinDev;
    VkPhysicalDeviceMemoryProperties twinMemory{};  // the twin GPU's memory types (present path)
    // what the link (core/link FrameLink) needs to see both devices from below the layer
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice gamePd = VK_NULL_HANDLE;
    PFN_vkGetInstanceProcAddr nextGipa = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR surfaceCaps = nullptr;
    std::vector<std::string> gameEnabledExt;  // the extensions the game's device was created with
    bool sync2Added = false;                  // the layer turned synchronization2 on for the link
    Route route;
    // the content slice (OPEN2GPU_AFR_CONTENT=1, test driver only; src/twin_content.h), under m
    bool content = false;
    std::string d3d12Fence = "not queried";  // the gated D3D12_FENCE query (probeD3d12Fence)
    std::string contentNote;                        // why it is off; or the first command that blocked a twin
    std::string contentStop;                        // set: every twin command buffer is blocked from now on
    VkPhysicalDeviceMemoryProperties gameMemory{};  // the game GPU's memory types
    ContentBook mirror;                              // twin images, buffers and memory
    bool hostShare = false;                          // host-visible memory is shared by both devices (pages imported)
    VkDeviceSize hostAlign = 0;                      // the larger host import alignment of the two GPUs (whole pages)
    ContentTracker track;                            // which GPU holds each twin image's contents (frame_track.h)
    uint64_t cmdsReplayed = 0, cmdsBlocked = 0;
    std::array<std::atomic<PFN_vkVoidFunction>, 512> cmdNext{};  // the next layer's vkCmd*, by CmdId
};

std::shared_mutex gLock;
std::unordered_map<Key, std::shared_ptr<InstanceState>> gInstances;
std::unordered_map<Key, std::shared_ptr<DeviceState>> gDevices;

std::atomic<uint64_t> gInstancesCreated{0}, gActiveInstances{0}, gDevicesCreated{0}, gActiveDevices{0},
    gPresents{0};
std::mutex gTeardownLock;
std::atomic<uint64_t> gCmdGen{0};  // recordings of twin command buffers, numbered (never reused)
std::string gLastTeardown;  // the steps of the last device teardown with routing

// ---- the "O2G:" lines (OPEN2GPU_LOG; src/log_line.h) ------------------------------
// Process-wide counts for the end line. The hot paths touch only the result
// record (on a result other than VK_SUCCESS) and, with OPEN2GPU_LOG set, the
// present gaps; nothing allocates or calls the system there.
std::mutex gLogFileLock;                   // guards gLogFd's open, writes and close
int gLogFd = -1;                           // OPEN2GPU_LOG_FILE: opened at a start line, closed after the last end line
std::atomic<uint64_t> gLogInstances{0};    // instance numbers handed out in the lines
std::atomic<uint64_t> gLogDevices{0};      // device numbers
std::atomic<uint64_t> gLogLive{0};         // instances with logging on, not destroyed yet
std::atomic<uint64_t> gLogStartNs{0};      // the first logged vkCreateInstance (the end line at unload)
std::atomic<bool> gLogTiming{false};       // presents are timed (level 2, or level 1 on a hooked device)
ResultRecord gNotOk;                       // results other than VK_SUCCESS the layer handed back
std::atomic<uint64_t> gNotForwarded{0};    // calls answered without calling down (unknown handle, broken chain)
PresentGaps gGaps;
std::atomic<uint64_t> gSwapchains{0};      // vkCreateSwapchainKHR successes through the hook
// objects the layer created itself (all 0 in pure pass-through)
std::atomic<uint64_t> gOwnDevices{0}, gOwnSemaphores{0}, gOwnPools{0}, gOwnCmdBuffers{0}, gOwnImages{0},
    gOwnMemory{0}, gOwnLinks{0};
// what the layer changed in the game's vkCreateDevice (all 0 in pure pass-through)
std::atomic<uint64_t> gExtAdded{0}, gQueuesAdded{0}, gFeaturesAdded{0};

inline VkResult seen(VkResult r) {
    if (r != VK_SUCCESS) gNotOk.note(r);
    return r;
}
template <typename R>
inline R notForwarded(R r) {
    gNotForwarded.fetch_add(1, std::memory_order_relaxed);
    return r;
}
inline void notForwarded() { gNotForwarded.fetch_add(1, std::memory_order_relaxed); }

uint64_t nowNs() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);  // vDSO on Linux: no system call
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
}

void writeAll(int fd, const char* p, size_t n) {
    while (n) {
        const ssize_t w = ::write(fd, p, n);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return;
        p += w;
        n -= static_cast<size_t>(w);
    }
}
void emit(LogLine& line, bool closeFile = false) {
    size_t n = 0;
    const char* p = line.finish(&n);
    writeAll(2, p, n);
    std::lock_guard lk(gLogFileLock);
    if (gLogFd >= 0) writeAll(gLogFd, p, n);
    if (closeFile && gLogFd >= 0) {
        ::close(gLogFd);
        gLogFd = -1;
    }
}
// "opened", "failed" or "unset"; one file at a time (the one named when the
// first logged instance of a run was created)
const char* openLogFile() {
    const char* path = std::getenv("OPEN2GPU_LOG_FILE");
    if (!path || !*path) return "unset";
    std::lock_guard lk(gLogFileLock);
    if (gLogFd >= 0) return "opened";
#if defined(_WIN32)
    // not inherited by child processes, no CRLF translation
    gLogFd = ::open(path, O_WRONLY | O_CREAT | O_APPEND | O_NOINHERIT | O_BINARY, 0644);
#else
    gLogFd = ::open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
#endif
    return gLogFd >= 0 ? "opened" : "failed";
}

const char* hooksName(Gate g, LogLevel lv) {
    if (g == Gate::On) return "full";
    return lv == LogLevel::Presents ? "present" : "none";
}

// The counts of the end line, process-wide since the layer was loaded; the
// present times are milliseconds since the first logged vkCreateInstance.
void endFields(LogLine& l, const char* hooks) {
    const uint64_t startNs = gLogStartNs.load();
    const bool timed = gLogTiming.load();
    const uint64_t presents = gGaps.presents.load();
    const uint64_t first = gGaps.firstNs.load(), last = gGaps.lastNs.load();
    l.u("devices", gDevicesCreated.load());
    if (!std::strcmp(hooks, "none") && !timed)
        l.word("presents", "na");
    else
        l.u("presents", gPresents.load());
    l.u("presents_timed", presents);
    l.ms("present_first_ms", timed && first && first >= startNs, first - startNs);
    l.ms("present_last_ms", timed && last && last >= startNs, last - startNs);
    uint64_t med = 0, p99 = 0;
    const bool haveMed = gGaps.quantile(0.5, &med), haveP99 = gGaps.quantile(0.99, &p99);
    l.u("gaps", gGaps.gaps());
    l.ms("gap_median_ms", haveMed, med);
    l.ms("gap_p99_ms", haveP99, p99);
    l.ms("gap_max_ms", haveMed, gGaps.maxGapNs.load());
    if (!std::strcmp(hooks, "full"))
        l.u("swapchains", gSwapchains.load());
    else
        l.word("swapchains", "na");
    const uint64_t own = gOwnDevices + gOwnSemaphores + gOwnPools + gOwnCmdBuffers + gOwnImages + gOwnMemory + gOwnLinks;
    l.u("layer_objects", own);
    l.u("own_devices", gOwnDevices);
    l.u("own_semaphores", gOwnSemaphores);
    l.u("own_pools", gOwnPools);
    l.u("own_cmdbufs", gOwnCmdBuffers);
    l.u("own_images", gOwnImages);
    l.u("own_memory", gOwnMemory);
    l.u("own_links", gOwnLinks);
    l.u("ext_added", gExtAdded);
    l.u("queues_added", gQueuesAdded);
    l.u("features_added", gFeaturesAdded);
    l.u("not_ok", gNotOk.count.load());
    char names[64];
    gNotOk.names(names, sizeof names);
    l.word("not_ok_first", names);
    l.u("not_forwarded", gNotForwarded.load());
}

std::shared_ptr<InstanceState> findInstance(Key k) {
    std::shared_lock lk(gLock);
    auto it = gInstances.find(k);
    return it == gInstances.end() ? nullptr : it->second;
}
std::shared_ptr<DeviceState> findDevice(Key k) {
    std::shared_lock lk(gLock);
    auto it = gDevices.find(k);
    return it == gDevices.end() ? nullptr : it->second;
}

// ---- the content slice: twin command buffer state and twin objects (src/twin_content.h)
// A twin command buffer is "ok" only while every command the game recorded
// into its command buffer was recorded again on it. Anything else blocks it
// (and its frame stays on GPU0, the routing's fallback). The caller holds m.
void blockTwinLocked(DeviceState& d, VkCommandBuffer cb, const std::string& why) {
    auto it = d.route.twinCmds.find(h64(cb));
    if (it == d.route.twinCmds.end()) return;
    if (!it->second.ok) return;  // already blocked: the first reason stays
    d.cmdsBlocked++;
    it->second.why = why;
    it->second.ok = false;
    if (d.contentNote.rfind("on:", 0) == 0 && d.contentNote.find("; first block: ") == std::string::npos)
        d.contentNote += "; first block: " + why;
}
// The twin command buffer to record into, or null (none, or blocked). The caller holds m.
VkCommandBuffer okTwinLocked(DeviceState& d, VkCommandBuffer cb) {
    auto it = d.route.twinCmds.find(h64(cb));
    return it != d.route.twinCmds.end() && it->second.ok ? it->second.twin : VK_NULL_HANDLE;
}

// What a recording does to the twin images (src/frame_track.h), noted whether or not its
// twin is blocked: a GPU0-only run changes them too. Swapchain images are the link's. Under m.
void noteUseLocked(DeviceState& d, VkCommandBuffer cb, VkImage image, Use use) {
    if (!d.content || !d.mirror.images.count(h64(image))) return;
    auto it = d.route.twinCmds.find(h64(cb));
    if (it != d.route.twinCmds.end()) it->second.uses.uses.push_back({h64(image), use});
}
// The same for a buffer with a twin in device memory (shared host memory holds the same bytes
// on both GPUs, and a buffer without a twin is GPU0's alone). Under m.
void noteBufUseLocked(DeviceState& d, VkCommandBuffer cb, VkBuffer buffer, Use use) {
    if (!d.content || !d.mirror.tracked(h64(buffer))) return;
    auto it = d.route.twinCmds.find(h64(cb));
    if (it != d.route.twinCmds.end()) it->second.uses.uses.push_back({bufferKey(h64(buffer)), use});
}
// A write of [off, off+size) into a buffer: all of it, or part.
Use bufWriteUseLocked(const DeviceState& d, VkBuffer buffer, VkDeviceSize off, VkDeviceSize size) {
    return bufferWrite(d.mirror.bufferSize(h64(buffer)), off, size) == BufWrite::Whole ? Use::Write : Use::Modify;
}
void noteUnknownLocked(DeviceState& d, VkCommandBuffer cb) {
    auto it = d.route.twinCmds.find(h64(cb));
    if (it != d.route.twinCmds.end()) it->second.uses.unknownWrites = true;
}
// A clear writes every texel when one of its ranges covers all mip levels and layers.
Use clearUseLocked(const DeviceState& d, VkImage image, uint32_t n, const VkImageSubresourceRange* ranges) {
    auto it = d.mirror.images.find(h64(image));
    if (it == d.mirror.images.end() || !ranges) return Use::Modify;
    for (uint32_t i = 0; i < n; ++i) {
        const VkImageSubresourceRange& r = ranges[i];
        const bool mips = r.baseMipLevel == 0 && (r.levelCount == VK_REMAINING_MIP_LEVELS || r.levelCount >= it->second.levels);
        const bool layers =
            r.baseArrayLayer == 0 && (r.layerCount == VK_REMAINING_ARRAY_LAYERS || r.layerCount >= it->second.layers);
        if (mips && layers) return Use::Write;
    }
    return Use::Modify;
}

// The twin's images and memory the game did not free (vkDestroyDevice; the twin is idle). Under m.
void freeHostPages(void* base, VkDeviceSize bytes);
// Shared host pages the game did not free are returned in `pages`, to be unmapped after the
// game's device is gone (its allocations still import them until then).
void destroyContent(DeviceState& d, std::vector<std::pair<void*, VkDeviceSize>>& pages) {
    for (auto& [g, m] : d.mirror.memory)
        if (m.shared) pages.emplace_back(m.host, m.hostSize);
    if (d.twinDev.device) {
        for (auto& [g, i] : d.mirror.images)
            d.route.twin.DestroyImage(d.twinDev.device, reinterpret_cast<VkImage>(i.twin), nullptr);
        for (auto& [g, b] : d.mirror.buffers)
            d.route.twin.DestroyBuffer(d.twinDev.device, reinterpret_cast<VkBuffer>(b.twin), nullptr);
        for (auto& [g, m] : d.mirror.memory)
            d.route.twin.FreeMemory(d.twinDev.device, reinterpret_cast<VkDeviceMemory>(m.twin), nullptr);
    }
    d.mirror.images.clear();
    d.mirror.buffers.clear();
    d.mirror.memory.clear();
    d.mirror.swap.clear();
}

// The swapchain images' stand-ins on GPU1, for translation. Under m.
void refreshSwapTwins(DeviceState& d) {
    d.mirror.swap.clear();
    for (auto& [sc, st] : d.route.swaps)
        for (size_t i = 0; i < st.images.size() && i < st.twins.size(); ++i)
            if (st.twins[i]) d.mirror.swap[h64(st.images[i])] = h64(st.twins[i]);
}


Gate gateFor(const VkInstanceCreateInfo* ci) {
    GateInput in;
    in.afr = std::getenv("OPEN2GPU_AFR");
    in.disable = std::getenv("DISABLE_OPEN2GPU_AFR");
    in.testHooks = std::getenv("OPEN2GPU_AFR_TEST_HOOKS");
    in.engine = (ci && ci->pApplicationInfo) ? ci->pApplicationInfo->pEngineName : nullptr;
    return evaluateGate(in);
}

template <typename T>
const T* findLoaderStruct(const void* pNext, VkStructureType sType, VkLayerFunction function) {
    for (auto* s = static_cast<const VkBaseInStructure*>(pNext); s; s = s->pNext)
        if (s->sType == sType && reinterpret_cast<const T*>(s)->function == function)
            return reinterpret_cast<const T*>(s);
    return nullptr;
}

template <typename T>
T* findLinkInfo(const void* pNext, VkStructureType sType) {
    for (auto* s = static_cast<const VkBaseInStructure*>(pNext); s; s = s->pNext) {
        if (s->sType != sType) continue;
        auto* info = reinterpret_cast<T*>(const_cast<VkBaseInStructure*>(s));
        if (info->function == VK_LAYER_LINK_INFO) return info;
    }
    return nullptr;
}

#define FN(f) reinterpret_cast<PFN_vkVoidFunction>(f)

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetInstanceProcAddr(VkInstance instance, const char* pName);
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetDeviceProcAddr(VkDevice device, const char* pName);

// ---- instance ------------------------------------------------------------------
VKAPI_ATTR VkResult VKAPI_CALL CreateInstance(const VkInstanceCreateInfo* pCreateInfo,
                                              const VkAllocationCallbacks* pAllocator, VkInstance* pInstance) {
    auto* chain = findLinkInfo<VkLayerInstanceCreateInfo>(pCreateInfo ? pCreateInfo->pNext : nullptr,
                                                          VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO);
    if (!chain || !chain->u.pLayerInfo) return notForwarded(VK_ERROR_INITIALIZATION_FAILED);
    PFN_vkGetInstanceProcAddr nextGipa = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    auto nextCreate = reinterpret_cast<PFN_vkCreateInstance>(nextGipa(VK_NULL_HANDLE, "vkCreateInstance"));
    if (!nextCreate) return notForwarded(VK_ERROR_INITIALIZATION_FAILED);

    const LogLevel log = parseLogLevel(std::getenv("OPEN2GPU_LOG"));
    const uint64_t t0 = log != LogLevel::Off ? nowNs() : 0;
    chain->u.pLayerInfo = chain->u.pLayerInfo->pNext;  // the next layer reads its own link
    VkResult r = seen(nextCreate(pCreateInfo, pAllocator, pInstance));
    const Gate gate = gateFor(pCreateInfo);
    uint64_t logId = 0;
    if (log != LogLevel::Off) {
        // One start line per vkCreateInstance, written whatever the gate says.
        logId = ++gLogInstances;
        uint64_t zero = 0;
        gLogStartNs.compare_exchange_strong(zero, t0);
        const char* file = openLogFile();
        const VkApplicationInfo* app = pCreateInfo ? pCreateInfo->pApplicationInfo : nullptr;
        LogLine l;
        l.raw("O2G: start");
        l.u("inst", logId);
        l.u("pid", static_cast<uint64_t>(::getpid()));
        l.word("commit", O2G_SOURCE_COMMIT);
        l.text("gate", gateName(gate));
        l.u("log", static_cast<uint64_t>(log));
        l.word("log_file", file);
        l.text("app", app ? app->pApplicationName : nullptr);
        if (app) l.version("app_version", app->applicationVersion); else l.word("app_version", "none");
        l.text("engine", app ? app->pEngineName : nullptr);
        if (app) l.version("engine_version", app->engineVersion); else l.word("engine_version", "none");
        if (app && app->apiVersion) l.version("api", app->apiVersion); else l.word("api", "none");
        l.u("layer_interface", 2);
        l.u("instance_ext", pCreateInfo ? pCreateInfo->enabledExtensionCount : 0);
        l.word("hooks", hooksName(gate, log));
        char tmp[16];
        l.word("result", resultName(r, tmp));
        emit(l);
    }
    if (r != VK_SUCCESS) return r;

    auto s = std::make_shared<InstanceState>();
    s->instance = *pInstance;
    s->next.fill(*pInstance, nextGipa);
    s->gate = gate;
    s->log = log;
    s->logId = logId;
    s->startNs = t0;
    if (log != LogLevel::Off) gLogLive++;
    if (log == LogLevel::Presents || (log != LogLevel::Off && gate == Gate::On)) gLogTiming = true;
    if (pCreateInfo->pApplicationInfo && pCreateInfo->pApplicationInfo->apiVersion)
        s->apiVersion = pCreateInfo->pApplicationInfo->apiVersion;
    if (auto* cb = findLoaderStruct<VkLayerInstanceCreateInfo>(
            pCreateInfo->pNext, VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO, VK_LOADER_LAYER_CREATE_DEVICE_CALLBACK)) {
        s->layerCreateDevice = cb->u.layerDevice.pfnLayerCreateDevice;
        s->layerDestroyDevice = cb->u.layerDevice.pfnLayerDestroyDevice;
    }
    {
        std::unique_lock lk(gLock);
        gInstances[keyOf(*pInstance)] = s;
    }
    gInstancesCreated++;
    if (s->gate == Gate::On) gActiveInstances++;
    return VK_SUCCESS;
}

// ---- the GPU list the game sees (gate on only) -----------------------------------
template <typename T>
VkResult fillOut(const std::vector<T>& v, uint32_t* pCount, T* pOut) {
    if (!pOut) {
        *pCount = static_cast<uint32_t>(v.size());
        return VK_SUCCESS;
    }
    uint32_t k = *pCount < v.size() ? *pCount : static_cast<uint32_t>(v.size());
    for (uint32_t i = 0; i < k; ++i) pOut[i] = v[i];
    *pCount = k;
    return k < v.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

// The list below the layer and the visible part of it (twin_plan.h).
VkResult listGpus(const InstanceState& s, std::vector<VkPhysicalDevice>& all, std::vector<VkPhysicalDevice>& visible) {
    const InstanceDispatch& n = s.next;
    VkResult r;
    do {
        uint32_t count = 0;
        r = n.EnumeratePhysicalDevices(s.instance, &count, nullptr);
        if (r < 0) return r;
        all.resize(count);
        if (count) r = n.EnumeratePhysicalDevices(s.instance, &count, all.data());
        if (r < 0) return r;
        all.resize(count);
    } while (r == VK_INCOMPLETE);
    std::vector<GpuDesc> gpus(all.size());
    for (size_t i = 0; i < all.size(); ++i) {
        VkPhysicalDeviceProperties p{};
        n.GetPhysicalDeviceProperties(all[i], &p);
        gpus[i].vendorID = p.vendorID;
        gpus[i].deviceID = p.deviceID;
    }
    visible.clear();
    for (uint32_t i : visibleGpus(gpus)) visible.push_back(all[i]);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL EnumeratePhysicalDevices(VkInstance instance, uint32_t* pCount,
                                                        VkPhysicalDevice* pDevices) {
    auto s = findInstance(keyOf(instance));
    if (!s || !pCount) return notForwarded(VK_ERROR_INITIALIZATION_FAILED);
    std::vector<VkPhysicalDevice> all, visible;
    VkResult r = listGpus(*s, all, visible);
    if (r < 0) return r;
    {
        std::lock_guard lk(s->m);
        s->seen.enumerateCalls++;
        s->seen.gpusBelow = static_cast<uint32_t>(all.size());
        s->seen.gpusShown = static_cast<uint32_t>(visible.size());
    }
    return fillOut(visible, pCount, pDevices);
}

VkResult enumerateGroups(VkInstance instance, uint32_t* pCount, VkPhysicalDeviceGroupProperties* pGroups,
                         bool khr) {
    auto s = findInstance(keyOf(instance));
    if (!s || !pCount) return notForwarded(VK_ERROR_INITIALIZATION_FAILED);
    auto next = khr ? s->next.EnumeratePhysicalDeviceGroupsKHR : s->next.EnumeratePhysicalDeviceGroups;
    std::vector<VkPhysicalDeviceGroupProperties> below;
    VkResult r;
    do {
        uint32_t count = 0;
        r = next(instance, &count, nullptr);
        if (r < 0) return r;
        VkPhysicalDeviceGroupProperties blank{};
        blank.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES;
        below.assign(count, blank);
        if (count) r = next(instance, &count, below.data());
        if (r < 0) return r;
        below.resize(count);
    } while (r == VK_INCOMPLETE);
    std::vector<VkPhysicalDevice> all, visible;
    r = listGpus(*s, all, visible);
    if (r < 0) return r;
    // Keep the visible members of each group; a group left empty is dropped.
    std::vector<VkPhysicalDeviceGroupProperties> shown;
    for (const auto& g : below) {
        VkPhysicalDeviceGroupProperties k = g;
        k.physicalDeviceCount = 0;
        for (uint32_t i = 0; i < g.physicalDeviceCount; ++i)
            for (VkPhysicalDevice v : visible)
                if (g.physicalDevices[i] == v) k.physicalDevices[k.physicalDeviceCount++] = v;
        if (k.physicalDeviceCount == 0) continue;
        if (k.physicalDeviceCount != g.physicalDeviceCount) k.subsetAllocation = VK_FALSE;
        shown.push_back(k);
    }
    {
        std::lock_guard lk(s->m);
        s->seen.groupCalls++;
        s->seen.groupsBelow = static_cast<uint32_t>(below.size());
        s->seen.groupsShown = static_cast<uint32_t>(shown.size());
    }
    if (!pGroups) {
        *pCount = static_cast<uint32_t>(shown.size());
        return VK_SUCCESS;
    }
    uint32_t k = *pCount < shown.size() ? *pCount : static_cast<uint32_t>(shown.size());
    for (uint32_t i = 0; i < k; ++i) {  // keep the caller's sType and pNext
        pGroups[i].physicalDeviceCount = shown[i].physicalDeviceCount;
        std::memcpy(pGroups[i].physicalDevices, shown[i].physicalDevices, sizeof shown[i].physicalDevices);
        pGroups[i].subsetAllocation = shown[i].subsetAllocation;
    }
    *pCount = k;
    return k < shown.size() ? VK_INCOMPLETE : VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL EnumeratePhysicalDeviceGroups(VkInstance instance, uint32_t* pCount,
                                                             VkPhysicalDeviceGroupProperties* pGroups) {
    return enumerateGroups(instance, pCount, pGroups, false);
}
VKAPI_ATTR VkResult VKAPI_CALL EnumeratePhysicalDeviceGroupsKHR(VkInstance instance, uint32_t* pCount,
                                                                VkPhysicalDeviceGroupProperties* pGroups) {
    return enumerateGroups(instance, pCount, pGroups, true);
}

VKAPI_ATTR void VKAPI_CALL DestroyInstance(VkInstance instance, const VkAllocationCallbacks* pAllocator) {
    if (!instance) return;
    std::shared_ptr<InstanceState> s;
    {
        std::unique_lock lk(gLock);
        auto it = gInstances.find(keyOf(instance));
        if (it == gInstances.end()) return notForwarded();
        s = it->second;
        gInstances.erase(it);
    }
    if (s->gate == Gate::On) gActiveInstances--;
    if (s->next.DestroyInstance) s->next.DestroyInstance(instance, pAllocator);
    if (s->log != LogLevel::Off) {
        const bool last = --gLogLive == 0;
        LogLine l;
        l.raw("O2G: end");
        l.u("inst", s->logId);
        l.word("reason", "destroy");
        l.word("scope", "process");
        l.word("hooks", hooksName(s->gate, s->log));
        l.ms("run_ms", true, nowNs() - s->startNs);
        endFields(l, hooksName(s->gate, s->log));
        emit(l, last);  // the file closes with the last logged instance
    }
}

// Unloaded with a logged instance still alive (the game exited without
// vkDestroyInstance): one end line from the counters alone.
__attribute__((destructor)) void logAtUnload() {
    if (gLogLive.load() == 0) return;
    LogLine l;
    l.raw("O2G: end");
    l.word("inst", "all");
    l.word("reason", "unload");
    l.word("scope", "process");
    l.u("live_instances", gLogLive.load());
    const uint64_t t0 = gLogStartNs.load();
    l.ms("run_ms", true, nowNs() - t0);
    endFields(l, gLogTiming.load() ? "present" : "none");
    emit(l);
}

// The twin plan: read-only queries of the GPUs below; nothing is created.
void planTwinFor(const InstanceState& inst, VkPhysicalDevice gamePd, const VkDeviceCreateInfo* ci,
                 DeviceState& d) {
    const InstanceDispatch& n = inst.next;
    if (!n.EnumeratePhysicalDevices || !n.GetPhysicalDeviceProperties || !n.EnumerateDeviceExtensionProperties) {
        d.twin.note = "instance lacks the query commands";
        return;
    }
    uint32_t count = 0;
    if (n.EnumeratePhysicalDevices(inst.instance, &count, nullptr) != VK_SUCCESS) return;
    std::vector<VkPhysicalDevice> pds(count);
    if (count && n.EnumeratePhysicalDevices(inst.instance, &count, pds.data()) < 0) return;
    pds.resize(count);
    d.physicalDeviceCount = count;
    d.physicalDevices = pds;
    std::vector<GpuDesc> gpus(count);
    uint32_t gameIndex = UINT32_MAX;
    for (uint32_t i = 0; i < count; ++i) {
        if (pds[i] == gamePd) gameIndex = i;
        VkPhysicalDeviceProperties p{};
        n.GetPhysicalDeviceProperties(pds[i], &p);
        gpus[i].vendorID = p.vendorID;
        gpus[i].deviceID = p.deviceID;
        gpus[i].name = p.deviceName;
        uint32_t ne = 0;
        if (n.EnumerateDeviceExtensionProperties(pds[i], nullptr, &ne, nullptr) != VK_SUCCESS) continue;
        std::vector<VkExtensionProperties> ext(ne);
        if (ne && n.EnumerateDeviceExtensionProperties(pds[i], nullptr, &ne, ext.data()) < 0) continue;
        for (uint32_t e = 0; e < ne; ++e) gpus[i].extensions.emplace_back(ext[e].extensionName);
    }
    std::vector<std::string> gameExt;
    for (uint32_t e = 0; ci && e < ci->enabledExtensionCount; ++e)
        if (ci->ppEnabledExtensionNames[e]) gameExt.emplace_back(ci->ppEnabledExtensionNames[e]);
    d.twin = planTwin(gpus, gameIndex, gameExt);
    if (gameIndex < count) d.gameGpu = gpus[gameIndex];
    d.twinOnTestDriver = d.twin.twinIndex < count && gameIndex < count &&
                         gpus[gameIndex].vendorID == kTestDriverVendorID &&
                         gpus[d.twin.twinIndex].vendorID == kTestDriverVendorID;
}

// Twin device and link extensions: always on the test driver; on a real GPU
// only when the build lifts the lock and the run-time switches allow it
// (real_twin_gate.h: an OK file, no stop flag). Decided once per
// vkCreateDevice; `note` says why not.
#ifdef O2G_LAYER_ALLOW_REAL_TWIN
constexpr bool kBuildAllowsRealTwin = true;
#else
constexpr bool kBuildAllowsRealTwin = false;
#endif

PathKind pathKind(const std::string& p) {
    struct stat st {};
    if (stat(p.c_str(), &st) != 0) return errno == ENOENT || errno == ENOTDIR ? PathKind::Missing : PathKind::Other;
    return S_ISREG(st.st_mode) ? PathKind::File : PathKind::Other;
}

bool twinAllowed(const DeviceState& d, std::string& note) {
    if (d.twinOnTestDriver) return true;
    RealTwinVerdict v = realTwinGate(kBuildAllowsRealTwin, std::getenv(kRealOkFileEnv), std::getenv(kRealStopFileEnv),
                                     pathKind);
    note = v.note;
    return v.allowed;
}

// Create the twin through the loader's layer-device callback: the loader
// builds the chain below this layer for it, so the twin is a normal loader
// device the layer owns. Its queue gets its dispatch pointer through the
// loader's data callback (no trampoline sets it, since the game never sees
// it). Any failure leaves the game's device as it is and no twin.
void createTwin(const InstanceState& inst, const VkDeviceCreateInfo* gameCi, DeviceState& d) {
    TwinDevice& t = d.twinDev;
    if (!d.twin.planned) return;
    if (!d.twinPermitted) {
        t.note = d.twinPermitNote;
        return;
    }
    if (!d.linkExtOnGame) {
        t.note = "not created: the game's device lacks the link's extensions";
        return;
    }
    if (!inst.layerCreateDevice || !inst.layerDestroyDevice) {
        t.note = "not created: the loader offers no layer device callback";
        return;
    }
    ChainCopy chain;
    std::string why;
    if (!chain.copy(gameCi->pNext, &why)) {
        t.note = "not created: " + why;
        return;
    }
    std::vector<const char*> ext;
    for (const std::string& e : d.twin.requested) ext.push_back(e.c_str());
    VkDeviceCreateInfo ci = *gameCi;
    ci.pNext = chain.head();
    // the link records synchronization2 commands on the twin as on the game's device
    VkPhysicalDeviceSynchronization2Features sync2{};
    sync2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES;
    sync2.synchronization2 = VK_TRUE;
    if (d.sync2Added) {
        sync2.pNext = const_cast<void*>(chain.head());
        ci.pNext = &sync2;
    }
    ci.enabledLayerCount = 0;
    ci.ppEnabledLayerNames = nullptr;
    ci.enabledExtensionCount = static_cast<uint32_t>(ext.size());
    ci.ppEnabledExtensionNames = ext.data();
    VkDevice twin = VK_NULL_HANDLE;
    PFN_vkGetDeviceProcAddr gdpa = nullptr;
    // The layer's own device: no game allocator.
    VkResult r = inst.layerCreateDevice(inst.instance, d.physicalDevices[d.twin.twinIndex], &ci, nullptr, &twin,
                                        GetInstanceProcAddr, &gdpa);
    if (r == VK_SUCCESS && twin != VK_NULL_HANDLE) gOwnDevices++;
    if (r != VK_SUCCESS || twin == VK_NULL_HANDLE) {
        t.note = "creation failed (VkResult " + std::to_string(r) + ")";
        return;
    }
    t.device = twin;
    t.gdpa = gdpa;
    if (inst.next.GetPhysicalDeviceMemoryProperties)
        inst.next.GetPhysicalDeviceMemoryProperties(d.physicalDevices[d.twin.twinIndex], &d.twinMemory);
    t.layerDestroy = inst.layerDestroyDevice;
    t.destroy = gdpa ? reinterpret_cast<PFN_vkDestroyDevice>(gdpa(twin, "vkDestroyDevice")) : nullptr;
    d.twin.created = true;
    auto getQueue = gdpa ? reinterpret_cast<PFN_vkGetDeviceQueue>(gdpa(twin, "vkGetDeviceQueue")) : nullptr;
    uint32_t family = gameCi->queueCreateInfoCount ? gameCi->pQueueCreateInfos[0].queueFamilyIndex : 0;
    if (getQueue) getQueue(twin, family, 0, &t.queue);
    if (!t.queue) {
        t.note = "created, no queue";
    } else if (!d.setLoaderData) {
        t.note = "created, queue dispatch not set: no loader data callback";
    } else {
        t.queueReady = d.setLoaderData(twin, t.queue) == VK_SUCCESS;
        t.note = t.queueReady ? "created on GPU index " + std::to_string(d.twin.twinIndex)
                              : "created, setting the queue's dispatch failed";
    }
}

// The twin's work is waited for first (shutdownPresentPath, teardownRoute).
void destroyTwin(DeviceState& d) {
    TwinDevice& t = d.twinDev;
    if (!t.device) return;
    if (t.layerDestroy && t.destroy) t.layerDestroy(t.device, nullptr, t.destroy);
    t.device = VK_NULL_HANDLE;
    t.queue = VK_NULL_HANDLE;
}

// ---- routing set-up and teardown (src/submit_plan.h) -------------------------------
bool timelineEnabled(const VkDeviceCreateInfo* ci) {
    for (auto* s = static_cast<const VkBaseInStructure*>(ci->pNext); s; s = s->pNext) {
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES &&
            reinterpret_cast<const VkPhysicalDeviceVulkan12Features*>(s)->timelineSemaphore)
            return true;
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES &&
            reinterpret_cast<const VkPhysicalDeviceTimelineSemaphoreFeatures*>(s)->timelineSemaphore)
            return true;
    }
    return false;
}

// The link (core/link FrameLink) records synchronization2 commands on both
// devices. Enabled by the game already, or the layer adds the feature struct
// (Vulkan 1.3, both GPUs support it). Otherwise `why` says why not.
enum class Sync2 { Enabled, Add, No };
Sync2 sync2For(const InstanceState& inst, const DeviceState& d, VkPhysicalDevice pd, const VkDeviceCreateInfo* ci,
               std::string& why) {
    for (auto* s = static_cast<const VkBaseInStructure*>(ci->pNext); s; s = s->pNext) {
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES) {
            if (reinterpret_cast<const VkPhysicalDeviceVulkan13Features*>(s)->synchronization2) return Sync2::Enabled;
            why = "off: the game's Vulkan 1.3 features leave synchronization2 off";  // its struct is not changed
            return Sync2::No;
        }
        if (s->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES) {
            if (reinterpret_cast<const VkPhysicalDeviceSynchronization2Features*>(s)->synchronization2)
                return Sync2::Enabled;
            why = "off: the game's device turns synchronization2 off";
            return Sync2::No;
        }
    }
    auto atLeast13 = [](uint32_t v) {
        return VK_API_VERSION_MAJOR(v) > 1 || (VK_API_VERSION_MAJOR(v) == 1 && VK_API_VERSION_MINOR(v) >= 3);
    };
    if (!inst.next.GetPhysicalDeviceFeatures2 || !inst.next.GetPhysicalDeviceProperties) {
        why = "off: no feature query below the layer";
        return Sync2::No;
    }
    for (VkPhysicalDevice p : {pd, d.physicalDevices[d.twin.twinIndex]}) {
        VkPhysicalDeviceProperties props{};
        inst.next.GetPhysicalDeviceProperties(p, &props);
        VkPhysicalDeviceSynchronization2Features s2{};
        s2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES;
        VkPhysicalDeviceFeatures2 f{};
        f.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        f.pNext = &s2;
        inst.next.GetPhysicalDeviceFeatures2(p, &f);
        if (!atLeast13(inst.apiVersion) || !atLeast13(props.apiVersion) || !s2.synchronization2) {
            why = "off: the link needs Vulkan 1.3 with synchronization2 on both GPUs";
            return Sync2::No;
        }
    }
    return Sync2::Add;
}

// The order lane needs one more queue in the routed family (the family of
// the game's first queue, where the twin's queue is too). Fills `infos` with
// the game's queue list plus that queue.
bool planOrderQueue(const InstanceState& inst, VkPhysicalDevice pd, const VkDeviceCreateInfo* ci, DeviceState& d,
                    std::vector<VkDeviceQueueCreateInfo>& infos, std::vector<float>& prios) {
    Route& rt = d.route;
    if (!timelineEnabled(ci)) {
        rt.note = "off: the game's device does not enable timeline semaphores";
        return false;
    }
    const std::string noHandoff = handoffBlocker(kHandoffBackend, d.twin.requested);
    if (!noHandoff.empty()) {
        rt.note = "off: " + noHandoff;
        return false;
    }
    if (!ci->queueCreateInfoCount || !inst.next.GetPhysicalDeviceQueueFamilyProperties) {
        rt.note = "off: no queue family information";
        return false;
    }
    uint32_t n = 0;
    inst.next.GetPhysicalDeviceQueueFamilyProperties(pd, &n, nullptr);
    std::vector<VkQueueFamilyProperties> props(n);
    inst.next.GetPhysicalDeviceQueueFamilyProperties(pd, &n, props.data());
    uint32_t fam = ci->pQueueCreateInfos[0].queueFamilyIndex;
    if (fam >= n) {
        rt.note = "off: unknown queue family";
        return false;
    }
    infos.assign(ci->pQueueCreateInfos, ci->pQueueCreateInfos + ci->queueCreateInfoCount);
    for (VkDeviceQueueCreateInfo& q : infos) {
        if (q.queueFamilyIndex != fam) continue;
        if (q.flags || q.queueCount >= props[fam].queueCount || !q.pQueuePriorities) {
            rt.note = "off: no spare queue in family " + std::to_string(fam);
            return false;
        }
        prios.assign(q.pQueuePriorities, q.pQueuePriorities + q.queueCount);
        prios.push_back(1.0f);  // only signals and hand-offs run there
        rt.orderIndex = q.queueCount;
        q.queueCount++;
        q.pQueuePriorities = prios.data();
        rt.family = fam;
        rt.orderQueueAdded = true;
        return true;
    }
    return false;
}

VkSemaphore makeSemaphore(const DeviceDispatch& dd, VkDevice dev, bool timeline, bool handoffExport) {
    VkSemaphoreTypeCreateInfo type{};
    type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkExportSemaphoreCreateInfo exp{};
    exp.sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO;
    exp.handleTypes = handoffHandleType(kHandoffBackend);
    VkSemaphoreCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    if (timeline)
        ci.pNext = &type;
    else if (handoffExport)
        ci.pNext = &exp;
    VkSemaphore s = VK_NULL_HANDLE;
    if (dd.CreateSemaphore(dev, &ci, nullptr, &s) != VK_SUCCESS) return VK_NULL_HANDLE;
    gOwnSemaphores++;
    return s;
}

// A hand-off semaphore from `p`; one still waited is reused only once
// `counter` (on the same device) reached its value.
VkSemaphore takeSemaphore(const DeviceDispatch& dd, VkDevice dev, SemPool& p, bool handoffExport, VkSemaphore counter) {
    if (!p.busy.empty() && counter) {
        uint64_t v = 0;
        if (dd.GetSemaphoreCounterValue(dev, counter, &v) == VK_SUCCESS)
            while (!p.busy.empty() && p.busy.front().second <= v) {
                p.free.push_back(p.busy.front().first);
                p.busy.pop_front();
            }
    }
    if (!p.free.empty()) {
        VkSemaphore s = p.free.back();
        p.free.pop_back();
        return s;
    }
    VkSemaphore s = makeSemaphore(dd, dev, false, handoffExport);
    if (s) p.all.push_back(s);
    return s;
}


// vkQueueSubmit storage for a list of batches.
struct SubmitStore {
    struct One {
        std::vector<VkSemaphore> waitSems, sigSems;
        std::vector<uint64_t> waitVals, sigVals;
        std::vector<VkPipelineStageFlags> stages;
        std::vector<VkCommandBuffer> cbs;
        VkTimelineSemaphoreSubmitInfo tl{};
    };
    std::vector<One> ones;
    std::vector<VkSubmitInfo> infos;
    void finish() {
        infos.resize(ones.size());
        for (size_t i = 0; i < ones.size(); ++i) {
            One& o = ones[i];
            o.tl.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
            o.tl.waitSemaphoreValueCount = static_cast<uint32_t>(o.waitVals.size());
            o.tl.pWaitSemaphoreValues = o.waitVals.data();
            o.tl.signalSemaphoreValueCount = static_cast<uint32_t>(o.sigVals.size());
            o.tl.pSignalSemaphoreValues = o.sigVals.data();
            VkSubmitInfo& si = infos[i];
            si = {};
            si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            si.pNext = &o.tl;
            si.waitSemaphoreCount = static_cast<uint32_t>(o.waitSems.size());
            si.pWaitSemaphores = o.waitSems.data();
            si.pWaitDstStageMask = o.stages.data();
            si.commandBufferCount = static_cast<uint32_t>(o.cbs.size());
            si.pCommandBuffers = o.cbs.data();
            si.signalSemaphoreCount = static_cast<uint32_t>(o.sigSems.size());
            si.pSignalSemaphores = o.sigSems.data();
        }
    }
};

VkPipelineStageFlags stage32(uint64_t s) {
    // The 2-version bits below 32 are the 1.0 bits; others become ALL_COMMANDS.
    if (s == 0 || (s >> 32)) return static_cast<VkPipelineStageFlags>(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    return static_cast<VkPipelineStageFlags>(s);
}

template <typename H>
H fromH64(uint64_t v) {
    if constexpr (std::is_pointer_v<H>)
        return reinterpret_cast<H>(static_cast<uintptr_t>(v));
    else
        return static_cast<H>(v);
}

// handOff(): the GPU hand-off of a semaphore payload, per platform (src/sem_handoff.h).

// ---- present path: core/link's FrameLink (src/image_link.h) -----------------------
// One link per swapchain, sized for its images. GPU1 side: the twin's queue;
// GPU0 side: the order queue. The copy-in thus sits in the order lane (the
// strict order holds: what the game sees later waits behind it) and runs in
// the routed family, the family the game renders and presents in, so the
// swapchain image needs no ownership transfer. The caller holds route.submit,
// which covers both queues; FrameLink submits from the calling thread
// (sync_fd hand-off, or the host relay, whose worker only signals: never its
// CPU-wait mode, whose worker would submit to the order queue).

// Bytes per texel of the swapchain formats the link packs; 0 = not handled.
// The link copies the image into a host ring slot and back, tightly packed
// (one texel after the other), so it takes any uncompressed single-plane
// colour format whose texel is 1, 2, 4, 8, 16 or 32 bytes: a copy's buffer
// offset must be a multiple of the texel size, and ring slots start at
// multiples of a power of two (the host import alignment). Not handled (the
// game's frames then stay on GPU0): block-compressed formats (BC, ETC2/EAC,
// ASTC, PVRTC), depth/stencil, multi-planar and 4:2:2 formats, the 3, 6, 12
// and 24-byte ones (R8G8B8, B8G8R8, R16G16B16, R32G32B32, R64G64B64) and any
// format not listed here.
uint32_t texelBytes(VkFormat f) {
    switch (f) {
        case VK_FORMAT_R4G4_UNORM_PACK8:
        case VK_FORMAT_A8_UNORM_KHR:
            return 1;
        case VK_FORMAT_R4G4B4A4_UNORM_PACK16:
        case VK_FORMAT_B4G4R4A4_UNORM_PACK16:
        case VK_FORMAT_R5G6B5_UNORM_PACK16:
        case VK_FORMAT_B5G6R5_UNORM_PACK16:
        case VK_FORMAT_R5G5B5A1_UNORM_PACK16:
        case VK_FORMAT_B5G5R5A1_UNORM_PACK16:
        case VK_FORMAT_A1R5G5B5_UNORM_PACK16:
        case VK_FORMAT_A4R4G4B4_UNORM_PACK16:
        case VK_FORMAT_A4B4G4R4_UNORM_PACK16:
        case VK_FORMAT_A1B5G5R5_UNORM_PACK16_KHR:
            return 2;
        case VK_FORMAT_B10G11R11_UFLOAT_PACK32:
        case VK_FORMAT_E5B9G9R9_UFLOAT_PACK32:
            return 4;
        default:
            break;
    }
    // The core formats in VkFormat order (Vulkan 1.0, values 9..121).
    const int v = int(f);
    if (v >= VK_FORMAT_R8_UNORM && v <= VK_FORMAT_R8_SRGB) return 1;
    if (v >= VK_FORMAT_R8G8_UNORM && v <= VK_FORMAT_R8G8_SRGB) return 2;
    if (v >= VK_FORMAT_R8G8B8A8_UNORM && v <= VK_FORMAT_A2B10G10R10_SINT_PACK32) return 4;
    if (v >= VK_FORMAT_R16_UNORM && v <= VK_FORMAT_R16_SFLOAT) return 2;
    if (v >= VK_FORMAT_R16G16_UNORM && v <= VK_FORMAT_R16G16_SFLOAT) return 4;
    if (v >= VK_FORMAT_R16G16B16A16_UNORM && v <= VK_FORMAT_R16G16B16A16_SFLOAT) return 8;
    if (v >= VK_FORMAT_R32_UINT && v <= VK_FORMAT_R32_SFLOAT) return 4;
    if (v >= VK_FORMAT_R32G32_UINT && v <= VK_FORMAT_R32G32_SFLOAT) return 8;
    if (v >= VK_FORMAT_R32G32B32A32_UINT && v <= VK_FORMAT_R32G32B32A32_SFLOAT) return 16;
    if (v >= VK_FORMAT_R64_UINT && v <= VK_FORMAT_R64_SFLOAT) return 8;
    if (v >= VK_FORMAT_R64G64_UINT && v <= VK_FORMAT_R64G64_SFLOAT) return 16;
    if (v >= VK_FORMAT_R64G64B64A64_UINT && v <= VK_FORMAT_R64G64B64A64_SFLOAT) return 32;
    return 0;
}

// Links whose teardown failed: never destroyed (rule 2), but still reachable.
std::mutex gAbandonedLock;
std::vector<o2g::link::FrameLink*>* gAbandonedLinks = new std::vector<o2g::link::FrameLink*>;

class FrameLinkAdapter final : public ImageLink {
public:
    explicit FrameLinkAdapter(DeviceState& d) : d_(d) {}
    ~FrameLinkAdapter() override {
        if (!down_) abandon();  // never destroyed implicitly: only shutdown() frees GPU objects
    }

    // The link for `n` images of `extent` x `format`, the twin images'
    // layout barriers, and their first layout. False (and `why`) if any of
    // it cannot be made; what was made is destroyed (nothing was submitted
    // that uses it).
    bool init(const std::vector<VkImage>& twins, VkExtent2D extent, VkFormat format, std::string& why) {
        Route& rt = d_.route;
        const uint32_t bpp = texelBytes(format);
        if (!bpp) {
            why = "the link does not pack format " + std::to_string(format);
            return false;
        }
        o2g::link::FrameLinkConfig cfg;
        cfg.slotBytes = VkDeviceSize(extent.width) * extent.height * bpp;
        cfg.slots = 3;
        constexpr bool kRelay = kHandoffBackend == HandoffBackend::HostRelay;
        cfg.sync = kRelay ? o2g::link::SyncMode::HostRelay : o2g::link::SyncMode::SyncFd;
        cfg.relay = rt.relay.get();  // the route's: stopped after every link (teardownRoute)
        cfg.timestamps = false;
        if (kRelay && !cfg.relay) {
            why = "no host relay";
            return false;
        }
        try {
            fl_ = std::make_unique<o2g::link::FrameLink>(side(true), side(false), cfg);
        } catch (const std::exception& e) {
            why = e.what();
            return false;
        }
        if (fl_->syncMode() != cfg.sync) {
            // the CPU-wait fallback: a worker thread would submit to the order queue outside route.submit
            why = "no GPU-side hand-off (sync_fd) between the GPUs";
            fl_->shutdown();
            fl_.reset();
            return false;
        }
        // GPU1: per twin image, the copy's layout before it and the frame's layout after it
        VkDevice tw = d_.twinDev.device;
        VkCommandPoolCreateInfo pci{};
        pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pci.queueFamilyIndex = rt.family;
        bool ok = rt.twin.CreateCommandPool(tw, &pci, nullptr, &pool_) == VK_SUCCESS;
        if (ok) gOwnPools++;
        timeline_ = ok ? makeSemaphore(rt.twin, tw, true, false) : VK_NULL_HANDLE;
        ok = ok && timeline_;
        VkCommandBuffer first = VK_NULL_HANDLE;
        ok = ok && record(&first, twins, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
        for (VkImage img : twins) {
            Barriers b;
            ok = ok && record(&b.pre, {img}, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) &&
                 record(&b.post, {img}, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
            barriers_[h64(img)] = b;
        }
        // the twin images start where a game frame leaves them (the layout the game presents from)
        ok = ok && submitTwin(first);
        if (!ok) {
            why = "the twin images' layout commands could not be made";
            destroyOwn();
            fl_->shutdown();
            fl_.reset();
            return false;
        }
        return true;
    }

    bool send(VkImage src, VkSemaphore srcReady, uint64_t srcValue, VkImage dst, VkSemaphore dstFree,
              uint64_t dstValue, VkExtent2D extent, VkFormat format, LinkTicket& out, bool& gpu1Submitted) override {
        gpu1Submitted = false;
        auto b = barriers_.find(h64(src));
        if (!fl_ || broken_ || b == barriers_.end()) return false;
        // GPU1, in queue order after the frame: the image in the copy's layout, the copy-out, the frame's layout again
        if (!submitTwin(b->second.pre)) return false;
        gpu1Submitted = true;
        o2g::link::Ticket t;
        try {
            t = fl_->send(src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, srcReady, srcValue, dst,
                          VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, extent, format, dstFree, dstValue);
        } catch (const o2g::core::VulkanError& e) {
            broken_ = true;
            err_ = e.result;
            errGpu0_ = fl_->failedOnDestination();
            return false;
        } catch (const std::exception&) {
            broken_ = true;
            return false;
        }
        d_.route.linkCopies++;
        if (d_.route.relay) d_.route.relay->runPending();  // Manual mode (tests) only
        out = {t.dstTimeline, t.dstValue};
        last_ = t.dstValue;
        // this frame crosses; if its image cannot go back to the frame's layout the next ones do not
        if (!submitTwin(b->second.post)) broken_ = true;
        return true;
    }

    bool drain(uint64_t value, uint64_t timeoutNs) override {
        if (!fl_) return true;
        if (d_.route.relay) d_.route.relay->runPending();  // Manual mode (tests) only
        try {
            if (value ? fl_->wait(value, timeoutNs) != VK_SUCCESS : !fl_->drain(timeoutNs)) return false;
        } catch (const std::exception&) {
            return false;
        }
        // the layout batches on GPU1 (after the copy-outs on the same queue)
        if (!twinSubmitted_) return true;
        VkSemaphoreWaitInfo wi{};
        wi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
        wi.semaphoreCount = 1;
        wi.pSemaphores = &timeline_;
        wi.pValues = &twinSubmitted_;
        return d_.route.twin.WaitSemaphores(d_.twinDev.device, &wi, timeoutNs) == VK_SUCCESS;
    }

    void shutdown(bool drained) override {
        if (down_) return;
        if (!drained) {
            abandon();
            return;
        }
        down_ = true;
        if (fl_) {
            o2g::link::TeardownReport r = fl_->shutdown();
            if (!r.drained) {  // it abandoned its own objects; so are the layer's around it
                std::lock_guard g(gAbandonedLock);
                gAbandonedLinks->push_back(fl_.release());
                return;
            }
            fl_.reset();
        }
        destroyOwn();
    }

    uint64_t lastSent() const override { return last_; }
    uint64_t hostBytes() const override { return fl_ ? fl_->hostBytes() : 0; }
    VkResult lastError(bool& onGpu0) const override {
        onGpu0 = errGpu0_;
        return err_;
    }

private:
    struct Barriers {
        VkCommandBuffer pre = VK_NULL_HANDLE, post = VK_NULL_HANDLE;
    };

    // The link's view of one GPU: the device below the layer (FrameLink's
    // calls skip the layer's hooks), its queue in the routed family.
    o2g::link::ExternalDevice side(bool gpu1) const {
        o2g::link::ExternalDevice e;
        const Route& rt = d_.route;
        e.instance = d_.instance;
        e.physicalDevice = gpu1 ? d_.physicalDevices[d_.twin.twinIndex] : d_.gamePd;
        e.device = gpu1 ? d_.twinDev.device : d_.device;
        e.getInstanceProcAddr = d_.nextGipa;
        e.getDeviceProcAddr = gpu1 ? d_.twinDev.gdpa : d_.next.GetDeviceProcAddr;
        e.transferQueue = e.graphicsQueue = gpu1 ? d_.twinDev.queue : rt.orderQueue;
        e.transferFamily = e.graphicsFamily = rt.family;
        e.enabledExtensions = gpu1 ? d_.twin.requested : d_.gameEnabledExt;
        e.enabledFeatures.timelineSemaphore = true;  // routing needs the game to enable it; the twin copies its chain
        e.enabledFeatures.synchronization2 = true;   // vkCreateDevice made sure of it on both
        e.label = gpu1 ? "gpu1" : "gpu0";
        PFN_vkSetDeviceLoaderData set = d_.setLoaderData;
        e.setLoaderData = [set](VkDevice dev, void* obj) { return set(dev, obj); };
        return e;
    }

    // One command buffer on the twin with layout barriers for `imgs`, recorded
    // once and submitted again each frame (simultaneous use: an earlier
    // submission may still be pending).
    bool record(VkCommandBuffer* out, const std::vector<VkImage>& imgs, VkImageLayout from, VkImageLayout to) {
        Route& rt = d_.route;
        VkDevice tw = d_.twinDev.device;
        VkCommandBufferAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        ai.commandPool = pool_;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        if (rt.twin.AllocateCommandBuffers(tw, &ai, out) != VK_SUCCESS) return false;
        gOwnCmdBuffers++;
        if (d_.setLoaderData(tw, *out) != VK_SUCCESS) return false;
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
        if (rt.twin.BeginCommandBuffer(*out, &bi) != VK_SUCCESS) return false;
        std::vector<VkImageMemoryBarrier2> bs;
        for (VkImage img : imgs) {
            VkImageMemoryBarrier2 b{};
            b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
            // after everything earlier on the queue (the frame), before everything later (the copy)
            b.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
            b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
            b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
            b.oldLayout = from;
            b.newLayout = to;
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = img;
            b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            bs.push_back(b);
        }
        VkDependencyInfo di{};
        di.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
        di.imageMemoryBarrierCount = static_cast<uint32_t>(bs.size());
        di.pImageMemoryBarriers = bs.data();
        rt.twin.CmdPipelineBarrier2(*out, &di);
        return rt.twin.EndCommandBuffer(*out) == VK_SUCCESS;
    }

    // Submit one of those on the twin's queue; it signals the adapter's own timeline.
    bool submitTwin(VkCommandBuffer cb) {
        const uint64_t v = twinSubmitted_ + 1;
        VkTimelineSemaphoreSubmitInfo tl{};
        tl.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
        tl.signalSemaphoreValueCount = 1;
        tl.pSignalSemaphoreValues = &v;
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.pNext = &tl;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cb;
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &timeline_;
        if (d_.route.twin.QueueSubmit(d_.twinDev.queue, 1, &si, VK_NULL_HANDLE) != VK_SUCCESS) return false;
        twinSubmitted_ = v;
        return true;
    }

    // The layer's own objects (after a drain; the pool takes its command buffers).
    void destroyOwn() {
        Route& rt = d_.route;
        if (pool_) rt.twin.DestroyCommandPool(d_.twinDev.device, pool_, nullptr);
        if (timeline_) rt.twin.DestroySemaphore(d_.twinDev.device, timeline_, nullptr);
        pool_ = VK_NULL_HANDLE;
        timeline_ = VK_NULL_HANDLE;
        barriers_.clear();
    }

    // Rule 2: nothing the GPUs may still use is destroyed or unmapped.
    void abandon() {
        down_ = true;
        if (fl_) {
            std::lock_guard g(gAbandonedLock);
            gAbandonedLinks->push_back(fl_.release());
        }
    }

    DeviceState& d_;
    std::unique_ptr<o2g::link::FrameLink> fl_;
    VkCommandPool pool_ = VK_NULL_HANDLE;
    VkSemaphore timeline_ = VK_NULL_HANDLE;  // GPU1: the layout batches done
    uint64_t twinSubmitted_ = 0;
    VkResult err_ = VK_SUCCESS;  // the link's last Vulkan error, and whether GPU0 gave it
    bool errGpu0_ = false;
    std::unordered_map<uint64_t, Barriers> barriers_;  // twin image -> its two layout batches
    uint64_t last_ = 0;
    bool broken_ = false;
    bool down_ = false;
};

// A memory type of the twin GPU in `bits` with `want`; UINT32_MAX = none.
uint32_t memoryType(const VkPhysicalDeviceMemoryProperties& mp, uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < mp.memoryTypeCount && i < 32; ++i)
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}

// Destroy a swapchain's twin objects (only once the link drained into it).
// The present semaphores only with `semaphores`: a present still queued
// waits them until the driver retires the swapchain.
void destroySwapTwin(DeviceState& d, Route::SwapTwin& st, bool semaphores = true) {
    Route& rt = d.route;
    for (VkImage i : st.twins)
        if (i) rt.twin.DestroyImage(d.twinDev.device, i, nullptr);
    for (VkDeviceMemory m : st.memory)
        if (m) rt.twin.FreeMemory(d.twinDev.device, m, nullptr);
    if (semaphores)
        for (VkSemaphore s : st.ready)
            if (s) d.next.DestroySemaphore(d.device, s, nullptr);
    st.twins.clear();
    st.memory.clear();
    st.ready.clear();
}

// For each image of a new swapchain: a stand-in image on GPU1 (same size,
// format and usage, plus transfer source) in device memory, and a semaphore
// the present waits; then the swapchain's link. False (nothing left behind,
// `why` says what failed) if one cannot be made.
bool makeSwapTwin(DeviceState& d, VkSwapchainKHR sc, const VkSwapchainCreateInfoKHR& ci, Route::SwapTwin& st,
                  std::string& why) {
    if (!texelBytes(ci.imageFormat)) {  // before anything is made on GPU1
        why = "the link does not copy swapchain format " + std::to_string(ci.imageFormat);
        return false;
    }
    why = "the twin's images for a swapchain could not be made";
    Route& rt = d.route;
    VkDevice tw = d.twinDev.device;
    uint32_t n = 0;
    if (d.next.GetSwapchainImagesKHR(d.device, sc, &n, nullptr) != VK_SUCCESS || !n) return false;
    st.images.resize(n);
    if (d.next.GetSwapchainImagesKHR(d.device, sc, &n, st.images.data()) != VK_SUCCESS) return false;
    st.images.resize(n);
    st.extent = ci.imageExtent;
    st.format = ci.imageFormat;
    st.usage = ci.imageUsage;
    st.layers = ci.imageArrayLayers ? ci.imageArrayLayers : 1;
    for (uint32_t i = 0; i < n; ++i) {
        VkImageCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = ci.imageFormat;
        ici.extent = {ci.imageExtent.width, ci.imageExtent.height, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = ci.imageArrayLayers ? ci.imageArrayLayers : 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = ci.imageUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkImage img = VK_NULL_HANDLE;
        VkDeviceMemory mem = VK_NULL_HANDLE;
        bool ok = rt.twin.CreateImage(tw, &ici, nullptr, &img) == VK_SUCCESS;
        if (ok) gOwnImages++;
        st.twins.push_back(img);
        if (ok) {
            VkMemoryRequirements req{};
            rt.twin.GetImageMemoryRequirements(tw, img, &req);
            uint32_t type = memoryType(d.twinMemory, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            VkMemoryAllocateInfo ai{};
            ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
            ai.allocationSize = req.size;
            ai.memoryTypeIndex = type;
            ok = type != UINT32_MAX && rt.twin.AllocateMemory(tw, &ai, nullptr, &mem) == VK_SUCCESS;
            if (ok) gOwnMemory++;
        }
        st.memory.push_back(mem);
        ok = ok && rt.twin.BindImageMemory(tw, img, mem, 0) == VK_SUCCESS;
        VkSemaphore ready = ok ? makeSemaphore(d.next, d.device, false, false) : VK_NULL_HANDLE;
        st.ready.push_back(ready);
        if (!ready) {
            destroySwapTwin(d, st);  // nothing used them yet
            return false;
        }
    }
    auto link = std::make_unique<FrameLinkAdapter>(d);
    std::string linkWhy;
    if (!link->init(st.twins, st.extent, st.format, linkWhy)) {
        why = "the link for a swapchain could not be made (" + linkWhy + ")";
        destroySwapTwin(d, st);
        link->shutdown(true);  // made nothing (init cleaned up)
        return false;
    }
    gOwnLinks++;
    st.link = std::move(link);
    return true;
}

// A swapchain recreated from `ci.oldSwapchain` with the same size, format,
// layers, usage and image count keeps its predecessor's stand-ins on GPU1 and
// its link (docs/link-aer-risks.md item 7: no new GPU1 images and no new
// pinned host import in the middle of a run). The link drains first (a host
// wait with a timeout: everything moved into the old images has landed). The
// new swapchain gets its own present semaphores; the old one keeps its own
// (a present still queued may wait them) and loses the rest, so a present of
// an old image is no longer crossed. False: nothing changed, make a new twin.
bool reuseSwapTwin(DeviceState& d, VkSwapchainKHR sc, const VkSwapchainCreateInfoKHR& ci, Route::SwapTwin& st) {
    Route& rt = d.route;
    if (!ci.oldSwapchain) return false;
    auto it = rt.swaps.find(h64(ci.oldSwapchain));
    if (it == rt.swaps.end()) return false;
    Route::SwapTwin& old = it->second;
    const uint32_t layers = ci.imageArrayLayers ? ci.imageArrayLayers : 1;
    if (!old.link || old.extent.width != ci.imageExtent.width || old.extent.height != ci.imageExtent.height ||
        old.format != ci.imageFormat || old.usage != ci.imageUsage || old.layers != layers)
        return false;
    uint32_t n = 0;
    if (d.next.GetSwapchainImagesKHR(d.device, sc, &n, nullptr) != VK_SUCCESS || n != old.twins.size()) return false;
    std::vector<VkImage> images(n);
    if (d.next.GetSwapchainImagesKHR(d.device, sc, &n, images.data()) != VK_SUCCESS || n != old.twins.size())
        return false;
    if (!old.link->drain(0, 5'000'000'000ull)) return false;
    std::vector<VkSemaphore> ready;
    for (uint32_t i = 0; i < n; ++i) {
        VkSemaphore s = makeSemaphore(d.next, d.device, false, false);
        if (!s) {
            for (VkSemaphore m : ready) d.next.DestroySemaphore(d.device, m, nullptr);
            return false;
        }
        ready.push_back(s);
    }
    st.images = std::move(images);
    st.ready = std::move(ready);
    st.extent = old.extent;
    st.format = old.format;
    st.usage = old.usage;
    st.layers = old.layers;
    st.twins = std::move(old.twins);
    st.memory = std::move(old.memory);
    st.link = std::move(old.link);
    st.lastLink = old.lastLink;
    old.twins.clear();
    old.memory.clear();
    rt.linkReuses++;
    return true;
}

// Wait (with a timeout) until the presenter's timeline reached `v`.
bool waitPresented(DeviceState& d, uint64_t v) {
    Route& rt = d.route;
    if (!v || !rt.presentTl) return true;
    VkSemaphoreWaitInfo wi{};
    wi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    wi.semaphoreCount = 1;
    wi.pSemaphores = &rt.presentTl;
    wi.pValues = &v;
    return d.next.WaitSemaphores(d.device, &wi, 5'000'000'000ull) == VK_SUCCESS;
}

// Teardown of the present path, in core/link/teardown.h's order: drain the
// link, then the presenter's objects, then the link's objects; the layer
// runs no KeepAlive. Every step runs; nothing a GPU may still use is
// destroyed after a failed drain (rule 2). Returns the steps, for the
// counters' teardown record. The caller holds route.submit and then m.
std::string shutdownPresentPath(DeviceState& d) {
    Route& rt = d.route;
    std::string steps;
    // the links of swapchains the game did not destroy (the others went with their swapchain)
    bool drained = true;
    for (auto& [sc, st] : rt.swaps)
        if (st.link && !st.link->drain(0, 5'000'000'000ull)) drained = false;
    steps += drained ? "drain link" : "drain link (failed)";
    // the presenter: its last crossed present ready, then its objects
    const bool presented = drained && waitPresented(d, rt.presentsCrossed);
    // swapchains the game did not destroy: their queued presents may still wait the present
    // semaphores (no wait covers a present), so those stay with the device
    if (presented)
        for (auto& [sc, st] : rt.swaps) destroySwapTwin(d, st, false);
    if (!rt.swaps.empty()) rt.note += "; teardown: a swapchain was left, its present semaphores are left in place";
    if (presented && rt.presentTl) {
        d.next.DestroySemaphore(d.device, rt.presentTl, nullptr);
        rt.presentTl = VK_NULL_HANDLE;
    }
    if (presented && rt.gateTl) {  // each gate batch ran before a ready batch on the same queue
        d.next.DestroySemaphore(d.device, rt.gateTl, nullptr);
        rt.gateTl = VK_NULL_HANDLE;
    }
    steps += presented ? ", presenter" : ", presenter (abandoned)";
    // the presenter's batches wait the links' timelines: those stay too if it did not finish
    for (auto& [sc, st] : rt.swaps)
        if (st.link) st.link->shutdown(presented);
    rt.swaps.clear();
    d.mirror.swap.clear();  // the caller holds m
    steps += presented ? ", link objects" : ", link objects (abandoned)";
    steps += ", quiet (none), KeepAlive (none)";
    if (!presented) rt.note += "; teardown: the link or the presenter did not drain, their objects are left in place";
    return steps;
}

// The gated second step of the Windows route (docs/windows-link.md): do both
// GPUs report timeline D3D12_FENCE semaphores as exportable and importable?
// Only queried, and only by builds whose hand-off is not sync_fd: an import
// across the two GPUs (the spec ties D3D12_FENCE to one deviceUUID) is not
// tried without a run on Windows. OPAQUE_WIN32 is not queried at all.
std::string probeD3d12Fence(const InstanceState& inst, const DeviceState& d) {
    if constexpr (kHandoffBackend == HandoffBackend::SyncFd) {
        (void)inst, (void)d;
        return "not queried (sync_fd build)";
    } else {
        if (!d.twin.planned || d.twin.twinIndex >= d.physicalDevices.size() || !d.gamePd)
            return "not queried (no second GPU)";
        auto fn = reinterpret_cast<PFN_vkGetPhysicalDeviceExternalSemaphoreProperties>(
            inst.next.GetInstanceProcAddr(inst.instance, "vkGetPhysicalDeviceExternalSemaphoreProperties"));
        if (!fn) return "not queried (no vkGetPhysicalDeviceExternalSemaphoreProperties)";
        auto reports = [&](VkPhysicalDevice pd) {
            VkSemaphoreTypeCreateInfo type{};
            type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
            type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
            VkPhysicalDeviceExternalSemaphoreInfo in{};
            in.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO;
            in.pNext = &type;
            in.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;
            VkExternalSemaphoreProperties out{};
            out.sType = VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES;
            fn(pd, &in, &out);
            const VkExternalSemaphoreFeatureFlags both =
                VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
            return (out.externalSemaphoreFeatures & both) == both;
        };
        const bool g0 = reports(d.gamePd), g1 = reports(d.physicalDevices[d.twin.twinIndex]);
        if (g0 && g1) return "reported by both GPUs; an import across them is not tried (no Windows run)";
        return std::string("not reported by ") + (!g0 && !g1 ? "either GPU" : !g0 ? "GPU0" : "GPU1") +
               ": no D3D12 fence step";
    }
}

void setupRoute(DeviceState& d) {
    Route& rt = d.route;
    if (!rt.orderQueueAdded) return;  // the note says why
    if (!d.twin.created || !d.twinDev.queueReady || !d.twinDev.gdpa) {
        rt.note = "off: no twin device with a ready queue";
        return;
    }
    if (!d.setLoaderData) {
        rt.note = "off: no loader data callback for the order queue";
        return;
    }
    rt.twin.fill(d.twinDev.device, d.twinDev.gdpa);
    if (!d.next.canRoute() || !rt.twin.canRoute() || !d.next.GetDeviceQueue) {
        rt.note = "off: a command the routing needs is missing below the layer";
        return;
    }
    if (!canHandOff(kHandoffBackend, d.next) || !canHandOff(kHandoffBackend, rt.twin)) {
        rt.note = std::string("off: a command the ") + handoffName(kHandoffBackend) + " hand-off needs is missing below the layer";
        return;
    }
    d.next.GetDeviceQueue(d.device, rt.family, rt.orderIndex, &rt.orderQueue);
    if (!rt.orderQueue || d.setLoaderData(d.device, rt.orderQueue) != VK_SUCCESS) {
        rt.note = "off: the order queue has no dispatch pointer";
        rt.orderQueue = VK_NULL_HANDLE;
        return;
    }
    rt.done0 = makeSemaphore(d.next, d.device, true, false);
    rt.twinSeen = makeSemaphore(d.next, d.device, true, false);
    rt.twinDone = makeSemaphore(rt.twin, d.twinDev.device, true, false);
    if (!rt.done0 || !rt.twinSeen || !rt.twinDone) {
        rt.note = "off: creating the layer's timeline semaphores failed";
        return;  // teardownRoute destroys what exists
    }
    if constexpr (kHandoffBackend == HandoffBackend::HostRelay) {
        rt.relayOut0 = makeSemaphore(d.next, d.device, true, false);
        rt.relayIn0 = makeSemaphore(d.next, d.device, true, false);
        rt.relayOut1 = makeSemaphore(rt.twin, d.twinDev.device, true, false);
        rt.relayIn1 = makeSemaphore(rt.twin, d.twinDev.device, true, false);
        if (!rt.relayOut0 || !rt.relayIn0 || !rt.relayOut1 || !rt.relayIn1) {
            rt.note = "off: creating the host relay's timeline semaphores failed";
            return;
        }
#ifdef O2G_LAYER_HOST_RELAY_MANUAL  // tests: the single-threaded fake driver runs the relay in the caller's thread
        rt.relay = std::make_unique<o2g::link::HostRelay>(o2g::link::HostRelay::Mode::Manual);
#else
        rt.relay = std::make_unique<o2g::link::HostRelay>();
#endif
    }
    rt.planner = SubmitPlanner(
        LayerSems{h64(rt.done0), h64(rt.twinSeen), h64(rt.twinDone), kHandOut1, kHandIn0, kHandOut0, kHandIn1});
    // the present path: GPU1's frames reach GPU0 over the link (core/link FrameLink, one per
    // swapchain, made with the swapchain)
    if (!rt.twin.canCross() || !d.twinOnTestDriver) {
        rt.note = "off: the twin cannot hold the frames' images";
        return;
    }
    rt.presentTl = makeSemaphore(d.next, d.device, true, false);
    rt.gateTl = rt.presentTl ? makeSemaphore(d.next, d.device, true, false) : VK_NULL_HANDLE;
    if (!rt.gateTl && rt.presentTl) {
        d.next.DestroySemaphore(d.device, rt.presentTl, nullptr);
        rt.presentTl = VK_NULL_HANDLE;
    }
    if (!rt.presentTl) {
        rt.note = "off: the present path could not be set up";
        return;
    }
    setRoute(rt, RouteState::On);
    rt.note = "on";
}

// Wait (own semaphores, with a timeout) for everything the layer submitted,
// then destroy its objects. If the wait fails nothing the GPUs may still use
// is destroyed (core/link/teardown.h rule 2). The caller holds route.submit
// and then DeviceState::m. `presentDrained`: the present path's links drained
// (else the host relay releases their copy-ins at once instead of waiting).
void teardownRoute(DeviceState& d, bool presentDrained) {
    Route& rt = d.route;
    const uint64_t kTimeout = 5'000'000'000ull;
    bool drained = true;
    auto waitFor = [&](const DeviceDispatch& dd, VkDevice dev, VkSemaphore s, uint64_t v) {
        if (!s || !v) return;
        VkSemaphoreWaitInfo wi{};
        wi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
        wi.semaphoreCount = 1;
        wi.pSemaphores = &s;
        wi.pValues = &v;
        if (dd.WaitSemaphores(dev, &wi, kTimeout) != VK_SUCCESS) drained = false;
    };
    if (rt.relay) rt.relay->runPending();  // Manual mode (tests): what the last calls posted
    // the values submitted batches signal (a plan that failed part-way skips values)
    waitFor(d.next, d.device, rt.done0, rt.done0Submitted);
    // GPU1 batches the twin's queue took; their relays on the order lane follow them
    waitFor(rt.twin, d.twinDev.device, rt.twinDone, rt.twinSubmitted);
    waitFor(d.next, d.device, rt.twinSeen, rt.twinSeenSubmitted);
    if (rt.orderQueue && drained && rt.state != RouteState::Off) d.next.QueueWaitIdle(rt.orderQueue);
    // the relay: drained, nothing is pending and it stops at once; not drained, every value still
    // pending is signalled now (forced, counted), so no queue keeps waiting on the host
    if (rt.relay) {
        rt.relay->stop(!drained || !presentDrained);
        if (rt.relay->stats().forced) rt.note += "; teardown: the host relay signalled " +
                                                 std::to_string(rt.relay->stats().forced) + " value(s) without their source";
    }
    if (!drained) {
        rt.note += "; teardown: not drained, the layer's semaphores and twin pools are left in place";
    } else {
        for (auto& [gp, tp] : rt.twinPools) rt.twin.DestroyCommandPool(d.twinDev.device, tp, nullptr);
        for (VkSemaphore s : rt.bridgeSrc.all) d.next.DestroySemaphore(d.device, s, nullptr);
        for (VkSemaphore s : rt.handDst.all) d.next.DestroySemaphore(d.device, s, nullptr);
        for (VkSemaphore s : rt.bridgeDst.all) rt.twin.DestroySemaphore(d.twinDev.device, s, nullptr);
        for (VkSemaphore s : rt.handSrc.all) rt.twin.DestroySemaphore(d.twinDev.device, s, nullptr);
        if (rt.done0) d.next.DestroySemaphore(d.device, rt.done0, nullptr);
        if (rt.twinSeen) d.next.DestroySemaphore(d.device, rt.twinSeen, nullptr);
        if (rt.twinDone) rt.twin.DestroySemaphore(d.twinDev.device, rt.twinDone, nullptr);
        if (rt.relayOut0) d.next.DestroySemaphore(d.device, rt.relayOut0, nullptr);
        if (rt.relayIn0) d.next.DestroySemaphore(d.device, rt.relayIn0, nullptr);
        if (rt.relayOut1) rt.twin.DestroySemaphore(d.twinDev.device, rt.relayOut1, nullptr);
        if (rt.relayIn1) rt.twin.DestroySemaphore(d.twinDev.device, rt.relayIn1, nullptr);
        rt.relayOut0 = rt.relayIn0 = rt.relayOut1 = rt.relayIn1 = VK_NULL_HANDLE;
    }
    rt.twinPools.clear();
    rt.twinCmds.clear();
    setRoute(rt, RouteState::Off);
}

const char* deviceTypeName(VkPhysicalDeviceType t) {
    switch (t) {
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "integrated";
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return "discrete";
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return "virtual";
        case VK_PHYSICAL_DEVICE_TYPE_CPU: return "cpu";
        default: return "other";
    }
}

// The device line (OPEN2GPU_LOG set): the GPU the game chose and what the
// layer changed in its vkCreateDevice. Only here the layer asks the driver
// more than the game did: one property read and one GPU list.
void logDevice(const InstanceState& inst, VkPhysicalDevice pd, const VkDeviceCreateInfo* ci, const DeviceState& d,
               VkResult r) {
    LogLine l;
    l.raw("O2G: device");
    l.u("inst", inst.logId);
    l.u("dev", ++gLogDevices);
    char tmp[16];
    l.word("result", resultName(r, tmp));
    VkPhysicalDeviceProperties p{};
    const bool haveProps = inst.next.GetPhysicalDeviceProperties != nullptr;
    if (haveProps) inst.next.GetPhysicalDeviceProperties(pd, &p);
    l.text("gpu", haveProps ? p.deviceName : nullptr);
    l.hex("vendor", p.vendorID);
    l.hex("device", p.deviceID);
    l.word("type", haveProps ? deviceTypeName(p.deviceType) : "none");
    l.hex("driver", p.driverVersion);
    uint32_t count = 0, index = UINT32_MAX;
    if (inst.next.EnumeratePhysicalDevices && inst.next.EnumeratePhysicalDevices(inst.instance, &count, nullptr) >= 0 &&
        count) {
        std::array<VkPhysicalDevice, 16> list{};
        uint32_t n = count < list.size() ? count : static_cast<uint32_t>(list.size());
        if (inst.next.EnumeratePhysicalDevices(inst.instance, &n, list.data()) >= 0)
            for (uint32_t i = 0; i < n; ++i)
                if (list[i] == pd) index = i;
    }
    l.u("gpus", count);
    if (index == UINT32_MAX) l.word("index", "na"); else l.u("index", index);
    l.u("ext_requested", ci ? ci->enabledExtensionCount : 0);
    l.u("ext_added", r == VK_SUCCESS ? d.gameExtAdded.size() : 0);
    l.u("queues_added", r == VK_SUCCESS && d.route.orderQueueAdded ? 1 : 0);
    l.u("features_added", r == VK_SUCCESS && d.sync2Added ? 1 : 0);
    l.word("hooks", hooksName(inst.gate, inst.log));
    emit(l);
}

// The host import alignment both GPUs accept (VK_EXT_external_memory_host), at
// least a page; 0 when either GPU does not say (no sharing then).
VkDeviceSize hostImportAlign(const InstanceState& inst, VkPhysicalDevice gamePd, const DeviceState& d) {
    if (!inst.next.GetPhysicalDeviceProperties2 || d.twin.twinIndex >= d.physicalDevices.size()) return 0;
    auto alignOf = [&](VkPhysicalDevice pd) -> VkDeviceSize {
        VkPhysicalDeviceExternalMemoryHostPropertiesEXT h{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
        VkPhysicalDeviceProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &h};
        inst.next.GetPhysicalDeviceProperties2(pd, &p);
        return h.minImportedHostPointerAlignment;
    };
    const VkDeviceSize a = std::max(alignOf(gamePd), alignOf(d.physicalDevices[d.twin.twinIndex]));
    // core/platform/host_memory.h hands out blocks at this alignment; a larger one would need padding
    const VkDeviceSize block = o2g::core::platform::allocationAlignment();
    const VkDeviceSize page = o2g::core::platform::pageSize();
    if (!a || (a & (a - 1)) || a > block || !page || (page & (page - 1))) return 0;
    return std::max(a, page);
}

VKAPI_ATTR VkResult VKAPI_CALL CreateDevice(VkPhysicalDevice physicalDevice, const VkDeviceCreateInfo* pCreateInfo,
                                            const VkAllocationCallbacks* pAllocator, VkDevice* pDevice) {
    auto* chain = findLinkInfo<VkLayerDeviceCreateInfo>(pCreateInfo ? pCreateInfo->pNext : nullptr,
                                                        VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
    if (!chain || !chain->u.pLayerInfo) return notForwarded(VK_ERROR_INITIALIZATION_FAILED);
    PFN_vkGetInstanceProcAddr nextGipa = chain->u.pLayerInfo->pfnNextGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr nextGdpa = chain->u.pLayerInfo->pfnNextGetDeviceProcAddr;

    std::shared_ptr<InstanceState> inst = findInstance(keyOf(physicalDevice));
    auto nextCreate = reinterpret_cast<PFN_vkCreateDevice>(
        nextGipa(inst ? inst->instance : VK_NULL_HANDLE, "vkCreateDevice"));
    if (!nextCreate) return notForwarded(VK_ERROR_INITIALIZATION_FAILED);

    VkLayerDeviceLink* below = chain->u.pLayerInfo->pNext;
    auto d = std::make_shared<DeviceState>();
    d->gate = inst ? inst->gate : Gate::OffNoEnv;
    d->active = inst && inst->gate == Gate::On;

    // Gate on, twin planned and allowed: the game's device also gets the
    // link's extensions (only names its GPU reports). Otherwise the game's
    // create info goes down untouched.
    VkDeviceCreateInfo withLink{};
    std::vector<const char*> names;
    std::vector<VkDeviceQueueCreateInfo> queueInfos;
    std::vector<float> orderPrios;
    VkPhysicalDeviceSynchronization2Features sync2{};
    const VkDeviceCreateInfo* ci = pCreateInfo;
    if (d->active) {
        planTwinFor(*inst, physicalDevice, pCreateInfo, *d);
        d->twinPermitted = d->twin.planned && twinAllowed(*d, d->twinPermitNote);
        if (d->twinPermitted) {
            std::vector<std::string> gameExt;
            for (uint32_t e = 0; e < pCreateInfo->enabledExtensionCount; ++e)
                if (pCreateInfo->ppEnabledExtensionNames[e]) gameExt.emplace_back(pCreateInfo->ppEnabledExtensionNames[e]);
            GameExtensions g = gameDeviceExtensions(d->twin, d->gameGpu, gameExt);
            if (!g.missing.empty()) {
                d->gameNote = "unchanged, its GPU does not report " + g.missing;
            } else if (g.added.empty()) {
                d->linkExtOnGame = true;
                d->gameNote = "the game enables the link's extensions itself";
            } else {
                for (uint32_t e = 0; e < pCreateInfo->enabledExtensionCount; ++e)
                    names.push_back(pCreateInfo->ppEnabledExtensionNames[e]);
                d->gameExtAdded = g.added;  // owns the strings the list points to
                for (const std::string& e : d->gameExtAdded) names.push_back(e.c_str());
                withLink = *pCreateInfo;
                withLink.enabledExtensionCount = static_cast<uint32_t>(names.size());
                withLink.ppEnabledExtensionNames = names.data();
                ci = &withLink;
            }
            // the order lane's queue (only when the link's extensions go on)
            if (g.missing.empty() && planOrderQueue(*inst, physicalDevice, pCreateInfo, *d, queueInfos, orderPrios)) {
                const Sync2 s2 = sync2For(*inst, *d, physicalDevice, pCreateInfo, d->route.note);
                if (s2 == Sync2::No) {
                    d->route.orderQueueAdded = false;  // the note says why
                } else {
                    if (ci != &withLink) {
                        withLink = *pCreateInfo;
                        ci = &withLink;
                    }
                    withLink.queueCreateInfoCount = static_cast<uint32_t>(queueInfos.size());
                    withLink.pQueueCreateInfos = queueInfos.data();
                    if (s2 == Sync2::Add) {
                        sync2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES;
                        sync2.pNext = const_cast<void*>(pCreateInfo->pNext);
                        sync2.synchronization2 = VK_TRUE;
                        withLink.pNext = &sync2;
                        d->sync2Added = true;
                    }
                }
            }
        }
    }

    chain->u.pLayerInfo = below;
    VkResult r = nextCreate(physicalDevice, ci, pAllocator, pDevice);
    if (ci == &withLink) {
        if (r == VK_ERROR_EXTENSION_NOT_PRESENT) {
            // The driver lists an extension it then refuses: the game gets
            // its device as it asked for it, and no twin.
            d->gameNote = "link extensions refused (VkResult " + std::to_string(r) + "), created without them";
            d->gameExtAdded.clear();
            if (d->route.orderQueueAdded) {
                d->route.orderQueueAdded = false;
                d->route.note = "off: the game's device was created as the game asked";
            }
            d->sync2Added = false;
            chain->u.pLayerInfo = below;
            r = nextCreate(physicalDevice, pCreateInfo, pAllocator, pDevice);
        } else if (r == VK_SUCCESS) {
            d->linkExtOnGame = true;
            if (!d->gameExtAdded.empty())
                d->gameNote = "+" + std::to_string(d->gameExtAdded.size()) + " link extensions";
            if (d->route.orderQueueAdded) d->gameNote += (d->gameNote.empty() ? "" : ", ") + std::string("+1 queue");
        }
    }
    seen(r);
    if (inst && inst->log != LogLevel::Off) logDevice(*inst, physicalDevice, pCreateInfo, *d, r);
    if (r != VK_SUCCESS) return r;
    gExtAdded += d->gameExtAdded.size();
    gQueuesAdded += d->route.orderQueueAdded ? 1 : 0;
    gFeaturesAdded += d->sync2Added ? 1 : 0;

    d->device = *pDevice;
    d->next.fill(*pDevice, nextGdpa);
    d->timePresents = !d->active && inst && inst->log == LogLevel::Presents;
    if (d->active) {
        d->instance = inst->instance;
        d->gamePd = physicalDevice;
        d->nextGipa = inst->next.GetInstanceProcAddr;
        d->surfaceCaps = inst->next.GetPhysicalDeviceSurfaceCapabilitiesKHR;
        const VkDeviceCreateInfo* made = d->gameExtAdded.empty() ? pCreateInfo : ci;
        for (uint32_t e = 0; e < made->enabledExtensionCount; ++e)
            if (made->ppEnabledExtensionNames[e]) d->gameEnabledExt.emplace_back(made->ppEnabledExtensionNames[e]);
        if (auto* cb = findLoaderStruct<VkLayerDeviceCreateInfo>(
                pCreateInfo->pNext, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO, VK_LOADER_DATA_CALLBACK))
            d->setLoaderData = cb->u.pfnSetDeviceLoaderData;
        createTwin(*inst, pCreateInfo, *d);
        d->d3d12Fence = probeD3d12Fence(*inst, *d);
        d->routing = RoutingTable(d->twin.planned);
        setupRoute(*d);
        // the content slice: only with routing on, on the test driver, with its own switch
        const char* cs = std::getenv("OPEN2GPU_AFR_CONTENT");
        if (cs && !std::strcmp(cs, "1")) {
            if (d->route.state != RouteState::On) d->contentNote = "off: routing is off";
            else if (!d->twinOnTestDriver) d->contentNote = "off: real GPU (test driver only)";
            else if (!d->next.canContent() || !d->route.twin.canContent() || !inst->next.GetPhysicalDeviceMemoryProperties)
                d->contentNote = "off: a command the content slice needs is missing below the layer";
            else {
                inst->next.GetPhysicalDeviceMemoryProperties(physicalDevice, &d->gameMemory);
                d->content = true;
                d->hostAlign = hostImportAlign(*inst, physicalDevice, *d);
                d->hostShare = d->hostAlign && d->linkExtOnGame && d->next.GetMemoryHostPointerPropertiesEXT &&
                               d->route.twin.GetMemoryHostPointerPropertiesEXT;
                d->contentNote = d->hostShare ? "on: replayed on GPU1; host memory shared"
                                              : "on: replayed on GPU1; host memory not shared";
            }
        } else {
            d->contentNote = "off: no OPEN2GPU_AFR_CONTENT=1";
        }
    }
    d->route.hist.start();  // the route history starts with the state vkCreateDevice leaves
    {
        std::unique_lock lk(gLock);
        gDevices[keyOf(*pDevice)] = d;
    }
    gDevicesCreated++;
    if (d->active) gActiveDevices++;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL DestroyDevice(VkDevice device, const VkAllocationCallbacks* pAllocator) {
    if (!device) return;
    std::shared_ptr<DeviceState> d;
    {
        std::unique_lock lk(gLock);
        auto it = gDevices.find(keyOf(device));
        if (it == gDevices.end()) return;
        d = it->second;
        gDevices.erase(it);
    }
    if (d->active) gActiveDevices--;
    std::vector<std::pair<void*, VkDeviceSize>> pages;  // shared host pages the game did not free
    {
        std::lock_guard sl(d->route.submit);  // lock order: submit, then m
        std::lock_guard lk(d->m);
        if (d->route.done0) {  // routing was set up: record the order of its teardown
            std::string steps = shutdownPresentPath(*d);
            teardownRoute(*d, steps.find("abandoned") == std::string::npos && steps.find("failed") == std::string::npos);
            steps += ", routing, twin";
            std::lock_guard tl(gTeardownLock);
            gLastTeardown = steps;
        }
        destroyContent(*d, pages);  // the twin's images, buffers and memory the game left
        destroyTwin(*d);            // after the layer's own objects; then the game's device
    }
    if (d->next.DestroyDevice) d->next.DestroyDevice(device, pAllocator);
    for (auto& [p, n] : pages) freeHostPages(p, n);
}

// ---- hooks (active devices only; each one calls down with the same arguments) --
VKAPI_ATTR void VKAPI_CALL GetDeviceQueue(VkDevice device, uint32_t family, uint32_t index, VkQueue* pQueue) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded();
    d->next.GetDeviceQueue(device, family, index, pQueue);
    if (pQueue && *pQueue) {
        std::lock_guard lk(d->m);
        d->queues[h64(*pQueue)] = {family, index};
    }
}

VKAPI_ATTR void VKAPI_CALL GetDeviceQueue2(VkDevice device, const VkDeviceQueueInfo2* info, VkQueue* pQueue) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded();
    d->next.GetDeviceQueue2(device, info, pQueue);
    if (info && pQueue && *pQueue) {
        std::lock_guard lk(d->m);
        d->queues[h64(*pQueue)] = {info->queueFamilyIndex, info->queueIndex};
    }
}

void recordSubmit(DeviceState& d, uint32_t batches, Gpu sentTo = Gpu::Gpu0) {
    std::lock_guard lk(d.m);
    d.routing.recordSubmit(batches, sentTo);
}

// ---- routed submission (src/submit_plan.h) ----------------------------------------
// The game's batches as a plan input. False (and `why`) for what the plan
// does not handle.
bool toPlan(uint32_t n, const VkSubmitInfo* si, std::vector<PlanBatch>& out, std::string& why) {
    for (uint32_t i = 0; i < n; ++i) {
        const VkTimelineSemaphoreSubmitInfo* tl = nullptr;
        for (auto* p = static_cast<const VkBaseInStructure*>(si[i].pNext); p; p = p->pNext) {
            if (p->sType != VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO) {
                why = "submit struct sType " + std::to_string(static_cast<int>(p->sType));
                return false;
            }
            tl = reinterpret_cast<const VkTimelineSemaphoreSubmitInfo*>(p);
        }
        PlanBatch b;
        for (uint32_t k = 0; k < si[i].commandBufferCount; ++k) b.cmdbufs.push_back(h64(si[i].pCommandBuffers[k]));
        for (uint32_t k = 0; k < si[i].waitSemaphoreCount; ++k)
            b.waits.push_back({h64(si[i].pWaitSemaphores[k]),
                               tl && k < tl->waitSemaphoreValueCount && tl->pWaitSemaphoreValues ? tl->pWaitSemaphoreValues[k] : 0,
                               si[i].pWaitDstStageMask ? si[i].pWaitDstStageMask[k] : 0});
        for (uint32_t k = 0; k < si[i].signalSemaphoreCount; ++k)
            b.signals.push_back({h64(si[i].pSignalSemaphores[k]),
                                 tl && k < tl->signalSemaphoreValueCount && tl->pSignalSemaphoreValues ? tl->pSignalSemaphoreValues[k] : 0,
                                 0});
        out.push_back(b);
    }
    return true;
}
bool toPlan(uint32_t n, const VkSubmitInfo2* si, std::vector<PlanBatch>& out, std::string& why) {
    for (uint32_t i = 0; i < n; ++i) {
        if (si[i].pNext || si[i].flags) {
            why = "submit2 with pNext or flags";
            return false;
        }
        PlanBatch b;
        for (uint32_t k = 0; k < si[i].commandBufferInfoCount; ++k) {
            const auto& c = si[i].pCommandBufferInfos[k];
            if (c.pNext || c.deviceMask > 1) {
                why = "command buffer info with pNext or a device mask";
                return false;
            }
            b.cmdbufs.push_back(h64(c.commandBuffer));
        }
        for (uint32_t k = 0; k < si[i].waitSemaphoreInfoCount; ++k) {
            const auto& w = si[i].pWaitSemaphoreInfos[k];
            if (w.pNext || w.deviceIndex) {
                why = "semaphore info with pNext or a device index";
                return false;
            }
            b.waits.push_back({h64(w.semaphore), w.value, w.stageMask});
        }
        for (uint32_t k = 0; k < si[i].signalSemaphoreInfoCount; ++k) {
            const auto& g = si[i].pSignalSemaphoreInfos[k];
            if (g.pNext || g.deviceIndex) {
                why = "semaphore info with pNext or a device index";
                return false;
            }
            b.signals.push_back({h64(g.semaphore), g.value, 0});
        }
        out.push_back(b);
    }
    return true;
}

// Replay a GPU1 ticket on the order queue (same family as the game's) after
// the twin failed: its game-semaphore waits already ran there (bridges), so
// only the acquire waits stay; the game's signals and fence go with it.
VkResult replayOnOrder(DeviceState& d, const std::vector<PlanBatch>& game, VkFence fence, bool bridged) {
    Route& rt = d.route;
    std::unordered_set<uint64_t> acquired;
    {
        std::lock_guard lk(d.m);  // the acquire hooks change the set under m
        acquired = rt.acquired;
    }
    SubmitStore st;
    for (const PlanBatch& g : game) {
        SubmitStore::One o;
        for (const SemOp& w : g.waits) {
            if (bridged && !acquired.count(w.sem)) continue;
            o.waitSems.push_back(fromH64<VkSemaphore>(w.sem));
            o.waitVals.push_back(w.value);
            o.stages.push_back(stage32(w.stages));
        }
        for (uint64_t c : g.cmdbufs) o.cbs.push_back(fromH64<VkCommandBuffer>(c));
        for (const SemOp& sg : g.signals) {
            o.sigSems.push_back(fromH64<VkSemaphore>(sg.sem));
            o.sigVals.push_back(sg.value);
        }
        st.ones.push_back(std::move(o));
    }
    st.finish();
    return d.next.QueueSubmit(rt.orderQueue, static_cast<uint32_t>(st.infos.size()), st.infos.data(), fence);
}

// Make the plan's submits. Hand-off markers become pooled binary semaphores;
// a hand-off is exported right after the submit that signals it. With the
// host relay (src/sem_handoff.h) they become the relay's timelines at the
// marker's number instead, and the hand-off is posted to the relay right
// after the submit that signals it (the waiting side is submitted later in
// this call, waiting before the signal).
VkResult emitPlan(DeviceState& d, const Plan& p, const std::vector<PlanBatch>& game, VkFence fence);
VkResult emitPlanOnce(DeviceState& d, const Plan& p, const std::vector<PlanBatch>& game, VkFence fence);
VkResult emitPlan(DeviceState& d, const Plan& p, const std::vector<PlanBatch>& game, VkFence fence) {
    const VkResult r = emitPlanOnce(d, p, game, fence);
    if (d.route.relay) d.route.relay->runPending();  // Manual mode (tests) only; the worker thread does it otherwise
    return r;
}
VkResult emitPlanOnce(DeviceState& d, const Plan& p, const std::vector<PlanBatch>& game, VkFence fence) {
    constexpr bool kRelay = kHandoffBackend == HandoffBackend::HostRelay;
    Route& rt = d.route;
    VkDevice twinDev = d.twinDev.device;
    std::unordered_map<uint64_t, VkSemaphore> out0, in1, out1, in0;
    std::unordered_set<uint64_t> relayedTo0;  // host relay: GPU1 -> GPU0 values posted (else the host waited)
    std::unordered_map<uint64_t, uint64_t> bridgeUser;  // bridge number -> GPU1 batch number that waits it
    for (const LaneSubmit& ls : p.submits)
        if (ls.lane == Lane::Twin)
            for (const PlanBatch& b : ls.batches) {
                uint64_t x = 0;
                for (const SemOp& sg : b.signals)
                    if (sg.sem == kHandOut1) x = sg.value;
                for (const SemOp& w : b.waits)
                    if (w.sem == kHandIn1) bridgeUser[w.value] = x;
            }
    // A lane that cannot be made or submitted (docs/p5-vulkan-layer.md, open items):
    // - the twin's lane, or GPU1 not finishing: GPU0 only, the game's batches run on the order lane;
    // - a GPU0 lane, not out of memory (device lost): routing is lost, the error goes back unchanged;
    // - a GPU0 lane, out of memory (the failed call changed nothing): GPU0 only, and
    //   - nothing of the plan was submitted yet: the game's batches run unrouted on the order lane;
    //   - the game lane was (a GPU0 frame): its relays go on the game queue once the order lane is
    //     idle (so they still come after every earlier ticket's work);
    //   - the twin's lane was (a GPU1 frame): the game's batches run on the order lane (GPU1's run
    //     wrote only the twin's copies); waits the bridges already took are not waited again.
    // A second failure there: routing is lost and that error goes back.
    bool twinSubmitted = false, gameLaneSubmitted = false, anySubmitted = false;
    rt.replayedOnGpu0 = false;
    auto lost = [&](VkResult r, const std::string& what) {
        // what the order lane holds runs first (later calls go down on the game's queue unchanged)
        d.next.QueueWaitIdle(rt.orderQueue);
        setRoute(rt, RouteState::Lost);
        rt.note = "lost: " + what + " (VkResult " + std::to_string(r) + "); every call goes down unchanged";
        return r;
    };
    auto replay = [&](bool bridged) {
        VkResult r;
        if (p.both && gameLaneSubmitted) {
            // a broadcast whose GPU0 part ran: only the game's signals and fence are left (after GPU0's part)
            SubmitStore st;
            SubmitStore::One o;
            o.waitSems.push_back(rt.done0);
            o.waitVals.push_back(p.after.done0);
            o.stages.push_back(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
            for (const PlanBatch& g : game)
                for (const SemOp& sg : g.signals) {
                    o.sigSems.push_back(fromH64<VkSemaphore>(sg.sem));
                    o.sigVals.push_back(sg.value);
                }
            st.ones.push_back(std::move(o));
            st.finish();
            r = d.next.QueueSubmit(rt.orderQueue, 1, st.infos.data(), fence);
        } else {
            r = replayOnOrder(d, game, fence, bridged);
            rt.replayedOnGpu0 = r == VK_SUCCESS && !twinSubmitted;
        }
        return r == VK_SUCCESS ? r : lost(r, "the game's batches failed on the order queue too");
    };
    auto gpu0Failed = [&](const LaneSubmit& ls, VkResult r, SubmitStore& st, VkFence f) -> VkResult {
        if (r != VK_ERROR_OUT_OF_HOST_MEMORY && r != VK_ERROR_OUT_OF_DEVICE_MEMORY)
            return lost(r, "a submit on GPU0 failed");
        setRoute(rt, RouteState::Gpu0Only);
        rt.note = "GPU0 only: a submit on GPU0 ran out of memory (VkResult " + std::to_string(r) + ")";
        if (!anySubmitted) return replay(false);
        if (gameLaneSubmitted && ls.lane == Lane::Order) {
            if (d.next.QueueWaitIdle(rt.orderQueue) != VK_SUCCESS)
                return lost(VK_ERROR_DEVICE_LOST, "the order queue did not go idle");
            const VkResult r2 = d.next.QueueSubmit(rt.gameQueue, static_cast<uint32_t>(st.infos.size()),
                                                   st.infos.data(), f);
            return r2 == VK_SUCCESS ? r2 : lost(r2, "the game's signals failed on the game queue too");
        }
        return replay(true);
    };
    for (const LaneSubmit& ls : p.submits) {
        SubmitStore st;
        std::vector<std::pair<uint64_t, VkSemaphore>> exportsHere;  // (marker number, src) to hand off after the submit
        bool handOut1Here = false;
        for (const PlanBatch& b : ls.batches) {
            SubmitStore::One o;
            for (const SemOp& w : b.waits) {
                VkSemaphore s = fromH64<VkSemaphore>(w.sem);
                const bool marker = w.sem == kHandIn1 || w.sem == kHandIn0;
                if (kRelay && marker) {
                    if (w.sem == kHandIn0 && !relayedTo0.count(w.value)) continue;  // not posted: the host waited
                    s = w.sem == kHandIn1 ? rt.relayIn1 : rt.relayIn0;
                } else if (w.sem == kHandIn1) {
                    s = in1[w.value];
                } else if (w.sem == kHandIn0) {
                    auto it = in0.find(w.value);
                    if (it == in0.end()) continue;  // hand-off failed: the host waited for GPU1 instead
                    s = it->second;
                }
                o.waitSems.push_back(s);
                o.waitVals.push_back(marker && !kRelay ? 0 : w.value);
                o.stages.push_back(stage32(w.stages));
            }
            for (uint64_t c : b.cmdbufs) o.cbs.push_back(fromH64<VkCommandBuffer>(c));
            for (const SemOp& sg : b.signals) {
                VkSemaphore s = fromH64<VkSemaphore>(sg.sem);
                if (kRelay && (sg.sem == kHandOut0 || sg.sem == kHandOut1)) {
                    s = sg.sem == kHandOut0 ? rt.relayOut0 : rt.relayOut1;
                    exportsHere.push_back({sg.value, VK_NULL_HANDLE});
                    handOut1Here |= sg.sem == kHandOut1;
                    o.sigSems.push_back(s);
                    o.sigVals.push_back(sg.value);
                    continue;
                }
                if (sg.sem == kHandOut0) {
                    s = takeSemaphore(d.next, d.device, rt.bridgeSrc, true, VK_NULL_HANDLE);
                    out0[sg.value] = s;
                    exportsHere.push_back({sg.value, s});
                } else if (sg.sem == kHandOut1) {
                    s = takeSemaphore(rt.twin, twinDev, rt.handSrc, true, VK_NULL_HANDLE);
                    out1[sg.value] = s;
                    exportsHere.push_back({sg.value, s});
                    handOut1Here = true;
                }
                if (!s) {
                    for (auto& [x, e] : exportsHere)
                        if (e) (ls.lane == Lane::Twin ? rt.handSrc : rt.bridgeSrc).free.push_back(e);
                    if (ls.lane == Lane::Twin) {
                        setRoute(rt, RouteState::Gpu0Only);
                        rt.note = "GPU0 only: no hand-off semaphore on GPU1";
                        return replay(true);
                    }
                    SubmitStore none;
                    return gpu0Failed(ls, VK_ERROR_OUT_OF_DEVICE_MEMORY, none, VK_NULL_HANDLE);
                }
                o.sigSems.push_back(s);
                o.sigVals.push_back(sg.sem == kHandOut0 || sg.sem == kHandOut1 ? 0 : sg.value);
            }
            st.ones.push_back(std::move(o));
        }
        st.finish();
        VkFence f = ls.fence ? fence : VK_NULL_HANDLE;
        const uint32_t n = static_cast<uint32_t>(st.infos.size());
        if (ls.lane == Lane::Twin) {
            VkResult r = rt.twin.QueueSubmit(d.twinDev.queue, n, st.infos.data(), VK_NULL_HANDLE);
            if (r != VK_SUCCESS) {
                for (auto& [x, s] : exportsHere)
                    if (s) rt.handSrc.free.push_back(s);  // never signalled
                setRoute(rt, RouteState::Gpu0Only);
                rt.note = "GPU0 only: the twin's submit failed (VkResult " + std::to_string(r) + ")";
                return replay(true);
            }
            twinSubmitted = anySubmitted = true;
            for (const PlanBatch& b : ls.batches)
                for (const SemOp& sg : b.signals)
                    if (sg.sem == h64(rt.twinDone)) rt.twinSubmitted = sg.value;
        } else {
            VkQueue q = ls.lane == Lane::Game ? rt.gameQueue : rt.orderQueue;
            VkResult r = d.next.QueueSubmit(q, n, st.infos.data(), f);
            if (r != VK_SUCCESS) {
                for (auto& [x, s] : exportsHere)
                    if (s) rt.bridgeSrc.free.push_back(s);  // never signalled
                return gpu0Failed(ls, r, st, f);
            }
            anySubmitted = true;
            gameLaneSubmitted |= ls.lane == Lane::Game;
            for (const PlanBatch& b : ls.batches)
                for (const SemOp& sg : b.signals) {
                    if (sg.sem == h64(rt.done0)) rt.done0Submitted = std::max(rt.done0Submitted, sg.value);
                    if (sg.sem == h64(rt.twinSeen)) rt.twinSeenSubmitted = std::max(rt.twinSeenSubmitted, sg.value);
                }
        }
        // hand-offs signalled by this submit
        for (auto& [num, src] : exportsHere) {
            if constexpr (kRelay) {
                using o2g::link::RelayEnd;
                const RelayEnd g0out{d.device, rt.relayOut0, d.next.WaitSemaphores, d.next.SignalSemaphore};
                const RelayEnd g0in{d.device, rt.relayIn0, d.next.WaitSemaphores, d.next.SignalSemaphore};
                const RelayEnd g1out{twinDev, rt.relayOut1, rt.twin.WaitSemaphores, rt.twin.SignalSemaphore};
                const RelayEnd g1in{twinDev, rt.relayIn1, rt.twin.WaitSemaphores, rt.twin.SignalSemaphore};
                const bool posted = rt.relay && (handOut1Here ? rt.relay->post(g1out, num, g0in, num)
                                                              : rt.relay->post(g0out, num, g1in, num));
                if (!posted) rt.relayPostFailed++;
                if (!posted && !handOut1Here) {
                    setRoute(rt, RouteState::Gpu0Only);
                    rt.note = "GPU0 only: the host relay took no hand-off to GPU1";
                    return replay(true);
                }
                if (!posted) {  // GPU1 -> GPU0: wait on the host, as after a failed hand-off below
                    VkSemaphoreWaitInfo wi{};
                    wi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
                    wi.semaphoreCount = 1;
                    wi.pSemaphores = &rt.twinDone;
                    wi.pValues = &num;
                    if (rt.twin.WaitSemaphores(twinDev, &wi, 5'000'000'000ull) != VK_SUCCESS) {
                        setRoute(rt, RouteState::Gpu0Only);
                        rt.note = "GPU0 only: GPU1 did not finish a batch after a failed hand-off";
                        return replay(true);
                    }
                    rt.note = "on (a hand-off to GPU0 failed once; the host waited)";
                    continue;
                }
                if (handOut1Here) relayedTo0.insert(num);
                rt.handoffs++;
                continue;
            }
            if (!handOut1Here) {  // bridge: GPU0 -> GPU1
                VkSemaphore dst = takeSemaphore(rt.twin, twinDev, rt.bridgeDst, false, rt.twinDone);
                if (!dst || !handOff(d.next, d.device, src, rt.twin, twinDev, dst)) {
                    setRoute(rt, RouteState::Gpu0Only);
                    rt.note = "GPU0 only: a hand-off to GPU1 failed";
                    return replay(true);
                }
                rt.bridgeSrc.free.push_back(src);  // the export unsignalled it
                rt.bridgeDst.busy.push_back({dst, bridgeUser[num]});
                in1[num] = dst;
            } else {  // GPU1 -> GPU0
                VkSemaphore dst = takeSemaphore(d.next, d.device, rt.handDst, false, rt.twinSeen);
                if (!dst || !handOff(rt.twin, twinDev, src, d.next, d.device, dst)) {
                    // the GPU1 work is submitted: wait for it on the host, then go on without the hand-off
                    VkSemaphoreWaitInfo wi{};
                    wi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
                    wi.semaphoreCount = 1;
                    wi.pSemaphores = &rt.twinDone;
                    wi.pValues = &num;
                    if (rt.twin.WaitSemaphores(twinDev, &wi, 5'000'000'000ull) != VK_SUCCESS) {
                        // GPU1 does not finish: the frame runs on GPU0 instead
                        setRoute(rt, RouteState::Gpu0Only);
                        rt.note = "GPU0 only: GPU1 did not finish a batch after a failed hand-off";
                        return replay(true);
                    }
                    rt.note = "on (a hand-off to GPU0 failed once; the host waited)";
                    continue;  // src keeps a pending signal: not reused
                }
                rt.handSrc.free.push_back(src);
                rt.handDst.busy.push_back({dst, num});
                in0[num] = dst;
            }
            rt.handoffs++;
        }
    }
    (void)twinSubmitted;
    return VK_SUCCESS;
}

// One game submit call on an active device.
VkResult routedSubmit(VkQueue queue, uint32_t count, std::vector<PlanBatch>* game, const std::string& why,
                      VkFence fence, const std::function<VkResult()>& down) {
    auto d = findDevice(keyOf(queue));
    if (!d) return VK_ERROR_DEVICE_LOST;  // only handed out for known devices; not reached
    Route& rt = d->route;
    std::unique_lock sl(rt.submit, std::defer_lock);
    if (rt.state != RouteState::Off) sl.lock();
    if (rt.state == RouteState::Off || rt.state == RouteState::Lost) {  // also when it changed while this call waited
        recordSubmit(*d, count);
        return down();
    }
    if (!rt.gameQueue) {
        std::lock_guard lk(d->m);
        auto it = d->queues.find(h64(queue));
        if (it != d->queues.end() && it->second.first == rt.family) rt.gameQueue = queue;
    }
    if (queue != rt.gameQueue) {  // other queues are not routed: their work stays on GPU0
        rt.otherQueueSubmits++;
        if (game) {  // an acquire semaphore waited here is no longer the layer's to wait
            std::lock_guard lk(d->m);
            for (const PlanBatch& b : *game)
                for (const SemOp& w : b.waits) {
                    rt.acquired.erase(w.sem);
                    rt.acquiredImage.erase(w.sem);
                }
        }
        recordSubmit(*d, count);
        return down();
    }
    if (!game) {
        // Something the plan does not handle: wait for the layer's own queues, then pass this and
        // every later call through unchanged.
        d->next.QueueWaitIdle(rt.orderQueue);
        if (rt.state == RouteState::On) rt.twin.QueueWaitIdle(d->twinDev.queue);
        setRoute(rt, RouteState::Off);
        rt.note = "off: " + why;
        recordSubmit(*d, count);
        return down();
    }
    // Where it runs (src/frame_track.h): the frame's GPU, GPU1's copies of what it reads, and
    // whether a write must reach both GPUs.
    const bool on = rt.state == RouteState::On;
    const bool warmup = d->routing.counts().frame == 0;
    SubmitFacts f;
    f.target = (on && d->routing.target() == Gpu::Gpu1) ? 1u : 0u;
    f.frameGpu = on ? rt.frameGpu : int8_t(-1);
    std::vector<uint64_t> cbs;
    for (const PlanBatch& b : *game) cbs.insert(cbs.end(), b.cmdbufs.begin(), b.cmdbufs.end());
    std::vector<CmdUses> usesHere, usesCaught;  // copies: the tracker runs after the submit, under m again
    std::vector<uint64_t> caught;               // the frame's GPU1-only command buffers, for a catch-up
    uint64_t stale1 = 0, stale0 = 0;
    bool content = false;
    std::unordered_set<uint64_t> acquired;
    {
        std::lock_guard lk(d->m);
        acquired = rt.acquired;
        content = d->content;
        f.twinsOk = on;
        for (uint64_t cb : cbs) {
            auto it = rt.twinCmds.find(cb);
            if (it == rt.twinCmds.end() || !it->second.ok) f.twinsOk = false;
            if (content) usesHere.push_back(it == rt.twinCmds.end() ? CmdUses{{}, true} : it->second.uses);
        }
        for (auto& [cb, gen] : rt.frameGpu1Only) {
            auto it = rt.twinCmds.find(cb);
            if (it == rt.twinCmds.end() || it->second.gen != gen) {
                f.catchUpOk = false;
                break;
            }
            caught.push_back(cb);
            if (content) usesCaught.push_back(it->second.uses);
        }
        if (content && on) {
            std::vector<const CmdUses*> u;
            for (const CmdUses& x : usesHere) u.push_back(&x);
            stale1 = d->track.stale(1, u);
            f.staleGpu1 = stale1 != 0;
            const uint32_t want = f.frameGpu < 0 ? f.target : static_cast<uint32_t>(f.frameGpu);
            f.both = f.twinsOk && !f.staleGpu1 && d->track.wantsBoth(want, u, warmup);
        }
    }
    auto twinCmd = [&](uint64_t cb) -> uint64_t {
        std::lock_guard lk(d->m);
        auto it = rt.twinCmds.find(cb);
        return it != rt.twinCmds.end() && it->second.ok ? h64(it->second.twin) : 0;
    };
    auto isAcquire = [&](uint64_t s) { return acquired.count(s) != 0; };
    SubmitChoice c;
    Plan p;
    std::vector<PlanBatch> withCatchUp;  // a moved frame: its GPU1-only command buffers first, then the game's
    const std::vector<PlanBatch>* batches = game;
    for (;;) {
        c = chooseSubmit(f);
        batches = game;
        if (c.mask == 3) {
            p = rt.planner.planBoth(*game, fence != VK_NULL_HANDLE, twinCmd);
        } else if (c.mask == 2) {
            p = rt.planner.plan(1, *game, fence != VK_NULL_HANDLE, twinCmd, isAcquire);
        } else {
            if (c.moved && !caught.empty()) {
                // after the order lane relayed the frame's GPU1 batches (their waits were taken there)
                PlanBatch cu;
                cu.cmdbufs = caught;
                cu.waits.push_back({h64(rt.twinSeen), rt.planner.counters().twin, kAllCommands});
                withCatchUp.assign(1, cu);
                withCatchUp.insert(withCatchUp.end(), game->begin(), game->end());
                batches = &withCatchUp;
            }
            p = rt.planner.plan(0, *batches, fence != VK_NULL_HANDLE, twinCmd, isAcquire);
        }
        if ((c.mask & 2) && !p.unsupported.empty() && f.twinsOk) {  // a twin went between the looks: GPU0
            f.twinsOk = false;
            continue;
        }
        break;
    }
    VkResult r = emitPlan(*d, p, *batches, fence);
    rt.planner.commit(p);  // also after a failure: a value a lane took is never used again (timelines only go up)
    if (r != VK_SUCCESS) return r;  // routing is lost; the driver's error, unchanged
    (c.frameGpu == 1 && !rt.replayedOnGpu0 ? rt.routedGpu1 : rt.routedGpu0)++;  // where the work went
    rt.bridges += p.bridges;
    rt.acquireMoved += p.acquireWaitsMoved;
    if (c.fallback) rt.fallbacks++;
    if (c.mask == 3) {
        rt.broadcasts++;
        if (warmup) rt.warmupBroadcasts++;
    }
    if (c.held) rt.submitsHeld++;
    if (on && f.frameGpu < 0 && c.frameGpu == 1) rt.framesGpu1++;
    if (c.moved) {
        rt.framesMoved++;
        rt.cmdBuffersCaughtUp += caught.size();
        rt.frameGpu1 = false;  // GPU0 has the whole frame: nothing crosses
        rt.note = "on (a GPU1 frame moved to GPU0: a later submit could not run on GPU1)";
    }
    if (c.split) {
        rt.framesSplit++;
        rt.frameSplit = true;
        rt.frameGpu1 = false;
        rt.note = "on (a frame was split across the GPUs: a command buffer was recorded again before its frame moved)";
    }
    const uint32_t wantNow = f.frameGpu < 0 ? f.target : static_cast<uint32_t>(f.frameGpu);
    if (f.staleGpu1 && wantNow == 1) rt.staleGpu1++;
    const bool stillOn = on && rt.state == RouteState::On;  // a failed lane may have ended routing (replayed on GPU0)
    if (stillOn) {
        rt.frameGpu = c.frameGpu;
        if (c.frameGpu == 1) {
            rt.frameGpu1 = true;
            if (c.mask == 2)
                for (uint64_t cb : cbs) {
                    std::lock_guard lk(d->m);
                    auto it = rt.twinCmds.find(cb);
                    rt.frameGpu1Only.push_back({cb, it == rt.twinCmds.end() ? 0 : it->second.gen});
                }
        } else {
            rt.frameGpu1Only.clear();
        }
    } else {
        rt.frameGpu = -1;
        rt.frameGpu1Only.clear();
    }
    {
        std::lock_guard lk(d->m);
        if (content && stillOn) {
            std::vector<const CmdUses*> u, cu;
            for (const CmdUses& x : usesHere) u.push_back(&x);
            for (const CmdUses& x : usesCaught) cu.push_back(&x);
            if (c.moved) {
                stale0 = d->track.stale(0, cu);
                d->track.ran(3, cu);  // GPU1 ran them earlier in the frame, GPU0 now
            }
            if (c.mask & 1)
                if (uint64_t s0 = d->track.stale(0, u)) stale0 = s0;
            if (stale0) {
                rt.staleGpu0++;  // GPU0 reads an image only GPU1 has: shown as GPU0 has it (no copy-across yet)
                d->track.markKept(stale0);
            }
            if (stale1 && wantNow == 1) d->track.markKept(stale1);  // it kept GPU1 off: its next write reaches both
            d->track.ran(c.mask, u);
        }
        for (const PlanBatch& b : *game)
            for (const SemOp& w : b.waits) {
                rt.acquired.erase(w.sem);
                rt.acquiredImage.erase(w.sem);
            }
    }
    recordSubmit(*d, count, c.frameGpu == 1 && stillOn ? Gpu::Gpu1 : Gpu::Gpu0);
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL QueueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo* pSubmits,
                                           VkFence fence) {
    auto d = findDevice(keyOf(queue));
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    std::vector<PlanBatch> game;
    std::string why;
    bool ok = d->route.state == RouteState::Off || toPlan(count, pSubmits, game, why);
    return seen(routedSubmit(queue, count, ok ? &game : nullptr, why, fence,
                             [&] { return d->next.QueueSubmit(queue, count, pSubmits, fence); }));
}

VKAPI_ATTR VkResult VKAPI_CALL QueueSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2* pSubmits,
                                            VkFence fence) {
    auto d = findDevice(keyOf(queue));
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    std::vector<PlanBatch> game;
    std::string why;
    bool ok = d->route.state == RouteState::Off || toPlan(count, pSubmits, game, why);
    return seen(routedSubmit(queue, count, ok ? &game : nullptr, why, fence,
                             [&] { return d->next.QueueSubmit2(queue, count, pSubmits, fence); }));
}

VKAPI_ATTR VkResult VKAPI_CALL QueueSubmit2KHR(VkQueue queue, uint32_t count, const VkSubmitInfo2* pSubmits,
                                               VkFence fence) {
    auto d = findDevice(keyOf(queue));
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    std::vector<PlanBatch> game;
    std::string why;
    bool ok = d->route.state == RouteState::Off || toPlan(count, pSubmits, game, why);
    return seen(routedSubmit(queue, count, ok ? &game : nullptr, why, fence,
                             [&] { return d->next.QueueSubmit2KHR(queue, count, pSubmits, fence); }));
}

// Both GPUs: the game's queue, the order queue, the twin's queue.
VKAPI_ATTR VkResult VKAPI_CALL QueueWaitIdle(VkQueue queue) {
    auto d = findDevice(keyOf(queue));
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    VkResult r = d->next.QueueWaitIdle(queue);
    Route& rt = d->route;
    if (r == VK_SUCCESS && rt.state != RouteState::Off && queue == rt.gameQueue) {
        std::lock_guard sl(rt.submit);
        r = d->next.QueueWaitIdle(rt.orderQueue);
        if (r == VK_SUCCESS && rt.state == RouteState::On) r = rt.twin.QueueWaitIdle(d->twinDev.queue);
    }
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL DeviceWaitIdle(VkDevice device) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    VkResult r = d->next.DeviceWaitIdle(device);
    Route& rt = d->route;
    if (r == VK_SUCCESS && rt.state == RouteState::On) r = rt.twin.DeviceWaitIdle(d->twinDev.device);
    return r;
}

// ---- twin command buffers (routing on only) ---------------------------------------
// Each command buffer of the routed family has a twin on GPU1, begun, ended
// and reset with it. Commands recorded into it are not mirrored yet, so a
// GPU1 frame runs empty command buffers (fake driver only; README).
VKAPI_ATTR VkResult VKAPI_CALL CreateCommandPool(VkDevice device, const VkCommandPoolCreateInfo* ci,
                                                 const VkAllocationCallbacks* pAllocator, VkCommandPool* pPool) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    VkResult r = d->next.CreateCommandPool(device, ci, pAllocator, pPool);
    Route& rt = d->route;
    if (r != VK_SUCCESS || rt.state != RouteState::On || ci->queueFamilyIndex != rt.family ||
        (ci->flags & VK_COMMAND_POOL_CREATE_PROTECTED_BIT))
        return r;
    VkCommandPoolCreateInfo tci = *ci;
    tci.pNext = nullptr;
    VkCommandPool tp = VK_NULL_HANDLE;
    if (rt.twin.CreateCommandPool(d->twinDev.device, &tci, nullptr, &tp) == VK_SUCCESS) {
        gOwnPools++;
        std::lock_guard lk(d->m);
        rt.twinPools[h64(*pPool)] = tp;
    }
    return r;
}

VKAPI_ATTR void VKAPI_CALL DestroyCommandPool(VkDevice device, VkCommandPool pool,
                                              const VkAllocationCallbacks* pAllocator) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded();
    Route& rt = d->route;
    VkCommandPool tp = VK_NULL_HANDLE;
    {
        std::lock_guard lk(d->m);
        auto it = rt.twinPools.find(h64(pool));
        if (it != rt.twinPools.end()) {
            tp = it->second;
            rt.twinPools.erase(it);
            for (auto c = rt.twinCmds.begin(); c != rt.twinCmds.end();)
                c = c->second.pool == h64(pool) ? rt.twinCmds.erase(c) : std::next(c);
        }
    }
    if (tp) rt.twin.DestroyCommandPool(d->twinDev.device, tp, nullptr);
    d->next.DestroyCommandPool(device, pool, pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL ResetCommandPool(VkDevice device, VkCommandPool pool, VkCommandPoolResetFlags flags) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    VkResult r = d->next.ResetCommandPool(device, pool, flags);
    Route& rt = d->route;
    VkCommandPool tp = VK_NULL_HANDLE;
    {
        std::lock_guard lk(d->m);
        auto it = rt.twinPools.find(h64(pool));
        if (it != rt.twinPools.end()) tp = it->second;
    }
    if (tp) {
        bool ok = rt.twin.ResetCommandPool(d->twinDev.device, tp, flags) == VK_SUCCESS;
        std::lock_guard lk(d->m);
        for (auto& [c, t] : rt.twinCmds)
            if (t.pool == h64(pool)) {
                t.ok = ok;
                t.gen = ++gCmdGen;
                t.uses.clear();
            }
    }
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL AllocateCommandBuffers(VkDevice device, const VkCommandBufferAllocateInfo* ai,
                                                      VkCommandBuffer* pCmd) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    VkResult r = d->next.AllocateCommandBuffers(device, ai, pCmd);
    Route& rt = d->route;
    if (r != VK_SUCCESS || ai->level != VK_COMMAND_BUFFER_LEVEL_PRIMARY || !d->setLoaderData) return r;
    VkCommandPool tp = VK_NULL_HANDLE;
    {
        std::lock_guard lk(d->m);
        auto it = rt.twinPools.find(h64(ai->commandPool));
        if (it != rt.twinPools.end()) tp = it->second;
    }
    if (!tp) return r;
    VkCommandBufferAllocateInfo tai = *ai;
    tai.pNext = nullptr;
    tai.commandPool = tp;
    std::vector<VkCommandBuffer> tw(ai->commandBufferCount);
    if (rt.twin.AllocateCommandBuffers(d->twinDev.device, &tai, tw.data()) != VK_SUCCESS) return r;  // no twins
    std::lock_guard lk(d->m);
    for (uint32_t i = 0; i < ai->commandBufferCount; ++i) {
        // a command buffer the loader's trampoline did not make needs its dispatch pointer
        bool ok = d->setLoaderData(d->twinDev.device, tw[i]) == VK_SUCCESS;
        Route::TwinCmd& t = rt.twinCmds[h64(pCmd[i])];
        t = {};
        t.twin = tw[i], t.pool = h64(ai->commandPool), t.ok = ok, t.gen = ++gCmdGen;
    }
    return r;
}

VKAPI_ATTR void VKAPI_CALL FreeCommandBuffers(VkDevice device, VkCommandPool pool, uint32_t n,
                                              const VkCommandBuffer* pCmd) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded();
    Route& rt = d->route;
    std::vector<VkCommandBuffer> tw;
    VkCommandPool tp = VK_NULL_HANDLE;
    {
        std::lock_guard lk(d->m);
        auto pit = rt.twinPools.find(h64(pool));
        if (pit != rt.twinPools.end()) tp = pit->second;
        for (uint32_t i = 0; i < n; ++i) {
            auto it = rt.twinCmds.find(h64(pCmd[i]));
            if (it == rt.twinCmds.end()) continue;
            tw.push_back(it->second.twin);
            rt.twinCmds.erase(it);
        }
    }
    if (tp && !tw.empty()) rt.twin.FreeCommandBuffers(d->twinDev.device, tp, static_cast<uint32_t>(tw.size()), tw.data());
    d->next.FreeCommandBuffers(device, pool, n, pCmd);
}

// The twin of `cb`, if it has one.
std::pair<std::shared_ptr<DeviceState>, VkCommandBuffer> twinOf(VkCommandBuffer cb) {
    auto d = findDevice(keyOf(cb));
    if (!d) return {nullptr, VK_NULL_HANDLE};
    std::lock_guard lk(d->m);
    auto it = d->route.twinCmds.find(h64(cb));
    return {d, it == d->route.twinCmds.end() ? VK_NULL_HANDLE : it->second.twin};
}
void markTwin(DeviceState& d, VkCommandBuffer cb, bool ok, bool reset) {
    std::lock_guard lk(d.m);
    auto it = d.route.twinCmds.find(h64(cb));
    if (it == d.route.twinCmds.end()) return;
    it->second.ok = reset ? ok : (it->second.ok && ok);
    if (reset) {  // a new recording (begin or reset): a catch-up cannot use the old one
        it->second.gen = ++gCmdGen;
        it->second.uses.clear();
    }
}

VKAPI_ATTR VkResult VKAPI_CALL BeginCommandBuffer(VkCommandBuffer cb, const VkCommandBufferBeginInfo* info) {
    auto [d, tw] = twinOf(cb);
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    VkResult r = d->next.BeginCommandBuffer(cb, info);
    if (tw && r == VK_SUCCESS) {
        VkCommandBufferBeginInfo tb = *info;
        tb.pNext = nullptr;
        tb.pInheritanceInfo = nullptr;  // primary only
        markTwin(*d, cb, d->route.twin.BeginCommandBuffer(tw, &tb) == VK_SUCCESS, true);
        if (d->content) {  // a new recording: blocked only by what it records (or a stop)
            std::lock_guard lk(d->m);
            auto it = d->route.twinCmds.find(h64(cb));
            if (it != d->route.twinCmds.end()) it->second.why.clear();
            if (!d->contentStop.empty()) blockTwinLocked(*d, cb, d->contentStop);
            else if (info && info->pNext) blockTwinLocked(*d, cb, "vkBeginCommandBuffer: a struct chained to the begin info");
        }
    }
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL EndCommandBuffer(VkCommandBuffer cb) {
    auto [d, tw] = twinOf(cb);
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    VkResult r = d->next.EndCommandBuffer(cb);
    if (tw) markTwin(*d, cb, r == VK_SUCCESS && d->route.twin.EndCommandBuffer(tw) == VK_SUCCESS, false);
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL ResetCommandBuffer(VkCommandBuffer cb, VkCommandBufferResetFlags flags) {
    auto [d, tw] = twinOf(cb);
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    VkResult r = d->next.ResetCommandBuffer(cb, flags);
    if (tw) markTwin(*d, cb, d->route.twin.ResetCommandBuffer(tw, flags) == VK_SUCCESS, true);
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL CreateSwapchainKHR(VkDevice device, const VkSwapchainCreateInfoKHR* ci,
                                                  const VkAllocationCallbacks* pAllocator, VkSwapchainKHR* pSc) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    Route& rt = d->route;
    // With routing on the link copies GPU1's frames into the swapchain's images: they need
    // transfer-destination use, if the surface allows it (otherwise no frame can cross).
    VkSwapchainCreateInfoKHR mine{};
    const VkSwapchainCreateInfoKHR* use = ci;
    bool landable = false;
    if (ci && rt.state == RouteState::On) {
        landable = (ci->imageUsage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) != 0;
        VkSurfaceCapabilitiesKHR caps{};
        if (!landable && d->surfaceCaps && d->surfaceCaps(d->gamePd, ci->surface, &caps) == VK_SUCCESS &&
            (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
            mine = *ci;
            mine.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            use = &mine;
            landable = true;
        }
    }
    VkResult r = seen(d->next.CreateSwapchainKHR(device, use, pAllocator, pSc));
    if (r == VK_SUCCESS) gSwapchains++;
    if (r == VK_SUCCESS && ci && rt.state != RouteState::Off) {
        std::lock_guard sl(rt.submit);
        if (rt.state == RouteState::On) {
            Route::SwapTwin st;
            std::string why = "the swapchain's images cannot take the link's copy (no transfer-destination use)";
            if (landable && (reuseSwapTwin(*d, *pSc, *ci, st) || makeSwapTwin(*d, *pSc, *ci, st, why))) {
                rt.swaps[h64(*pSc)] = std::move(st);
                std::lock_guard lk(d->m);
                refreshSwapTwins(*d);
            } else {
                // GPU1 frames could not be shown: the rest of the frames stay on GPU0
                setRoute(rt, RouteState::Gpu0Only);
                rt.note = "GPU0 only: " + why;
            }
        }
    }
    if (r == VK_SUCCESS && ci) {
        std::lock_guard lk(d->m);
        d->book.created(h64(*pSc), ci->imageExtent.width, ci->imageExtent.height, ci->imageFormat,
                        ci->minImageCount);
    }
    return r;
}

VKAPI_ATTR void VKAPI_CALL DestroySwapchainKHR(VkDevice device, VkSwapchainKHR sc,
                                               const VkAllocationCallbacks* pAllocator) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded();
    Route& rt = d->route;
    // The link's last move into this swapchain's images lands first (own
    // timeline, with a timeout); the driver retires the swapchain and its
    // presents; then the layer's objects for it go (only if the link drained).
    Route::SwapTwin st;
    bool have = false, drained = true;
    if (rt.state != RouteState::Off || rt.presentTl) {
        std::lock_guard sl(rt.submit);
        auto it = rt.swaps.find(h64(sc));
        if (it != rt.swaps.end()) {
            st = std::move(it->second);
            rt.swaps.erase(it);
            {
                std::lock_guard lk(d->m);
                refreshSwapTwins(*d);
            }
            have = true;
            drained = (!st.link || st.link->drain(0, 5'000'000'000ull)) && waitPresented(*d, st.lastPresent);
            if (!drained) rt.note += "; a swapchain's twin images are left in place (the link did not drain)";
        }
        std::lock_guard lk(d->m);
        for (auto a = rt.acquiredImage.begin(); a != rt.acquiredImage.end();)
            a = a->second.first == h64(sc) ? rt.acquiredImage.erase(a) : std::next(a);
    }
    {
        std::lock_guard lk(d->m);
        d->book.destroyed(h64(sc));
    }
    d->next.DestroySwapchainKHR(device, sc, pAllocator);
    if (have) {
        std::lock_guard sl(rt.submit);
        if (drained) destroySwapTwin(*d, st);
        if (st.link) st.link->shutdown(drained);  // not drained: left in place (rule 2)
    }
}

VKAPI_ATTR VkResult VKAPI_CALL GetSwapchainImagesKHR(VkDevice device, VkSwapchainKHR sc, uint32_t* pCount,
                                                     VkImage* pImages) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    VkResult r = d->next.GetSwapchainImagesKHR(device, sc, pCount, pImages);
    if (r == VK_SUCCESS && pImages && pCount) {  // a complete list only
        std::vector<uint64_t> imgs(*pCount);
        for (uint32_t i = 0; i < *pCount; ++i) imgs[i] = h64(pImages[i]);
        std::lock_guard lk(d->m);
        d->book.images(h64(sc), *pCount, imgs.data());
    }
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL AcquireNextImageKHR(VkDevice device, VkSwapchainKHR sc, uint64_t timeout,
                                                   VkSemaphore sem, VkFence fence, uint32_t* pIndex) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    VkResult r = seen(d->next.AcquireNextImageKHR(device, sc, timeout, sem, fence, pIndex));
    if ((r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) && pIndex) {
        std::lock_guard lk(d->m);
        d->book.acquired(h64(sc), *pIndex);
        if (sem && d->route.state != RouteState::Off) {
            d->route.acquired.insert(h64(sem));
            d->route.acquiredImage[h64(sem)] = {h64(sc), *pIndex};
        }
    }
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL AcquireNextImage2KHR(VkDevice device, const VkAcquireNextImageInfoKHR* info,
                                                    uint32_t* pIndex) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    VkResult r = seen(d->next.AcquireNextImage2KHR(device, info, pIndex));
    if ((r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) && pIndex && info) {
        std::lock_guard lk(d->m);
        d->book.acquired(h64(info->swapchain), *pIndex);
        if (info->semaphore && d->route.state != RouteState::Off) {
            d->route.acquired.insert(h64(info->semaphore));
            d->route.acquiredImage[h64(info->semaphore)] = {h64(info->swapchain), *pIndex};
        }
    }
    return r;
}

// The frame boundary of the AFR design.
// A GPU1 frame's images go to GPU0 over the link; the present then waits
// for them (and the game's semaphores) through one semaphore of the layer's.
// False: present as the game asked (the image GPU0 has is shown).
// A present-path submit on GPU0 failed: out of memory -> GPU0 only; otherwise routing is lost.
void presentFailed(DeviceState& d, VkResult r, const char* what) {
    Route& rt = d.route;
    const bool oom = r == VK_ERROR_OUT_OF_HOST_MEMORY || r == VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (!oom) d.next.QueueWaitIdle(rt.orderQueue);  // as at any loss: the order lane's work first
    setRoute(rt, oom ? RouteState::Gpu0Only : RouteState::Lost);
    rt.note = std::string(oom ? "GPU0 only: " : "lost: ") + what + " (VkResult " + std::to_string(r) + ")";
}

// `taken`: when the frame does not cross after all, semaphores of the game's present
// the layer already waited (the present goes down without them).
bool crossFrame(DeviceState& d, VkQueue presentQueue, const VkPresentInfoKHR& pi, VkSemaphore& ready,
                std::vector<VkSemaphore>& taken) {
    Route& rt = d.route;
    if (!pi.swapchainCount || !pi.pSwapchains || !pi.pImageIndices) return false;
    {
        // the copy-in runs in the routed family: a present from another family is not crossed
        std::lock_guard lk(d.m);
        auto q = d.queues.find(h64(presentQueue));
        if (q == d.queues.end() || q->second.first != rt.family) {
            rt.note = "on (a present from another queue family was not crossed)";
            return false;
        }
    }
    std::vector<Route::SwapTwin*> sts;
    for (uint32_t i = 0; i < pi.swapchainCount; ++i) {
        auto it = rt.swaps.find(h64(pi.pSwapchains[i]));
        if (it == rt.swaps.end() || !it->second.link || pi.pImageIndices[i] >= it->second.twins.size()) {
            rt.note = "on (a present to a swapchain without twin images was not crossed)";
            return false;
        }
        sts.push_back(&it->second);
    }
    // acquire semaphores of these images no submit waited (the game's present may wait them):
    // the copies into the images wait them, through a gate batch on the order lane
    std::vector<VkSemaphore> acq;
    {
        std::lock_guard lk(d.m);
        for (auto a = rt.acquiredImage.begin(); a != rt.acquiredImage.end();) {
            bool mine = false;
            for (uint32_t i = 0; i < pi.swapchainCount; ++i)
                mine |= a->second.first == h64(pi.pSwapchains[i]) && a->second.second == pi.pImageIndices[i];
            if (mine) {
                acq.push_back(fromH64<VkSemaphore>(a->first));
                rt.acquired.erase(a->first);
                a = rt.acquiredImage.erase(a);
            } else {
                ++a;
            }
        }
    }
    auto putBack = [&] {  // the game's present goes down as it is, with them
        std::lock_guard lk(d.m);
        for (VkSemaphore s : acq) rt.acquired.insert(h64(s));
    };
    // the swapchain images are free once the order lane passed the frame's relays (they waited
    // the acquires), and once the acquires no submit waited were waited
    VkSemaphore freeSem = rt.twinSeen;
    uint64_t freeVal = rt.twinSubmitted;
    if (!acq.empty()) {
        SubmitStore gs;
        SubmitStore::One g;
        for (VkSemaphore s : acq) {
            g.waitSems.push_back(s);
            g.waitVals.push_back(0);
            g.stages.push_back(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        }
        g.waitSems.push_back(rt.twinSeen);
        g.waitVals.push_back(rt.twinSubmitted);
        g.stages.push_back(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        g.sigSems.push_back(rt.gateTl);
        g.sigVals.push_back(rt.gates + 1);
        gs.ones.push_back(std::move(g));
        gs.finish();
        if (const VkResult gr = d.next.QueueSubmit(rt.orderQueue, 1, gs.infos.data(), VK_NULL_HANDLE); gr != VK_SUCCESS) {
            presentFailed(d, gr, "the wait for an acquire on the order queue failed");
            putBack();
            return false;
        }
        rt.gates++;
        freeSem = rt.gateTl;
        freeVal = rt.gates;
    }
    std::vector<LinkTicket> tickets;
    for (uint32_t i = 0; i < pi.swapchainCount; ++i) {
        Route::SwapTwin& st = *sts[i];
        uint32_t idx = pi.pImageIndices[i];
        LinkTicket t;
        bool gpu1 = false;
        // GPU1's frame is done at twinDone >= its last batch
        if (!st.link->send(st.twins[idx], rt.twinDone, rt.twinSubmitted, st.images[idx], freeSem, freeVal, st.extent,
                           st.format, t, gpu1)) {
            bool onGpu0 = false;
            const VkResult le = st.link->lastError(onGpu0);
            if (onGpu0 && le != VK_ERROR_OUT_OF_HOST_MEMORY && le != VK_ERROR_OUT_OF_DEVICE_MEMORY) {
                presentFailed(d, le, "the link's copy into GPU0 failed");  // lost; the order lane is idle
                taken = acq;  // the gate's acquires (if any) were waited: the present goes without them
                return false;
            } else {
                setRoute(rt, RouteState::Gpu0Only);
                rt.note = "GPU0 only: the link failed";
            }
            if (tickets.empty() && acq.empty()) return false;
            // an earlier swapchain's image is on its way, or the gate took the acquires: the
            // present waits the ready batch (an image not copied shows what GPU0 left in it)
            break;
        }
        st.lastLink = t.value;
        tickets.push_back(t);
        rt.crossings++;
    }
    // the present waits for the game's semaphores and the images, on the order lane
    SubmitStore store;
    SubmitStore::One o;
    for (uint32_t i = 0; i < pi.waitSemaphoreCount; ++i) {
        if (std::find(acq.begin(), acq.end(), pi.pWaitSemaphores[i]) != acq.end()) continue;  // the gate waited it
        o.waitSems.push_back(pi.pWaitSemaphores[i]);
        o.waitVals.push_back(0);
        o.stages.push_back(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    }
    for (const LinkTicket& t : tickets) {  // each swapchain's image landed
        o.waitSems.push_back(t.landed);
        o.waitVals.push_back(t.value);
        o.stages.push_back(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    }
    ready = sts[0]->ready[pi.pImageIndices[0]];
    o.sigSems.push_back(ready);
    o.sigVals.push_back(0);
    o.sigSems.push_back(rt.presentTl);
    o.sigVals.push_back(rt.presentsCrossed + 1);
    store.ones.push_back(std::move(o));
    store.finish();
    if (const VkResult pr = d.next.QueueSubmit(rt.orderQueue, 1, store.infos.data(), VK_NULL_HANDLE); pr != VK_SUCCESS) {
        // the game's own present semaphores were not consumed; the acquires the gate took were:
        // once the order lane is idle (the gate and the copies ran), present without them
        presentFailed(d, pr, "the present's wait on the order queue failed");
        d.next.QueueWaitIdle(rt.orderQueue);
        taken = acq;
        return false;
    }
    rt.presentsCrossed++;
    for (Route::SwapTwin* st : sts) st->lastPresent = rt.presentsCrossed;
    return true;
}

// OPEN2GPU_LOG=2 on a device without the hooks: note the time, call down.
VKAPI_ATTR VkResult VKAPI_CALL TimedPresent(VkQueue queue, const VkPresentInfoKHR* pPresentInfo) {
    auto d = findDevice(keyOf(queue));
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    gGaps.note(nowNs());
    VkResult r = seen(d->next.QueuePresentKHR(queue, pPresentInfo));
    gPresents++;
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL QueuePresentKHR(VkQueue queue, const VkPresentInfoKHR* pPresentInfo) {
    auto d = findDevice(keyOf(queue));
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    if (gLogTiming.load(std::memory_order_relaxed)) gGaps.note(nowNs());
    Route& rt = d->route;
    VkResult r;
    if (rt.state != RouteState::Off && pPresentInfo) {
        std::lock_guard sl(rt.submit);
        VkSemaphore ready = VK_NULL_HANDLE;
        bool crossed = false;
        std::vector<VkSemaphore> taken;
        if (rt.frameGpu1) {
            if (rt.state == RouteState::On)
                crossed = crossFrame(*d, queue, *pPresentInfo, ready, taken);
            if (!crossed) rt.crossSkipped++;
        }
        rt.frameGpu1 = false;
        rt.frameGpu = -1;  // the next submit starts a new frame (src/frame_track.h)
        rt.frameSplit = false;
        rt.frameGpu1Only.clear();
        if (crossed) {
            VkPresentInfoKHR mine = *pPresentInfo;
            mine.waitSemaphoreCount = 1;
            mine.pWaitSemaphores = &ready;
            r = d->next.QueuePresentKHR(queue, &mine);  // GPU0 only: the game's queue and swapchain
        } else if (!taken.empty()) {
            std::vector<VkSemaphore> waits;
            for (uint32_t i = 0; i < pPresentInfo->waitSemaphoreCount; ++i)
                if (std::find(taken.begin(), taken.end(), pPresentInfo->pWaitSemaphores[i]) == taken.end())
                    waits.push_back(pPresentInfo->pWaitSemaphores[i]);
            VkPresentInfoKHR mine = *pPresentInfo;
            mine.waitSemaphoreCount = static_cast<uint32_t>(waits.size());
            mine.pWaitSemaphores = waits.data();
            r = d->next.QueuePresentKHR(queue, &mine);
        } else {
            r = d->next.QueuePresentKHR(queue, pPresentInfo);
        }
    } else {
        r = d->next.QueuePresentKHR(queue, pPresentInfo);
    }
    seen(r);
    gPresents++;
    std::lock_guard lk(d->m);
    if (pPresentInfo && pPresentInfo->pSwapchains && pPresentInfo->pImageIndices)
        for (uint32_t i = 0; i < pPresentInfo->swapchainCount; ++i)
            d->book.presented(h64(pPresentInfo->pSwapchains[i]), pPresentInfo->pImageIndices[i]);
    d->routing.recordPresent();
    d->route.presents.fetch_add(1, std::memory_order_relaxed);
    if (d->content) d->track.endFrame();
    return r;
}

// ---- the content slice (OPEN2GPU_AFR_CONTENT=1; src/twin_content.h) -----------------
// Every vkCmd* the slice does not record again: blocks the twin, then the next layer's command.
template <uint32_t I, class F>
struct BlockCmd;
template <uint32_t I, class R, class... A>
struct BlockCmd<I, R(VKAPI_PTR*)(VkCommandBuffer, A...)> {
    static VKAPI_ATTR R VKAPI_CALL fn(VkCommandBuffer cb, A... a) {
        auto d = findDevice(keyOf(cb));
        if (!d) return R();
        {
            std::lock_guard lk(d->m);
            noteUnknownLocked(*d, cb);  // it may write any image; the layer cannot see which
            blockTwinLocked(*d, cb, std::string(kCmdNames[I]) + " is not recorded on GPU1");
        }
        auto next = reinterpret_cast<R(VKAPI_PTR*)(VkCommandBuffer, A...)>(d->cmdNext[I].load());
        return next(cb, a...);
    }
};
PFN_vkVoidFunction blockCmd(uint32_t id) {
    static const PFN_vkVoidFunction table[] = {
#define O2G_X(n) reinterpret_cast<PFN_vkVoidFunction>(&BlockCmd<kCmd_##n, PFN_##n>::fn),
        O2G_VK_CMDS(O2G_X)
#undef O2G_X
    };
    return id < kCmdCount ? table[id] : nullptr;
}

// Recorded again: barriers (images only, same queue family), clears, image copies.
bool barrierOk(uint32_t src, uint32_t dst) {
    return src == dst || src == VK_QUEUE_FAMILY_IGNORED || dst == VK_QUEUE_FAMILY_IGNORED;
}
VKAPI_ATTR void VKAPI_CALL CmdPipelineBarrier(VkCommandBuffer cb, VkPipelineStageFlags s0, VkPipelineStageFlags s1,
                                              VkDependencyFlags dep, uint32_t nm, const VkMemoryBarrier* mb,
                                              uint32_t nb, const VkBufferMemoryBarrier* bb, uint32_t ni,
                                              const VkImageMemoryBarrier* ib) {
    auto d = findDevice(keyOf(cb));
    if (!d) return notForwarded();
    d->next.CmdPipelineBarrier(cb, s0, s1, dep, nm, mb, nb, bb, ni, ib);
    std::vector<VkImageMemoryBarrier> tb(ib, ib + ni);
    std::vector<VkBufferMemoryBarrier> tbb(bb, bb + nb);
    VkCommandBuffer tw;
    {
        std::lock_guard lk(d->m);
        for (uint32_t i = 0; i < ni; ++i)
            if (ib[i].oldLayout == VK_IMAGE_LAYOUT_UNDEFINED) noteUseLocked(*d, cb, ib[i].image, Use::Discard);
        tw = okTwinLocked(*d, cb);
        if (!tw) return;
        std::string why;
        for (uint32_t i = 0; i < nm && why.empty(); ++i)
            if (mb[i].pNext) why = "vkCmdPipelineBarrier: a struct chained to a memory barrier";
        for (uint32_t i = 0; i < nb && why.empty(); ++i) {
            if (tbb[i].pNext) why = "vkCmdPipelineBarrier: a struct chained to a buffer barrier";
            else if (!barrierOk(tbb[i].srcQueueFamilyIndex, tbb[i].dstQueueFamilyIndex))
                why = "vkCmdPipelineBarrier: a queue family ownership transfer";
            else if (uint64_t t = d->mirror.buffer(h64(tbb[i].buffer), why)) tbb[i].buffer = reinterpret_cast<VkBuffer>(t);
            else why = "vkCmdPipelineBarrier: " + why;
        }
        for (uint32_t i = 0; i < ni && why.empty(); ++i) {
            if (tb[i].pNext) why = "vkCmdPipelineBarrier: a struct chained to an image barrier";
            else if (!barrierOk(tb[i].srcQueueFamilyIndex, tb[i].dstQueueFamilyIndex))
                why = "vkCmdPipelineBarrier: a queue family ownership transfer";
            else if (uint64_t t = d->mirror.image(h64(tb[i].image), why)) tb[i].image = reinterpret_cast<VkImage>(t);
            else why = "vkCmdPipelineBarrier: " + why;
        }
        if (!why.empty()) return blockTwinLocked(*d, cb, why);
        d->cmdsReplayed++;
    }
    d->route.twin.CmdPipelineBarrier(tw, s0, s1, dep, nm, mb, nb, tbb.data(), ni, tb.data());
}

VKAPI_ATTR void VKAPI_CALL CmdPipelineBarrier2(VkCommandBuffer cb, const VkDependencyInfo* di) {
    auto d = findDevice(keyOf(cb));
    if (!d) return notForwarded();
    d->next.CmdPipelineBarrier2(cb, di);  // the 1.3 name, or the KHR one (DeviceDispatch::fill)
    if (!di) return;
    std::vector<VkImageMemoryBarrier2> tb(di->pImageMemoryBarriers, di->pImageMemoryBarriers + di->imageMemoryBarrierCount);
    std::vector<VkBufferMemoryBarrier2> tbb(di->pBufferMemoryBarriers,
                                           di->pBufferMemoryBarriers + di->bufferMemoryBarrierCount);
    VkCommandBuffer tw;
    {
        std::lock_guard lk(d->m);
        for (const auto& b : tb)
            if (b.oldLayout == VK_IMAGE_LAYOUT_UNDEFINED) noteUseLocked(*d, cb, b.image, Use::Discard);
        tw = okTwinLocked(*d, cb);
        if (!tw) return;
        std::string why;
        if (di->pNext) why = "vkCmdPipelineBarrier2: a struct chained to the dependency info";
        for (uint32_t i = 0; i < di->memoryBarrierCount && why.empty(); ++i)
            if (di->pMemoryBarriers[i].pNext) why = "vkCmdPipelineBarrier2: a struct chained to a memory barrier";
        for (auto& b : tbb) {
            if (!why.empty()) break;
            if (b.pNext) why = "vkCmdPipelineBarrier2: a struct chained to a buffer barrier";
            else if (!barrierOk(b.srcQueueFamilyIndex, b.dstQueueFamilyIndex))
                why = "vkCmdPipelineBarrier2: a queue family ownership transfer";
            else if (uint64_t t = d->mirror.buffer(h64(b.buffer), why)) b.buffer = reinterpret_cast<VkBuffer>(t);
            else why = "vkCmdPipelineBarrier2: " + why;
        }
        for (auto& b : tb) {
            if (!why.empty()) break;
            if (b.pNext) why = "vkCmdPipelineBarrier2: a struct chained to an image barrier";
            else if (!barrierOk(b.srcQueueFamilyIndex, b.dstQueueFamilyIndex))
                why = "vkCmdPipelineBarrier2: a queue family ownership transfer";
            else if (uint64_t t = d->mirror.image(h64(b.image), why)) b.image = reinterpret_cast<VkImage>(t);
            else why = "vkCmdPipelineBarrier2: " + why;
        }
        if (!why.empty()) return blockTwinLocked(*d, cb, why);
        d->cmdsReplayed++;
    }
    VkDependencyInfo t = *di;
    t.pImageMemoryBarriers = tb.data();
    t.pBufferMemoryBarriers = tbb.data();
    d->route.twin.CmdPipelineBarrier2(tw, &t);
}

VKAPI_ATTR void VKAPI_CALL CmdClearColorImage(VkCommandBuffer cb, VkImage image, VkImageLayout layout,
                                              const VkClearColorValue* colour, uint32_t n,
                                              const VkImageSubresourceRange* ranges) {
    auto d = findDevice(keyOf(cb));
    if (!d) return notForwarded();
    d->next.CmdClearColorImage(cb, image, layout, colour, n, ranges);
    VkCommandBuffer tw;
    uint64_t ti;
    {
        std::lock_guard lk(d->m);
        noteUseLocked(*d, cb, image, clearUseLocked(*d, image, n, ranges));
        tw = okTwinLocked(*d, cb);
        if (!tw) return;
        std::string why;
        ti = d->mirror.image(h64(image), why);
        if (!ti) return blockTwinLocked(*d, cb, "vkCmdClearColorImage: " + why);
        d->cmdsReplayed++;
    }
    d->route.twin.CmdClearColorImage(tw, reinterpret_cast<VkImage>(ti), layout, colour, n, ranges);
}

VKAPI_ATTR void VKAPI_CALL CmdCopyImage(VkCommandBuffer cb, VkImage src, VkImageLayout srcLayout, VkImage dst,
                                        VkImageLayout dstLayout, uint32_t n, const VkImageCopy* regions) {
    auto d = findDevice(keyOf(cb));
    if (!d) return notForwarded();
    d->next.CmdCopyImage(cb, src, srcLayout, dst, dstLayout, n, regions);
    VkCommandBuffer tw;
    uint64_t ts, td;
    {
        std::lock_guard lk(d->m);
        noteUseLocked(*d, cb, src, Use::Read);
        noteUseLocked(*d, cb, dst, Use::Modify);
        tw = okTwinLocked(*d, cb);
        if (!tw) return;
        std::string why;
        ts = d->mirror.image(h64(src), why);
        td = ts ? d->mirror.image(h64(dst), why) : 0;
        if (!td) return blockTwinLocked(*d, cb, "vkCmdCopyImage: " + why);
        d->cmdsReplayed++;
    }
    d->route.twin.CmdCopyImage(tw, reinterpret_cast<VkImage>(ts), srcLayout, reinterpret_cast<VkImage>(td), dstLayout,
                               n, regions);
}

// Buffer commands (build-order step 2). A GPU write into shared host memory is a read-back:
// it blocks the twin, as read-backs stay on GPU0 by design (GPU0 has every frame's contents).
constexpr const char* kHostWrite = ": a write into host memory (a read-back) stays on GPU0";

VKAPI_ATTR void VKAPI_CALL CmdCopyImageToBuffer(VkCommandBuffer cb, VkImage src, VkImageLayout layout, VkBuffer buf,
                                                uint32_t n, const VkBufferImageCopy* regions) {
    auto d = findDevice(keyOf(cb));
    if (!d) return notForwarded();
    d->next.CmdCopyImageToBuffer(cb, src, layout, buf, n, regions);
    VkCommandBuffer tw;
    uint64_t ti, tb;
    {
        std::lock_guard lk(d->m);
        noteUseLocked(*d, cb, src, Use::Read);
        noteBufUseLocked(*d, cb, buf, Use::Modify);
        tw = okTwinLocked(*d, cb);
        if (!tw) return;
        if (d->mirror.inHostMemory(h64(buf)))
            return blockTwinLocked(*d, cb, std::string("vkCmdCopyImageToBuffer") + kHostWrite);
        std::string why;
        ti = d->mirror.image(h64(src), why);
        tb = ti ? d->mirror.buffer(h64(buf), why) : 0;
        if (!tb) return blockTwinLocked(*d, cb, "vkCmdCopyImageToBuffer: " + why);
        d->cmdsReplayed++;
    }
    d->route.twin.CmdCopyImageToBuffer(tw, reinterpret_cast<VkImage>(ti), layout, reinterpret_cast<VkBuffer>(tb), n,
                                       regions);
}

VKAPI_ATTR void VKAPI_CALL CmdCopyBufferToImage(VkCommandBuffer cb, VkBuffer buf, VkImage dst, VkImageLayout layout,
                                                uint32_t n, const VkBufferImageCopy* regions) {
    auto d = findDevice(keyOf(cb));
    if (!d) return notForwarded();
    d->next.CmdCopyBufferToImage(cb, buf, dst, layout, n, regions);
    VkCommandBuffer tw;
    uint64_t tb, ti;
    {
        std::lock_guard lk(d->m);
        noteBufUseLocked(*d, cb, buf, Use::Read);
        noteUseLocked(*d, cb, dst, Use::Modify);
        tw = okTwinLocked(*d, cb);
        if (!tw) return;
        std::string why;
        tb = d->mirror.buffer(h64(buf), why);
        ti = tb ? d->mirror.image(h64(dst), why) : 0;
        if (!ti) return blockTwinLocked(*d, cb, "vkCmdCopyBufferToImage: " + why);
        d->cmdsReplayed++;
    }
    d->route.twin.CmdCopyBufferToImage(tw, reinterpret_cast<VkBuffer>(tb), reinterpret_cast<VkImage>(ti), layout, n,
                                       regions);
}

VKAPI_ATTR void VKAPI_CALL CmdCopyBuffer(VkCommandBuffer cb, VkBuffer src, VkBuffer dst, uint32_t n,
                                         const VkBufferCopy* regions) {
    auto d = findDevice(keyOf(cb));
    if (!d) return notForwarded();
    d->next.CmdCopyBuffer(cb, src, dst, n, regions);
    VkCommandBuffer tw;
    uint64_t ts, td;
    {
        std::lock_guard lk(d->m);
        noteBufUseLocked(*d, cb, src, Use::Read);
        Use w = Use::Modify;
        for (uint32_t i = 0; i < n && regions; ++i)
            if (bufWriteUseLocked(*d, dst, regions[i].dstOffset, regions[i].size) == Use::Write) w = Use::Write;
        noteBufUseLocked(*d, cb, dst, w);
        tw = okTwinLocked(*d, cb);
        if (!tw) return;
        if (d->mirror.inHostMemory(h64(dst))) return blockTwinLocked(*d, cb, std::string("vkCmdCopyBuffer") + kHostWrite);
        std::string why;
        ts = d->mirror.buffer(h64(src), why);
        td = ts ? d->mirror.buffer(h64(dst), why) : 0;
        if (!td) return blockTwinLocked(*d, cb, "vkCmdCopyBuffer: " + why);
        d->cmdsReplayed++;
    }
    d->route.twin.CmdCopyBuffer(tw, reinterpret_cast<VkBuffer>(ts), reinterpret_cast<VkBuffer>(td), n, regions);
}

VKAPI_ATTR void VKAPI_CALL CmdUpdateBuffer(VkCommandBuffer cb, VkBuffer dst, VkDeviceSize off, VkDeviceSize size,
                                           const void* data) {
    auto d = findDevice(keyOf(cb));
    if (!d) return notForwarded();
    d->next.CmdUpdateBuffer(cb, dst, off, size, data);  // the bytes are inline: the twin records the same ones
    VkCommandBuffer tw;
    uint64_t td;
    {
        std::lock_guard lk(d->m);
        noteBufUseLocked(*d, cb, dst, bufWriteUseLocked(*d, dst, off, size));
        tw = okTwinLocked(*d, cb);
        if (!tw) return;
        if (d->mirror.inHostMemory(h64(dst)))
            return blockTwinLocked(*d, cb, std::string("vkCmdUpdateBuffer") + kHostWrite);
        std::string why;
        td = d->mirror.buffer(h64(dst), why);
        if (!td) return blockTwinLocked(*d, cb, "vkCmdUpdateBuffer: " + why);
        d->cmdsReplayed++;
    }
    d->route.twin.CmdUpdateBuffer(tw, reinterpret_cast<VkBuffer>(td), off, size, data);
}

VKAPI_ATTR void VKAPI_CALL CmdFillBuffer(VkCommandBuffer cb, VkBuffer dst, VkDeviceSize off, VkDeviceSize size,
                                         uint32_t value) {
    auto d = findDevice(keyOf(cb));
    if (!d) return notForwarded();
    d->next.CmdFillBuffer(cb, dst, off, size, value);
    VkCommandBuffer tw;
    uint64_t td;
    {
        std::lock_guard lk(d->m);
        noteBufUseLocked(*d, cb, dst, bufWriteUseLocked(*d, dst, off, size));
        tw = okTwinLocked(*d, cb);
        if (!tw) return;
        if (d->mirror.inHostMemory(h64(dst))) return blockTwinLocked(*d, cb, std::string("vkCmdFillBuffer") + kHostWrite);
        std::string why;
        td = d->mirror.buffer(h64(dst), why);
        if (!td) return blockTwinLocked(*d, cb, "vkCmdFillBuffer: " + why);
        d->cmdsReplayed++;
    }
    d->route.twin.CmdFillBuffer(tw, reinterpret_cast<VkBuffer>(td), off, size, value);
}

// Images and their memory get a twin when the game makes them; the game's
// mapped memory is marked (its CPU writes are not mirrored).
VKAPI_ATTR VkResult VKAPI_CALL CreateImage(VkDevice device, const VkImageCreateInfo* ci,
                                           const VkAllocationCallbacks* pAllocator, VkImage* pImage) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    VkResult r = d->next.CreateImage(device, ci, pAllocator, pImage);
    if (r != VK_SUCCESS || !ci) return r;
    constexpr VkImageCreateFlags kPlain = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT |
                                          VK_IMAGE_CREATE_2D_ARRAY_COMPATIBLE_BIT;
    VkImage t = VK_NULL_HANDLE;
    const bool plain = !ci->pNext && !(ci->flags & ~kPlain);
    if (plain && d->route.twin.CreateImage(d->twinDev.device, ci, nullptr, &t) != VK_SUCCESS) t = VK_NULL_HANDLE;
    if (t) gOwnImages++;
    std::lock_guard lk(d->m);
    if (t) {
        ContentBook::Image& i = d->mirror.images[h64(*pImage)];
        i = ContentBook::Image{h64(t), 0, false};
        i.levels = ci->mipLevels, i.layers = ci->arrayLayers;
        d->mirror.imagesMirrored++;
    } else {
        d->mirror.imagesNotMirrored++;
    }
    return r;
}

VKAPI_ATTR void VKAPI_CALL DestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks* pAllocator) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded();
    uint64_t t = 0;
    {
        std::lock_guard lk(d->m);
        auto it = d->mirror.images.find(h64(image));
        if (it != d->mirror.images.end()) {
            t = it->second.twin;
            d->mirror.images.erase(it);
            d->track.forget(h64(image));
        }
    }
    // the game destroys an image after its last use; a GPU1 frame's use ends before the game's
    // fence or semaphore for that frame (the routing signals them after the twin's work)
    if (t) d->route.twin.DestroyImage(d->twinDev.device, reinterpret_cast<VkImage>(t), nullptr);
    d->next.DestroyImage(device, image, pAllocator);
}

// Pages of a shared allocation (core/platform/host_memory.h), after every import of them is freed.
void freeHostPages(void* base, VkDeviceSize bytes) {
    o2g::core::platform::HostMemory m{base, size_t(bytes), false};
    o2g::core::platform::freeHostMemory(m);
}

// Shared host memory: the layer's pages imported into the game's device (the game's
// allocation) and into the twin. False when either import cannot be made; nothing is left
// allocated then, and the caller allocates as the game asked.
bool allocShared(DeviceState& d, VkDevice device, const VkMemoryAllocateInfo* ai, const VkAllocationCallbacks* pAllocator,
                 VkDeviceMemory* pMem, VkDeviceMemory& twin, void*& pages, VkDeviceSize& pageBytes, uint32_t& twinType) {
    const uint32_t gi = ai->memoryTypeIndex;
    if (!d.hostShare || ai->pNext || !shareableType(d.gameMemory, gi)) return false;
    const int32_t tt = twinMemoryType(d.gameMemory, gi, d.twinMemory);
    pageBytes = hostShareSize(ai->allocationSize, d.hostAlign);
    if (tt < 0 || !pageBytes) return false;
    o2g::core::platform::HostMemory hm = o2g::core::platform::allocHostMemory(size_t(pageBytes));
    if (!hm || hm.bytes != pageBytes) {
        o2g::core::platform::freeHostMemory(hm);
        return false;
    }
    pages = hm.base;
    constexpr auto kHost = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    VkMemoryHostPointerPropertiesEXT pg{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    VkMemoryHostPointerPropertiesEXT pt{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    bool ok = d.next.GetMemoryHostPointerPropertiesEXT(device, kHost, pages, &pg) == VK_SUCCESS &&
              d.route.twin.GetMemoryHostPointerPropertiesEXT(d.twinDev.device, kHost, pages, &pt) == VK_SUCCESS &&
              gi < 32 && (pg.memoryTypeBits & (1u << gi)) && (pt.memoryTypeBits & (1u << uint32_t(tt)));
    VkImportMemoryHostPointerInfoEXT imp{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, nullptr, kHost, pages};
    VkMemoryAllocateInfo gai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp, pageBytes, gi};
    ok = ok && d.next.AllocateMemory(device, &gai, pAllocator, pMem) == VK_SUCCESS;
    if (!ok) {
        freeHostPages(pages, pageBytes);
        return false;
    }
    VkMemoryAllocateInfo tai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp, pageBytes, uint32_t(tt)};
    if (d.route.twin.AllocateMemory(d.twinDev.device, &tai, nullptr, &twin) != VK_SUCCESS) {
        d.next.FreeMemory(device, *pMem, pAllocator);
        *pMem = VK_NULL_HANDLE;
        freeHostPages(pages, pageBytes);
        return false;
    }
    twinType = uint32_t(tt);
    return true;
}

VKAPI_ATTR VkResult VKAPI_CALL AllocateMemory(VkDevice device, const VkMemoryAllocateInfo* ai,
                                              const VkAllocationCallbacks* pAllocator, VkDeviceMemory* pMem) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    if (ai && pMem && d->content) {
        VkDeviceMemory t = VK_NULL_HANDLE;
        void* pages = nullptr;
        VkDeviceSize bytes = 0;
        uint32_t tt = 0;
        if (allocShared(*d, device, ai, pAllocator, pMem, t, pages, bytes, tt)) {
            std::lock_guard lk(d->m);
            ContentBook::Memory m{h64(t), bytes, tt, false};
            m.shared = true, m.host = pages, m.hostSize = bytes;
            d->mirror.memory[h64(*pMem)] = m;
            d->mirror.memoryShared++;
            return VK_SUCCESS;
        }
    }
    VkResult r = d->next.AllocateMemory(device, ai, pAllocator, pMem);
    if (r != VK_SUCCESS || !ai) return r;
    // Memory the CPU can see gets no twin: its bytes come from the CPU, which the slice does not
    // copy (and a twin of every upload heap would double the game's host memory for nothing).
    VkDeviceMemory t = VK_NULL_HANDLE;
    const uint32_t gi = ai->memoryTypeIndex;
    const bool hostVisible = gi >= d->gameMemory.memoryTypeCount || gi >= VK_MAX_MEMORY_TYPES ||
                             (d->gameMemory.memoryTypes[gi].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    const int32_t type = ai->pNext || hostVisible ? -1 : twinMemoryType(d->gameMemory, gi, d->twinMemory);
    if (type >= 0) {
        VkMemoryAllocateInfo tai = *ai;
        tai.memoryTypeIndex = static_cast<uint32_t>(type);
        if (d->route.twin.AllocateMemory(d->twinDev.device, &tai, nullptr, &t) != VK_SUCCESS) t = VK_NULL_HANDLE;
        if (t) gOwnMemory++;
    }
    std::lock_guard lk(d->m);
    if (t) {
        d->mirror.memory[h64(*pMem)] = ContentBook::Memory{h64(t), ai->allocationSize, static_cast<uint32_t>(type), false};
        d->mirror.memoryMirrored++;
    } else {
        d->mirror.memoryNotMirrored++;
    }
    return r;
}

VKAPI_ATTR void VKAPI_CALL FreeMemory(VkDevice device, VkDeviceMemory mem, const VkAllocationCallbacks* pAllocator) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded();
    uint64_t t = 0;
    void* pages = nullptr;
    VkDeviceSize bytes = 0;
    {
        std::lock_guard lk(d->m);
        auto it = d->mirror.memory.find(h64(mem));
        if (it != d->mirror.memory.end()) {
            t = it->second.twin;
            if (it->second.shared) pages = it->second.host, bytes = it->second.hostSize;
            d->mirror.memory.erase(it);
        }
    }
    if (t) d->route.twin.FreeMemory(d->twinDev.device, reinterpret_cast<VkDeviceMemory>(t), nullptr);
    d->next.FreeMemory(device, mem, pAllocator);
    freeHostPages(pages, bytes);  // no device imports them any more
}

VKAPI_ATTR VkResult VKAPI_CALL BindImageMemory(VkDevice device, VkImage image, VkDeviceMemory mem, VkDeviceSize off) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    VkResult r = d->next.BindImageMemory(device, image, mem, off);
    if (r != VK_SUCCESS) return r;
    uint64_t ti = 0, tm = 0;
    VkDeviceSize size = 0;
    uint32_t type = 0;
    {
        std::lock_guard lk(d->m);
        auto i = d->mirror.images.find(h64(image));
        auto m = d->mirror.memory.find(h64(mem));
        if (i == d->mirror.images.end() || m == d->mirror.memory.end()) return r;
        i->second.memory = h64(mem);
        ti = i->second.twin, tm = m->second.twin, size = m->second.size, type = m->second.type;
    }
    // the twin image fits the twin memory at the same offset (same GPU model: same requirements)
    VkMemoryRequirements req{};
    d->route.twin.GetImageMemoryRequirements(d->twinDev.device, reinterpret_cast<VkImage>(ti), &req);
    const bool fits = off <= size && req.size <= size - off && req.alignment && off % req.alignment == 0 &&
                      type < 32 && (req.memoryTypeBits & (1u << type));
    const bool bound = fits && d->route.twin.BindImageMemory(d->twinDev.device, reinterpret_cast<VkImage>(ti),
                                                             reinterpret_cast<VkDeviceMemory>(tm), off) == VK_SUCCESS;
    std::lock_guard lk(d->m);
    auto i = d->mirror.images.find(h64(image));
    if (i != d->mirror.images.end()) i->second.bound = bound;
    return r;
}

VKAPI_ATTR VkResult VKAPI_CALL MapMemory(VkDevice device, VkDeviceMemory mem, VkDeviceSize off, VkDeviceSize size,
                                         VkMemoryMapFlags flags, void** pp) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    VkResult r = d->next.MapMemory(device, mem, off, size, flags, pp);
    std::lock_guard lk(d->m);
    auto it = d->mirror.memory.find(h64(mem));
    // from now on its images and buffers stay on GPU0, unless both GPUs share its pages
    if (it != d->mirror.memory.end() && !it->second.shared) it->second.mapped = true;
    return r;
}

// Buffers get a twin when the game makes them. With shared host memory on, every game buffer
// (and its twin) may be bound to imported host memory, which needs the handle type at creation.
VKAPI_ATTR VkResult VKAPI_CALL CreateBuffer(VkDevice device, const VkBufferCreateInfo* ci,
                                            const VkAllocationCallbacks* pAllocator, VkBuffer* pBuffer) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    if (!ci || !d->content) return d->next.CreateBuffer(device, ci, pAllocator, pBuffer);
    VkExternalMemoryBufferCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, ci->pNext,
                                         VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};
    bool hasExt = false;
    for (auto* p = static_cast<const VkBaseInStructure*>(ci->pNext); p; p = p->pNext)
        hasExt = hasExt || p->sType == VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO;
    VkBufferCreateInfo gci = *ci;
    if (d->hostShare && !hasExt) gci.pNext = &ext;
    VkResult r = d->next.CreateBuffer(device, &gci, pAllocator, pBuffer);
    if (r != VK_SUCCESS) return r;
    // a plain buffer (no sparse, protected or capture-replay flags, nothing chained by the game)
    VkBuffer t = VK_NULL_HANDLE;
    const bool plain = !ci->pNext && ci->flags == 0;
    if (plain && d->route.twin.CreateBuffer(d->twinDev.device, &gci, nullptr, &t) != VK_SUCCESS) t = VK_NULL_HANDLE;
    std::lock_guard lk(d->m);
    if (t) {
        ContentBook::Buffer& b = d->mirror.buffers[h64(*pBuffer)];
        b = ContentBook::Buffer{h64(t), 0, false, ci->size};
        d->mirror.buffersMirrored++;
    } else {
        d->mirror.buffersNotMirrored++;
    }
    return r;
}

VKAPI_ATTR void VKAPI_CALL DestroyBuffer(VkDevice device, VkBuffer buffer, const VkAllocationCallbacks* pAllocator) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded();
    uint64_t t = 0;
    {
        std::lock_guard lk(d->m);
        auto it = d->mirror.buffers.find(h64(buffer));
        if (it != d->mirror.buffers.end()) {
            t = it->second.twin;
            d->mirror.buffers.erase(it);
            d->track.forget(bufferKey(h64(buffer)));
        }
    }
    // as for images: a GPU1 frame's use ends before the game's fence or semaphore for that frame
    if (t) d->route.twin.DestroyBuffer(d->twinDev.device, reinterpret_cast<VkBuffer>(t), nullptr);
    d->next.DestroyBuffer(device, buffer, pAllocator);
}

VKAPI_ATTR VkResult VKAPI_CALL BindBufferMemory(VkDevice device, VkBuffer buffer, VkDeviceMemory mem, VkDeviceSize off) {
    auto d = findDevice(keyOf(device));
    if (!d) return notForwarded(VK_ERROR_DEVICE_LOST);
    VkResult r = d->next.BindBufferMemory(device, buffer, mem, off);
    if (r != VK_SUCCESS) return r;
    uint64_t tb = 0, tm = 0;
    VkDeviceSize size = 0;
    uint32_t type = 0;
    {
        std::lock_guard lk(d->m);
        auto b = d->mirror.buffers.find(h64(buffer));
        auto m = d->mirror.memory.find(h64(mem));
        if (b == d->mirror.buffers.end() || m == d->mirror.memory.end()) return r;
        b->second.memory = h64(mem);
        tb = b->second.twin, tm = m->second.twin, size = m->second.size, type = m->second.type;
    }
    VkMemoryRequirements req{};
    d->route.twin.GetBufferMemoryRequirements(d->twinDev.device, reinterpret_cast<VkBuffer>(tb), &req);
    const bool fits = off <= size && req.size <= size - off && req.alignment && off % req.alignment == 0 &&
                      type < 32 && (req.memoryTypeBits & (1u << type));
    const bool bound = fits && d->route.twin.BindBufferMemory(d->twinDev.device, reinterpret_cast<VkBuffer>(tb),
                                                              reinterpret_cast<VkDeviceMemory>(tm), off) == VK_SUCCESS;
    std::lock_guard lk(d->m);
    auto b = d->mirror.buffers.find(h64(buffer));
    if (b != d->mirror.buffers.end()) b->second.bound = bound;
    return r;
}

PFN_vkVoidFunction contentHook(const char* n) {
    struct E {
        const char* name;
        PFN_vkVoidFunction fn;
    };
    static const E hooks[] = {
        {"vkCmdPipelineBarrier", FN(CmdPipelineBarrier)},
        {"vkCmdPipelineBarrier2", FN(CmdPipelineBarrier2)},
        {"vkCmdPipelineBarrier2KHR", FN(CmdPipelineBarrier2)},
        {"vkCmdClearColorImage", FN(CmdClearColorImage)},
        {"vkCmdCopyImage", FN(CmdCopyImage)},
        {"vkCmdCopyImageToBuffer", FN(CmdCopyImageToBuffer)},
        {"vkCmdCopyBufferToImage", FN(CmdCopyBufferToImage)},
        {"vkCreateImage", FN(CreateImage)},
        {"vkDestroyImage", FN(DestroyImage)},
        {"vkAllocateMemory", FN(AllocateMemory)},
        {"vkFreeMemory", FN(FreeMemory)},
        {"vkBindImageMemory", FN(BindImageMemory)},
        {"vkMapMemory", FN(MapMemory)},
        {"vkCmdCopyBuffer", FN(CmdCopyBuffer)},
        {"vkCmdUpdateBuffer", FN(CmdUpdateBuffer)},
        {"vkCmdFillBuffer", FN(CmdFillBuffer)},
        {"vkCreateBuffer", FN(CreateBuffer)},
        {"vkDestroyBuffer", FN(DestroyBuffer)},
        {"vkBindBufferMemory", FN(BindBufferMemory)},
    };
    for (const E& e : hooks)
        if (!std::strcmp(n, e.name)) return e.fn;
    return nullptr;
}

// Hooks for an active device; nullptr = pass through. Only offered when the
// layer below has the command (the caller checks that first).
PFN_vkVoidFunction activeHook(const char* n) {
    struct E {
        const char* name;
        PFN_vkVoidFunction fn;
    };
    static const E hooks[] = {
        {"vkGetDeviceQueue", FN(GetDeviceQueue)},
        {"vkGetDeviceQueue2", FN(GetDeviceQueue2)},
        {"vkQueueSubmit", FN(QueueSubmit)},
        {"vkQueueSubmit2", FN(QueueSubmit2)},
        {"vkQueueSubmit2KHR", FN(QueueSubmit2KHR)},
        {"vkCreateSwapchainKHR", FN(CreateSwapchainKHR)},
        {"vkDestroySwapchainKHR", FN(DestroySwapchainKHR)},
        {"vkGetSwapchainImagesKHR", FN(GetSwapchainImagesKHR)},
        {"vkAcquireNextImageKHR", FN(AcquireNextImageKHR)},
        {"vkAcquireNextImage2KHR", FN(AcquireNextImage2KHR)},
        {"vkQueuePresentKHR", FN(QueuePresentKHR)},
    };
    for (const E& e : hooks)
        if (!std::strcmp(n, e.name)) return e.fn;
    return nullptr;
}
// Hooks only routing needs: handed out only while routing is on for the
// device, so a device without routing keeps the driver's own command buffer
// and wait commands (no lookup on those hot paths).
PFN_vkVoidFunction routeHook(const char* n) {
    struct E {
        const char* name;
        PFN_vkVoidFunction fn;
    };
    static const E hooks[] = {
        {"vkQueueWaitIdle", FN(QueueWaitIdle)},
        {"vkDeviceWaitIdle", FN(DeviceWaitIdle)},
        {"vkCreateCommandPool", FN(CreateCommandPool)},
        {"vkDestroyCommandPool", FN(DestroyCommandPool)},
        {"vkResetCommandPool", FN(ResetCommandPool)},
        {"vkAllocateCommandBuffers", FN(AllocateCommandBuffers)},
        {"vkFreeCommandBuffers", FN(FreeCommandBuffers)},
        {"vkBeginCommandBuffer", FN(BeginCommandBuffer)},
        {"vkEndCommandBuffer", FN(EndCommandBuffer)},
        {"vkResetCommandBuffer", FN(ResetCommandBuffer)},
    };
    for (const E& e : hooks)
        if (!std::strcmp(n, e.name)) return e.fn;
    return nullptr;
}

PFN_vkVoidFunction ownDeviceProc(const char* pName) {
    if (!std::strcmp(pName, "vkGetDeviceProcAddr")) return FN(GetDeviceProcAddr);
    if (!std::strcmp(pName, "vkDestroyDevice")) return FN(DestroyDevice);
    return nullptr;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetDeviceProcAddr(VkDevice device, const char* pName) {
    if (!device || !pName) return nullptr;
    auto d = findDevice(keyOf(device));
    if (!d) return nullptr;
    PFN_vkVoidFunction next = d->next.GetDeviceProcAddr(device, pName);
    if (!next) return nullptr;  // never claim a command the device below does not have
    if (PFN_vkVoidFunction own = ownDeviceProc(pName)) return own;
    if (d->timePresents && !std::strcmp(pName, "vkQueuePresentKHR")) return FN(TimedPresent);
    if (d->active)
        if (PFN_vkVoidFunction hook = activeHook(pName)) return hook;
    if (d->active && d->route.state != RouteState::Off)
        if (PFN_vkVoidFunction hook = routeHook(pName)) return hook;
    if (d->content) {
        // every vkCmd* goes through the layer: recorded again on GPU1, or the twin is blocked
        const int32_t id = std::strncmp(pName, "vkCmd", 5) ? -1 : cmdIdOf(pName);
        if (id >= 0) d->cmdNext[id] = next;  // the hooks below call the next layer through it
        if (PFN_vkVoidFunction hook = contentHook(pName)) return hook;
        if (!std::strncmp(pName, "vkCmd", 5)) {
            if (id >= 0) return blockCmd(static_cast<uint32_t>(id));
            // a command newer than the layer's headers: nothing it records can be seen, so
            // every twin command buffer is blocked from now on (all frames on GPU0)
            std::lock_guard lk(d->m);
            if (d->contentStop.empty()) d->contentStop = std::string(pName) + " is not known to this build";
            d->contentNote = "stopped: " + d->contentStop;
            for (auto& [cb, t] : d->route.twinCmds)  // including those being recorded now
                if (t.ok) {
                    t.ok = false;
                    t.why = d->contentStop;
                    d->cmdsBlocked++;
                }
        }
    }
    return next;
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL GetInstanceProcAddr(VkInstance instance, const char* pName) {
    if (!pName) return nullptr;
    if (!std::strcmp(pName, "vkGetInstanceProcAddr")) return FN(GetInstanceProcAddr);
    if (!std::strcmp(pName, "vkCreateInstance")) return FN(CreateInstance);
    if (!instance) return nullptr;  // other global commands are the loader's

    auto s = findInstance(keyOf(instance));
    if (!s) return nullptr;
    PFN_vkVoidFunction next = s->next.GetInstanceProcAddr(instance, pName);
    if (!std::strcmp(pName, "vkDestroyInstance")) return FN(DestroyInstance);
    if (!std::strcmp(pName, "vkCreateDevice")) return FN(CreateDevice);
    if (next)
        if (PFN_vkVoidFunction own = ownDeviceProc(pName)) return own;
    if (next && s->gate == Gate::On && s->next.GetPhysicalDeviceProperties) {
        if (!std::strcmp(pName, "vkEnumeratePhysicalDevices")) return FN(EnumeratePhysicalDevices);
        if (!std::strcmp(pName, "vkEnumeratePhysicalDeviceGroups")) return FN(EnumeratePhysicalDeviceGroups);
        if (!std::strcmp(pName, "vkEnumeratePhysicalDeviceGroupsKHR")) return FN(EnumeratePhysicalDeviceGroupsKHR);
    }
    return next;  // device hooks are only handed out per device, through vkGetDeviceProcAddr
}

}  // namespace

O2G_LAYER_EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface* pVersionStruct) {
    if (!pVersionStruct || pVersionStruct->sType != LAYER_NEGOTIATE_INTERFACE_STRUCT)
        return VK_ERROR_INITIALIZATION_FAILED;
    // Version 2 hands the entry points over in this struct; older loaders would
    // look for exported vkGetInstanceProcAddr, which this library does not export.
    if (pVersionStruct->loaderLayerInterfaceVersion < 2) return VK_ERROR_INITIALIZATION_FAILED;
    pVersionStruct->loaderLayerInterfaceVersion = 2;
    pVersionStruct->pfnGetInstanceProcAddr = GetInstanceProcAddr;
    pVersionStruct->pfnGetDeviceProcAddr = GetDeviceProcAddr;
    pVersionStruct->pfnGetPhysicalDeviceProcAddr = nullptr;
    return VK_SUCCESS;
}

O2G_LAYER_EXPORT void o2gAfrLayerCounters(O2gAfrLayerCounters* out) {
    if (!out) return;
    out->instancesCreated = gInstancesCreated.load();
    out->activeInstances = gActiveInstances.load();
    out->devicesCreated = gDevicesCreated.load();
    out->activeDevices = gActiveDevices.load();
    out->presents = gPresents.load();
    std::shared_lock lk(gLock);
    out->liveInstances = gInstances.size();
    out->liveDevices = gDevices.size();
    std::lock_guard tl(gTeardownLock);
    std::strncpy(out->lastTeardown, gLastTeardown.c_str(), sizeof out->lastTeardown - 1);
}

O2G_LAYER_EXPORT int o2gAfrLayerInstanceInfo(void* instance, O2gAfrInstanceInfo* out) {
    if (!instance || !out) return -1;
    auto s = findInstance(keyOf(instance));
    if (!s) return -1;
    std::lock_guard lk(s->m);
    *out = s->seen;
    out->gate = static_cast<uint32_t>(s->gate);
    return 0;
}

O2G_LAYER_EXPORT int o2gAfrLayerDeviceInfo(void* device, O2gAfrDeviceInfo* out) {
    if (!device || !out) return -1;
    auto d = findDevice(keyOf(device));
    if (!d) return -1;
    *out = O2gAfrDeviceInfo{};
    std::lock_guard sl(d->route.submit);  // the route's counters; lock order: submit, then m
    std::lock_guard lk(d->m);
    const Route& rt = d->route;
    out->routeState = static_cast<uint32_t>(rt.state.load());
    out->routedGpu0 = rt.routedGpu0;
    out->routedGpu1 = rt.routedGpu1;
    out->bridges = rt.bridges;
    out->handoffs = rt.handoffs;
    out->acquireWaitsMoved = rt.acquireMoved;
    out->twinCmdBuffers = rt.twinCmds.size();
    out->fallbacks = rt.fallbacks;
    out->otherQueueSubmits = rt.otherQueueSubmits;
    out->crossings = rt.crossings;
    out->crossSkipped = rt.crossSkipped;
    for (auto& [sc, st] : rt.swaps) {
        for (VkImage i : st.twins) out->twinImages += i != VK_NULL_HANDLE;
        if (st.link) out->linkHostBytes += st.link->hostBytes();
    }
    out->linkCopies = rt.linkCopies;
    out->linkReuses = rt.linkReuses;
    std::strncpy(out->routeNote, rt.note.c_str(), sizeof out->routeNote - 1);
    out->active = d->active;
    out->gate = static_cast<uint32_t>(d->gate);
    out->twinPlanned = d->twin.planned;
    out->twinCreated = d->twin.created;
    out->twinQueueReady = d->twinDev.queueReady;
    out->twinLive = d->twinDev.device != VK_NULL_HANDLE;
    out->physicalDeviceCount = d->physicalDeviceCount;
    out->gameGpuIndex = d->twin.gameIndex;
    out->twinGpuIndex = d->twin.twinIndex;
    out->twinRequestedExtensions = static_cast<uint32_t>(d->twin.requested.size());
    out->twinMissingExtensions = static_cast<uint32_t>(d->twin.twinMissing.size());
    out->gameExtensionsAdded = static_cast<uint32_t>(d->gameExtAdded.size());
    out->queuesSeen = static_cast<uint32_t>(d->queues.size());
    const RoutingCounts& rc = d->routing.counts();
    out->frame = rc.frame;
    out->submits = rc.submits;
    out->submitBatches = rc.batches;
    out->submitsWouldGpu0 = rc.wouldGpu0;
    out->submitsWouldGpu1 = rc.wouldGpu1;
    out->submitsForwarded = rc.forwardedGpu0;
    out->swapchainsLive = d->book.live();
    out->swapchainImages = d->book.totalImages();
    out->acquires = d->book.counts().acquires;
    out->presentedImages = d->book.counts().presents;
    out->swapchainAnomalies = d->book.counts().anomalies;
    std::string note = d->twin.note;
    if (!d->gameNote.empty()) note += "; game device " + d->gameNote;
    if (!d->twinDev.note.empty()) note += "; twin " + d->twinDev.note;
    std::strncpy(out->twinNote, note.c_str(), sizeof out->twinNote - 1);
    return 0;
}

// The whole marker stays in the file (run-stage.sh reads the commit from it).
__attribute__((used)) const char kSourceCommitMarker[] = O2G_SOURCE_COMMIT_MARKER;

O2G_LAYER_EXPORT int o2gAfrLayerRouteHistory(void* device, O2gAfrRouteHistory* out) {
    if (!device || !out) return -1;
    auto d = findDevice(keyOf(device));
    if (!d) return -1;
    *out = O2gAfrRouteHistory{};
    std::lock_guard sl(d->route.submit);  // the history changes under it
    const o2g::layer::RouteHistory& h = d->route.hist;
    out->initial = h.initial;
    out->min = h.min;
    out->max = h.max;
    out->current = h.current;
    out->changes = h.changes;
    static_assert(o2g::layer::RouteHistory::kKept == sizeof out->first / sizeof out->first[0]);
    out->kept = h.kept;
    for (uint32_t k = 0; k < h.kept; ++k) out->first[k] = O2gAfrRouteChange{h.first[k].frame, h.first[k].from, h.first[k].to};
    return 0;
}

O2G_LAYER_EXPORT int o2gAfrLayerContentInfo(void* device, O2gAfrContentInfo* out) {
    if (!device || !out) return -1;
    auto d = findDevice(keyOf(device));
    if (!d) return -1;
    *out = O2gAfrContentInfo{};
    std::lock_guard lk(d->m);
    out->enabled = d->content;
    out->cmdsReplayed = d->cmdsReplayed;
    out->cmdsBlocked = d->cmdsBlocked;
    out->imagesMirrored = d->mirror.imagesMirrored;
    out->imagesNotMirrored = d->mirror.imagesNotMirrored;
    out->memoryMirrored = d->mirror.memoryMirrored;
    out->memoryNotMirrored = d->mirror.memoryNotMirrored;
    out->liveTwinImages = d->mirror.images.size();
    out->liveTwinMemory = d->mirror.memory.size();
    std::strncpy(out->note, d->contentNote.c_str(), sizeof out->note - 1);
    out->buffersMirrored = d->mirror.buffersMirrored;
    out->buffersNotMirrored = d->mirror.buffersNotMirrored;
    out->memoryShared = d->mirror.memoryShared;
    out->liveTwinBuffers = d->mirror.buffers.size();
    return 0;
}

O2G_LAYER_EXPORT int o2gAfrLayerFrameInfo(void* device, O2gAfrFrameInfo* out) {
    if (!device || !out) return -1;
    auto d = findDevice(keyOf(device));
    if (!d) return -1;
    *out = O2gAfrFrameInfo{};
    std::lock_guard sl(d->route.submit);  // lock order: submit, then m
    std::lock_guard lk(d->m);
    const Route& rt = d->route;
    out->framesGpu1 = rt.framesGpu1;
    out->framesMoved = rt.framesMoved;
    out->framesSplit = rt.framesSplit;
    out->submitsHeld = rt.submitsHeld;
    out->cmdBuffersCaughtUp = rt.cmdBuffersCaughtUp;
    out->broadcasts = rt.broadcasts;
    out->warmupBroadcasts = rt.warmupBroadcasts;
    out->staleGpu1 = rt.staleGpu1;
    out->staleGpu0 = rt.staleGpu0;
    auto img = [](uint64_t k) { return !isBufferKey(k); };
    out->imagesTracked = d->track.tracked(img);
    out->imagesKept = d->track.keptCount(img);
    out->buffersTracked = d->track.tracked(isBufferKey);
    out->buffersKept = d->track.keptCount(isBufferKey);
    return 0;
}

namespace {
// The device's hand-off for the dump (not exported: O2gAfrDeviceInfo keeps its layout).
bool handoffDumpOf(void* device, o2g::layer::HandoffDump& h) {
    auto d = findDevice(keyOf(device));
    if (!d) return false;
    std::lock_guard sl(d->route.submit);  // lock order: submit, then m
    std::lock_guard lk(d->m);
    const Route& rt = d->route;
    h.backend = o2g::layer::handoffName(o2g::layer::kHandoffBackend);
    h.d3d12Fence = d->d3d12Fence;
    h.relayPostFailed = rt.relayPostFailed;
    if (rt.relay) {
        const o2g::link::RelayStats st = rt.relay->stats();
        h.relay = true;
        h.relayPosted = st.posted;
        h.relayRelayed = st.relayed;
        h.relayForced = st.forced;
        h.relaySignalErrors = st.signalErrors;
        h.relayPending = st.pending;
        h.relayWakeToSignalNsSum = st.wakeToSignalNsSum;
        h.relayWakeToSignalNsMax = st.wakeToSignalNsMax;
        h.relayLastError = st.lastError;
    }
    return true;
}
}  // namespace

O2G_LAYER_EXPORT size_t o2gAfrLayerDumpJson(void* instance, void* device, char* buf, size_t size) {
    O2gAfrLayerCounters c{};
    o2gAfrLayerCounters(&c);
    O2gAfrInstanceInfo ii{};
    const bool haveInst = instance && o2gAfrLayerInstanceInfo(instance, &ii) == 0;
    O2gAfrDeviceInfo di{};
    const bool haveDev = device && o2gAfrLayerDeviceInfo(device, &di) == 0;
    O2gAfrRouteHistory rh{};
    const bool haveHist = haveDev && o2gAfrLayerRouteHistory(device, &rh) == 0;
    O2gAfrContentInfo ci{};
    const bool haveContent = haveDev && o2gAfrLayerContentInfo(device, &ci) == 0;
    O2gAfrFrameInfo fi{};
    const bool haveFrames = haveDev && o2gAfrLayerFrameInfo(device, &fi) == 0;
    try {
        o2g::layer::HandoffDump ho;
        const bool haveHandoff = haveDev && handoffDumpOf(device, ho);
        return o2g::layer::copyOut(
            o2g::layer::dumpJson(c, haveInst ? &ii : nullptr, haveDev ? &di : nullptr, haveHist ? &rh : nullptr,
                                 o2g::sourceCommitOf(kSourceCommitMarker), haveContent ? &ci : nullptr,
                                 haveFrames ? &fi : nullptr, haveHandoff ? &ho : nullptr),
            buf, size);
    } catch (...) {  // out of memory: no exception crosses into the caller
        if (buf && size) buf[0] = 0;
        return 0;
    }
}
