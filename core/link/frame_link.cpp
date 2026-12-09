// Open2GPU core/link: GPU1 -> GPU0 frame transfer. SPDX-License-Identifier: MIT
#include "link/frame_link.h"

#include "metrics/submit_trace.h"
#include "platform/host_memory.h"
#include "vk/check.h"
#include "vk/clock.h"
#ifndef O2G_LINK_NO_CORE
#include "vk/device.h"
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#undef CreateSemaphore  // LinkFns::CreateSemaphore, not the Win32 macro
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <climits>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace o2g::link {

using Device = LinkDevice;

struct FrameLink::Slot {
    uint32_t index = 0;
    VkDeviceSize offset = 0;
    VkCommandBuffer srcCb = VK_NULL_HANDLE, dstCb = VK_NULL_HANDLE;
    VkSemaphore srcBin = VK_NULL_HANDLE;  // exportable (sync_fd mode)
    VkSemaphore dstBin = VK_NULL_HANDLE;  // receives the sync_fd (temporary import)
    uint64_t lastId = 0;
    bool collected = true;
    // what the destination side must do
    bool isImage = true;
    VkImage dstImage = VK_NULL_HANDLE;
    VkImageLayout dstFinal = VK_IMAGE_LAYOUT_UNDEFINED;
    VkExtent2D extent{};
    VkBuffer dstBuffer = VK_NULL_HANDLE;
    VkDeviceSize dstOffset = 0, bytes = 0;
    VkSemaphore dstWait = VK_NULL_HANDLE;
    uint64_t dstWaitValue = 0;
    int64_t submitted = 0;
    int64_t traceRecordStart = 0;  // submit trace (diagnostics): when recording the copy-out began
};

namespace {

uint64_t hostAlign(const Device& d) {
    VkPhysicalDeviceExternalMemoryHostPropertiesEXT hp{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_MEMORY_HOST_PROPERTIES_EXT};
    VkPhysicalDeviceProperties2 p{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &hp};
    d.ifn().GetPhysicalDeviceProperties2(d.phys(), &p);
    return std::max<uint64_t>(hp.minImportedHostPointerAlignment, 4096);
}

bool hostQueryReset(const Device& d) { return d.hostQueryResetEnabled(); }

// Page-aligned, read-write, zeroed host memory of our own (never refused by
// the host-pointer import). nullptr on failure.
void* hostAlloc(size_t bytes) { return core::platform::allocHostMemory(bytes).base; }

void hostFree(void* p, size_t bytes) {
    core::platform::HostMemory m;
    m.base = p;
    m.bytes = bytes;
    core::platform::freeHostMemory(m);
}

bool syncFdSupported(const Device& d, bool exportIt) {
#ifdef _WIN32
    (void)d; (void)exportIt;
    return false;  // sync_fd is a Linux handle type
#else
    if (!d.extensionEnabled(VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME)) return false;
    VkPhysicalDeviceExternalSemaphoreInfo si{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO, nullptr,
                                             VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
    VkExternalSemaphoreProperties ep{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
    d.ifn().GetPhysicalDeviceExternalSemaphoreProperties(d.phys(), &si, &ep);
    auto need = exportIt ? VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT : VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
    return ep.externalSemaphoreFeatures & need;
#endif
}

VkCommandPool makePool(Device& d, uint32_t family) {
    VkCommandPoolCreateInfo ci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                               VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, family};
    VkCommandPool p;
    O2G_CHECK(d.fn().CreateCommandPool(d.handle(), &ci, nullptr, &p));
    return p;
}

VkCommandBuffer makeCb(Device& d, VkCommandPool pool) {
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool,
                                   VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer cb;
    O2G_CHECK(d.fn().AllocateCommandBuffers(d.handle(), &ai, &cb));
    O2G_CHECK(d.prepareCommandBuffer(cb));
    return cb;
}

VkSemaphore makeTimeline(Device& d) {
    VkSemaphoreTypeCreateInfo t{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr, VK_SEMAPHORE_TYPE_TIMELINE, 0};
    VkSemaphoreCreateInfo ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &t};
    VkSemaphore s;
    O2G_CHECK(d.fn().CreateSemaphore(d.handle(), &ci, nullptr, &s));
    return s;
}

VkQueryPool makeQp(Device& d, uint32_t n) {
    VkQueryPoolCreateInfo ci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0, VK_QUERY_TYPE_TIMESTAMP, n};
    VkQueryPool p;
    O2G_CHECK(d.fn().CreateQueryPool(d.handle(), &ci, nullptr, &p));
    d.fn().ResetQueryPool(d.handle(), p, 0, n);
    return p;
}

void begin(const LinkFns& f, VkCommandBuffer cb) {
    O2G_CHECK(f.ResetCommandBuffer(cb, 0));
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    O2G_CHECK(f.BeginCommandBuffer(cb, &bi));
}

void memBarrier(const LinkFns& f, VkCommandBuffer cb, VkPipelineStageFlags2 ss, VkAccessFlags2 sa, VkPipelineStageFlags2 ds,
                VkAccessFlags2 da) {
    VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, nullptr, ss, sa, ds, da};
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.memoryBarrierCount = 1;
    di.pMemoryBarriers = &mb;
    f.CmdPipelineBarrier2(cb, &di);
}

void layout(const LinkFns& f, VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 ss,
            VkAccessFlags2 sa, VkPipelineStageFlags2 ds, VkAccessFlags2 da) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = ss; b.srcAccessMask = sa; b.dstStageMask = ds; b.dstAccessMask = da;
    b.oldLayout = from; b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.imageMemoryBarrierCount = 1;
    di.pImageMemoryBarriers = &b;
    f.CmdPipelineBarrier2(cb, &di);
}

struct HostImport {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
};

// Only ever called with our own anonymous RW mapping: never refused.
HostImport importHost(Device& d, void* ptr, size_t bytes) {
    auto getProps = d.fn().GetMemoryHostPointerPropertiesEXT;
    if (!getProps) throw std::runtime_error(d.label() + ": VK_EXT_external_memory_host not enabled (see requiredDeviceExtensions())");
    VkMemoryHostPointerPropertiesEXT hp{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    O2G_CHECK(getProps(d.handle(), VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, ptr, &hp));
    HostImport h;
    VkExternalMemoryBufferCreateInfo eb{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, nullptr,
                                        VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &eb, 0, bytes,
                           VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                           VK_SHARING_MODE_EXCLUSIVE};
    O2G_CHECK(d.fn().CreateBuffer(d.handle(), &bci, nullptr, &h.buf));
    VkMemoryRequirements req;
    d.fn().GetBufferMemoryRequirements(d.handle(), h.buf, &req);
    req.memoryTypeBits &= hp.memoryTypeBits;
    req.size = bytes;
    VkImportMemoryHostPointerInfoEXT imp{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, nullptr,
                                         VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, ptr};
    h.mem = d.allocate(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, 0, &imp);
    O2G_CHECK(d.fn().BindBufferMemory(d.handle(), h.buf, h.mem, 0));
    return h;
}

}  // namespace

#ifndef O2G_LINK_NO_CORE
FrameLink::FrameLink(core::Device& src, core::Device& dst, const FrameLinkConfig& cfg)
    : src_(src), dst_(dst), cfg_(cfg) {
    init();
}
#endif

FrameLink::FrameLink(const ExternalDevice& src, const ExternalDevice& dst, const FrameLinkConfig& cfg)
    : src_(src), dst_(dst), cfg_(cfg) {
    init();
}

void FrameLink::init() {
    if (cfg_.slotBytes == 0) throw std::invalid_argument("FrameLink: slotBytes is 0");
    cfg_.slots = std::clamp<uint32_t>(cfg_.slots, 2, 8);
    for (auto* d : {&src_, &dst_})
        for (auto& e : requiredDeviceExtensions())
            if (!d->extensionEnabled(e.c_str()))
                throw std::runtime_error("FrameLink: " + d->label() + " lacks " + e +
                                         " (enable o2g::link::requiredDeviceExtensions() when creating the device)");
    if (cfg_.sync == SyncMode::SyncFd && !(syncFdSupported(src_, true) && syncFdSupported(dst_, false)))
        cfg_.sync = SyncMode::CpuWait;  // describe() says so
    if (cfg_.sync == SyncMode::HostRelay && !(src_.fn().WaitSemaphores && dst_.fn().SignalSemaphore))
        throw std::runtime_error("FrameLink: host relay needs vkWaitSemaphores on " + src_.label() +
                                 " and vkSignalSemaphore on " + dst_.label());
    if (cfg_.timestamps && !(hostQueryReset(src_) && hostQueryReset(dst_) && src_.hasCalibratedClock() &&
                             dst_.hasCalibratedClock()))
        cfg_.timestamps = false;

    const uint64_t align = std::max(hostAlign(src_), hostAlign(dst_));
    stride_ = (cfg_.slotBytes + align - 1) / align * align;
    hostBytes_ = size_t(stride_) * cfg_.slots;
    void* p = hostAlloc(hostBytes_);
    if (!p) throw std::runtime_error("FrameLink: host allocation of " + std::to_string(hostBytes_) + " bytes failed");
    host_ = p;
    try {
        HostImport s = importHost(src_, host_, hostBytes_);
        srcHostBuf_ = s.buf; srcHostMem_ = s.mem;
        HostImport d = importHost(dst_, host_, hostBytes_);
        dstHostBuf_ = d.buf; dstHostMem_ = d.mem;
    } catch (...) {
        shutdown();
        throw;
    }
    try {  // a failure from here on destroys what was made (nothing was submitted)
        srcPool_ = makePool(src_, src_.transfer().family);
        dstPool_ = makePool(dst_, dst_.transfer().family);
        srcTl_ = makeTimeline(src_);
        dstTl_ = makeTimeline(dst_);
        if (cfg_.sync == SyncMode::HostRelay) relayTl_ = makeTimeline(dst_);
        if (cfg_.timestamps) {
            srcQp_ = makeQp(src_, 2 * cfg_.slots);
            dstQp_ = makeQp(dst_, 2 * cfg_.slots);
        }
        for (uint32_t i = 0; i < cfg_.slots; ++i) {
            auto s = std::make_unique<Slot>();
            s->index = i;
            s->offset = stride_ * i;
            Slot& sl = *s;
            slots_.push_back(std::move(s));  // owned before anything in it is made
            sl.srcCb = makeCb(src_, srcPool_);
            sl.dstCb = makeCb(dst_, dstPool_);
            if (cfg_.sync == SyncMode::SyncFd) {
                VkExportSemaphoreCreateInfo es{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO, nullptr,
                                               VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
                VkSemaphoreCreateInfo ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &es};
                O2G_CHECK(src_.fn().CreateSemaphore(src_.handle(), &ci, nullptr, &sl.srcBin));
                VkSemaphoreCreateInfo ci2{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
                O2G_CHECK(dst_.fn().CreateSemaphore(dst_.handle(), &ci2, nullptr, &sl.dstBin));
            }
        }
    } catch (...) {
        shutdown();
        throw;
    }
    history_.resize(cfg_.slots * 4);
    historyId_.assign(cfg_.slots * 4, 0);
    if (cfg_.sync == SyncMode::CpuWait) worker_ = std::thread([this] { workerLoop(); });
    if (cfg_.sync == SyncMode::HostRelay) {
        if (!cfg_.relay) ownRelay_ = std::make_unique<HostRelay>();
        relay_ = cfg_.relay ? cfg_.relay : ownRelay_.get();
    }
}

FrameLink::~FrameLink() { shutdown(); }

bool FrameLink::drain(uint64_t timeoutNs, std::string* why) {
    const uint64_t last = lastSubmitted_;
    if (!last) return true;
    const int64_t deadline = core::monotonicNs() + int64_t(std::min<uint64_t>(timeoutNs, uint64_t(INT64_MAX / 2)));
    auto left = [&] { return uint64_t(std::max<int64_t>(deadline - core::monotonicNs(), 0)); };
    auto fail = [&](const std::string& m) {
        if (why) *why = m;
        return false;
    };
    // The destination side: what was submitted there. With the CPU-wait worker
    // still running, every source copy submitted gets its destination copy later.
    bool workerOk = false;
    if (cfg_.sync == SyncMode::CpuWait) {
        std::lock_guard<std::mutex> lk(mu_);
        workerOk = workerError_.empty() && !abort_;
    }
    const uint64_t lastDst = workerOk ? last : dstSubmitted_.load();
    for (LinkDevice* d : {&src_, &dst_}) {
        VkSemaphore tl = d == &src_ ? srcTl_ : dstTl_;
        const uint64_t v = d == &src_ ? last : lastDst;
        if (!v) continue;
        VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, nullptr, 0, 1, &tl, &v};
        const VkResult r = d->fn().WaitSemaphores(d->handle(), &wi, left());
        if (r == VK_SUCCESS) continue;
        std::string werr;
        {
            std::lock_guard<std::mutex> lk(mu_);
            werr = workerError_;
        }
        return fail(d->label() + (r == VK_ERROR_DEVICE_LOST ? ": device lost" : r == VK_TIMEOUT ? ": timeout" : ": wait failed") +
                    " waiting for transfer " + std::to_string(last) + (werr.empty() ? "" : " (worker: " + werr + ")"));
    }
    return true;
}

TeardownReport FrameLink::shutdown(uint64_t timeoutNs) {
    if (down_) return downReport_;
    down_ = true;
    TeardownReport r;
    std::string why;
    r.drained = drain(timeoutNs, &why);
    if (ownRelay_) ownRelay_->stop(!r.drained);  // not drained: pending copy-ins are released, not left waiting
    // a shared relay may still be inside vkSignalSemaphore on relayTl_: wait until it is idle before destroying
    if (r.drained && relay_ && !ownRelay_ && !relay_->drain(timeoutNs)) {
        r.drained = false;
        why = "the shared host relay is not idle";
    }
    if (worker_.joinable()) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stop_ = true;
            if (!r.drained) abort_ = true;
        }
        cv_.notify_all();
        worker_.join();
    }
    if (r.drained) {
        destroyAll();
    } else {
        const size_t mib = hostBytes_ >> 20;
        abandonAll();
        r.released = false;
        r.detail = "FrameLink: " + why + "; abandoned on purpose (not destroyed): semaphores, command pools, query pools, the " +
                   std::to_string(mib) + " MiB host ring and its imports on both devices";
    }
    downReport_ = r;
    return r;
}

void FrameLink::abandonAll() {
    for (auto& s : slots_) s->srcBin = s->dstBin = VK_NULL_HANDLE;
    slots_.clear();
    srcQp_ = dstQp_ = VK_NULL_HANDLE;
    srcTl_ = dstTl_ = relayTl_ = VK_NULL_HANDLE;
    srcPool_ = dstPool_ = VK_NULL_HANDLE;
    srcHostBuf_ = dstHostBuf_ = VK_NULL_HANDLE;
    srcHostMem_ = dstHostMem_ = VK_NULL_HANDLE;
    host_ = nullptr;  // still mapped: the GPU may still write it
}

void FrameLink::destroyAll() {
    const LinkFns& sf = src_.fn();
    const LinkFns& df = dst_.fn();
    for (auto& s : slots_) {
        if (s->srcBin) sf.DestroySemaphore(src_.handle(), s->srcBin, nullptr);
        if (s->dstBin) df.DestroySemaphore(dst_.handle(), s->dstBin, nullptr);
    }
    slots_.clear();
    if (srcQp_) sf.DestroyQueryPool(src_.handle(), srcQp_, nullptr);
    if (dstQp_) df.DestroyQueryPool(dst_.handle(), dstQp_, nullptr);
    if (srcTl_) sf.DestroySemaphore(src_.handle(), srcTl_, nullptr);
    if (dstTl_) df.DestroySemaphore(dst_.handle(), dstTl_, nullptr);
    if (relayTl_) df.DestroySemaphore(dst_.handle(), relayTl_, nullptr);
    if (srcPool_) sf.DestroyCommandPool(src_.handle(), srcPool_, nullptr);
    if (dstPool_) df.DestroyCommandPool(dst_.handle(), dstPool_, nullptr);
    if (srcHostBuf_) sf.DestroyBuffer(src_.handle(), srcHostBuf_, nullptr);
    if (dstHostBuf_) df.DestroyBuffer(dst_.handle(), dstHostBuf_, nullptr);
    if (srcHostMem_) src_.free(srcHostMem_);
    if (dstHostMem_) dst_.free(dstHostMem_);
    // memory must be freed on both devices before the pages go away
    if (host_) hostFree(host_, hostBytes_);
    srcQp_ = dstQp_ = VK_NULL_HANDLE;
    srcTl_ = dstTl_ = relayTl_ = VK_NULL_HANDLE;
    srcPool_ = dstPool_ = VK_NULL_HANDLE;
    srcHostBuf_ = dstHostBuf_ = VK_NULL_HANDLE;
    srcHostMem_ = dstHostMem_ = VK_NULL_HANDLE;
    host_ = nullptr;
}

std::string FrameLink::describe() const {
    return std::string(cfg_.sync == SyncMode::SyncFd ? "sync_fd" : cfg_.sync == SyncMode::HostRelay ? "host-relay" : "cpu-wait") + ", " + std::to_string(cfg_.slots) +
           " slots x " + std::to_string(stride_ >> 10) + " KiB pinned host ring (" + std::to_string(hostBytes_ >> 20) +
           " MiB), " + src_.label() + " -> " + dst_.label() + (cfg_.timestamps ? ", timestamps" : "");
}

FrameLink::Slot& FrameLink::acquire(uint64_t id) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!workerError_.empty()) throw std::runtime_error("FrameLink worker: " + workerError_);
    }
    Slot& s = *slots_[(id - 1) % slots_.size()];
    if (s.lastId) {
        core::SubmitTrace::Call trace(core::SubmitCall::LinkSlotWait, core::traceKey(dst_.handle()));
        VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, nullptr, 0, 1, &dstTl_, &s.lastId};
        VkResult r = dst_.fn().WaitSemaphores(dst_.handle(), &wi, 5'000'000'000ull);
        if (r != VK_SUCCESS) throw std::runtime_error("FrameLink: slot still busy after 5 s (transfer " + std::to_string(s.lastId) + ")");
        collect(s);
    }
    s.lastId = id;
    s.collected = false;
    if (cfg_.timestamps) {
        src_.fn().ResetQueryPool(src_.handle(), srcQp_, 2 * s.index, 2);
        dst_.fn().ResetQueryPool(dst_.handle(), dstQp_, 2 * s.index, 2);
    }
    s.submitted = core::monotonicNs();
    return s;
}

void FrameLink::collect(Slot& s) {
    if (s.collected || !s.lastId) return;
    s.collected = true;
    Timing t;
    t.submitted = s.submitted;
    if (cfg_.timestamps) {
        uint64_t a[2] = {}, b[2] = {};
        if (src_.fn().GetQueryPoolResults(src_.handle(), srcQp_, 2 * s.index, 2, sizeof a, a, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS &&
            dst_.fn().GetQueryPoolResults(dst_.handle(), dstQp_, 2 * s.index, 2, sizeof b, b, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            t.srcBegin = src_.ticksToMonotonicNs(a[0]);
            t.srcEnd = src_.ticksToMonotonicNs(a[1]);
            t.dstBegin = dst_.ticksToMonotonicNs(b[0]);
            t.dstEnd = dst_.ticksToMonotonicNs(b[1]);
        }
    }
    size_t h = s.lastId % history_.size();
    history_[h] = t;
    historyId_[h] = s.lastId;
}

void FrameLink::submitSrc(Slot& s, uint64_t id, VkSemaphore srcWait, uint64_t srcWaitValue) {
    // command buffer was recorded by the caller of this function up to the copy
    VkCommandBuffer cb = s.srcCb;
    const LinkFns& f = src_.fn();
    memBarrier(f, cb, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT,
               VK_ACCESS_2_HOST_READ_BIT);
    if (cfg_.timestamps) f.CmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, srcQp_, 2 * s.index + 1);
    O2G_CHECK(f.EndCommandBuffer(cb));
    if (core::SubmitTrace* tr = core::SubmitTrace::active(); tr && s.traceRecordStart)
        tr->record(core::SubmitCall::LinkRecordSrc, s.traceRecordStart, tr->now(), core::traceKey(src_.handle()), 0);

    VkSemaphoreSubmitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, srcWait, srcWaitValue,
                               VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, 0};
    VkSemaphoreSubmitInfo sig[2] = {
        {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, srcTl_, id, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0},
        {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, s.srcBin, 0, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0}};
    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, cb, 0};
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.waitSemaphoreInfoCount = srcWait ? 1 : 0;
    si.pWaitSemaphoreInfos = &wait;
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbi;
    si.signalSemaphoreInfoCount = cfg_.sync == SyncMode::SyncFd ? 2 : 1;
    si.pSignalSemaphoreInfos = sig;
    {
        core::SubmitTrace::Call trace(core::SubmitCall::LinkSubmitSrc, core::traceKey(src_.handle()),
                                      core::traceKey(src_.transfer().queue));
        O2G_CHECK(src_.submitTransfer(si));
    }
    lastSubmitted_ = id;  // after the submit: a failed one changed nothing, drain() does not wait for it

    if (cfg_.sync == SyncMode::SyncFd) {
        int fd = -1;
        VkSemaphoreGetFdInfoKHR gi{VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR, nullptr, s.srcBin,
                                   VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
        {
            core::SubmitTrace::Call trace(core::SubmitCall::SemFdExport, core::traceKey(src_.handle()));
            O2G_CHECK(f.GetSemaphoreFdKHR(src_.handle(), &gi, &fd));
        }
        dstStep_ = true;  // from here on the calls are on the destination device
        // fd == -1 means "already signaled"; importing -1 is valid for sync_fd.
        VkImportSemaphoreFdInfoKHR ii{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR, nullptr, s.dstBin,
                                      VK_SEMAPHORE_IMPORT_TEMPORARY_BIT, VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT, fd};
        VkResult r;
        {
            core::SubmitTrace::Call trace(core::SubmitCall::SemFdImport, core::traceKey(dst_.handle()));
            r = dst_.fn().ImportSemaphoreFdKHR(dst_.handle(), &ii);
        }
        if (r != VK_SUCCESS) {
#ifndef _WIN32
            if (fd >= 0) close(fd);
#endif
            O2G_CHECK(r);
        }
        submitDst(s, id);
        dstStep_ = false;
    } else if (cfg_.sync == SyncMode::HostRelay) {
        // posted before the copy-in is submitted: a copy-in never waits on a value nobody will signal
        const RelayEnd from{src_.handle(), srcTl_, src_.fn().WaitSemaphores, src_.fn().SignalSemaphore};
        const RelayEnd to{dst_.handle(), relayTl_, dst_.fn().WaitSemaphores, dst_.fn().SignalSemaphore};
        if (!relay_ || !relay_->post(from, id, to, id))
            throw std::runtime_error("FrameLink: the host relay is stopped (transfer " + std::to_string(id) + ")");
        dstStep_ = true;
        submitDst(s, id);
        dstStep_ = false;
    } else {
        {
            std::lock_guard<std::mutex> lk(mu_);
            pending_.push_back(id);
        }
        cv_.notify_one();
    }
}

void FrameLink::submitDst(Slot& s, uint64_t id) {
    VkCommandBuffer cb = s.dstCb;
    const LinkFns& f = dst_.fn();
    core::SubmitTrace* tr = core::SubmitTrace::active();
    const int64_t rec0 = tr ? tr->now() : 0;
    begin(f, cb);
    if (cfg_.timestamps) f.CmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, dstQp_, 2 * s.index);
    if (s.isImage) {
        layout(f, cb, s.dstImage, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, 0, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        VkBufferImageCopy r{};
        r.bufferOffset = s.offset;
        r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        r.imageExtent = {s.extent.width, s.extent.height, 1};
        f.CmdCopyBufferToImage(cb, dstHostBuf_, s.dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
        if (s.dstFinal != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)
            layout(f, cb, s.dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, s.dstFinal, VK_PIPELINE_STAGE_2_COPY_BIT,
                   VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_NONE, 0);
    } else {
        VkBufferCopy c{s.offset, s.dstOffset, s.bytes};
        f.CmdCopyBuffer(cb, dstHostBuf_, s.dstBuffer, 1, &c);
    }
    if (cfg_.timestamps) f.CmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, dstQp_, 2 * s.index + 1);
    O2G_CHECK(f.EndCommandBuffer(cb));
    if (tr) tr->record(core::SubmitCall::LinkRecordDst, rec0, tr->now(), core::traceKey(dst_.handle()), 0);

    VkSemaphoreSubmitInfo waits[2];
    uint32_t nw = 0;
    if (cfg_.sync == SyncMode::SyncFd)
        waits[nw++] = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, s.dstBin, 0, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, 0};
    if (cfg_.sync == SyncMode::HostRelay)  // a wait before its signal: the relay signals id once the copy-out is done
        waits[nw++] = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, relayTl_, id, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, 0};
    if (s.dstWait)
        waits[nw++] = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, s.dstWait, s.dstWaitValue,
                       VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, 0};
    VkSemaphoreSubmitInfo sig{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, dstTl_, id,
                              VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0};
    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, cb, 0};
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.waitSemaphoreInfoCount = nw;
    si.pWaitSemaphoreInfos = waits;
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbi;
    si.signalSemaphoreInfoCount = 1;
    si.pSignalSemaphoreInfos = &sig;
    core::SubmitTrace::Call trace(core::SubmitCall::LinkSubmitDst, core::traceKey(dst_.handle()),
                                  core::traceKey(dst_.transfer().queue));
    O2G_CHECK(dst_.submitTransfer(si));
    dstSubmitted_.store(id);  // a failed submit changed nothing: drain() does not wait for it
}

void FrameLink::workerLoop() {
    for (;;) {
        uint64_t id;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [&] { return stop_ || !pending_.empty(); });
            if (pending_.empty()) return;  // stop_ and nothing left
            id = pending_.front();
            pending_.pop_front();
        }
        try {
            // wait in 100 ms slices (5 s in total) so a shutdown can abort it
            VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, nullptr, 0, 1, &srcTl_, &id};
            const int64_t until = core::monotonicNs() + 5'000'000'000ll;
            VkResult r;
            for (;;) {
                r = src_.fn().WaitSemaphores(src_.handle(), &wi, 100'000'000ull);
                if (r != VK_TIMEOUT || core::monotonicNs() >= until) break;
                std::lock_guard<std::mutex> lk(mu_);
                if (abort_) return;
            }
            if (r != VK_SUCCESS)
                throw std::runtime_error("source copy " + std::to_string(id) + (r == VK_ERROR_DEVICE_LOST ? ": device lost" : " not done after 5 s"));
            submitDst(*slots_[(id - 1) % slots_.size()], id);
        } catch (const std::exception& e) {
            std::lock_guard<std::mutex> lk(mu_);
            workerError_ = e.what();
            return;
        }
    }
}

Ticket FrameLink::send(VkImage srcImage, VkImageLayout srcLayout, VkSemaphore srcWait, uint64_t srcWaitValue,
                       VkImage dstImage, VkImageLayout dstFinalLayout, VkExtent2D extent, VkFormat format,
                       VkSemaphore dstWait, uint64_t dstWaitValue) {
    (void)format;  // tight packing: bytes follow from the format; the caller sizes slotBytes
    const uint64_t id = nextId_++;
    Slot& s = acquire(id);
    s.isImage = true;
    s.dstImage = dstImage;
    s.dstFinal = dstFinalLayout;
    s.extent = extent;
    s.dstWait = dstWait;
    s.dstWaitValue = dstWaitValue;
    VkCommandBuffer cb = s.srcCb;
    const LinkFns& f = src_.fn();
    core::SubmitTrace* tr = core::SubmitTrace::active();
    s.traceRecordStart = tr ? tr->now() : 0;
    begin(f, cb);
    if (cfg_.timestamps) f.CmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, srcQp_, 2 * s.index);
    VkBufferImageCopy r{};
    r.bufferOffset = s.offset;
    r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    r.imageExtent = {extent.width, extent.height, 1};
    f.CmdCopyImageToBuffer(cb, srcImage, srcLayout, srcHostBuf_, 1, &r);
    submitSrc(s, id, srcWait, srcWaitValue);
    return {id, dstTl_, id};
}

Ticket FrameLink::sendBuffer(VkBuffer srcBuffer, VkDeviceSize srcOffset, VkSemaphore srcWait, uint64_t srcWaitValue,
                             VkBuffer dstBuffer, VkDeviceSize dstOffset, VkDeviceSize bytes, VkSemaphore dstWait,
                             uint64_t dstWaitValue) {
    if (bytes > cfg_.slotBytes) throw std::invalid_argument("FrameLink::sendBuffer: bytes > slotBytes");
    const uint64_t id = nextId_++;
    Slot& s = acquire(id);
    s.isImage = false;
    s.dstBuffer = dstBuffer;
    s.dstOffset = dstOffset;
    s.bytes = bytes;
    s.dstWait = dstWait;
    s.dstWaitValue = dstWaitValue;
    VkCommandBuffer cb = s.srcCb;
    const LinkFns& f = src_.fn();
    core::SubmitTrace* tr = core::SubmitTrace::active();
    s.traceRecordStart = tr ? tr->now() : 0;
    begin(f, cb);
    if (cfg_.timestamps) f.CmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, srcQp_, 2 * s.index);
    VkBufferCopy c{srcOffset, s.offset, bytes};
    f.CmdCopyBuffer(cb, srcBuffer, srcHostBuf_, 1, &c);
    submitSrc(s, id, srcWait, srcWaitValue);
    return {id, dstTl_, id};
}

VkResult FrameLink::wait(uint64_t id, uint64_t timeoutNs) {
    VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, nullptr, 0, 1, &dstTl_, &id};
    VkResult r = dst_.fn().WaitSemaphores(dst_.handle(), &wi, timeoutNs);
    if (r < 0) O2G_CHECK(r);
    return r;
}

void FrameLink::waitIdle() {
    if (nextId_ > 1 && wait(nextId_ - 1, 5'000'000'000ull) != VK_SUCCESS)
        throw std::runtime_error("FrameLink::waitIdle: timeout");
    for (auto& s : slots_) collect(*s);
}

bool FrameLink::timing(uint64_t id, Timing& t) {
    uint64_t v = 0;
    dst_.fn().GetSemaphoreCounterValue(dst_.handle(), dstTl_, &v);
    if (v < id) return false;
    for (auto& s : slots_)
        if (s->lastId == id) collect(*s);
    size_t h = id % history_.size();
    if (historyId_[h] != id) return false;
    t = history_[h];
    return true;
}

LinkImage createLinkImage(Device& d, VkExtent2D extent, VkFormat format, VkImageUsageFlags usage) {
    LinkImage li;
    li.extent = extent;
    li.format = format;
    uint32_t fams[2] = {d.graphics().family, d.transfer().family};
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = format;
    ci.extent = {extent.width, extent.height, 1};
    ci.mipLevels = 1;
    ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    const bool two = fams[0] != fams[1];
    ci.sharingMode = two ? VK_SHARING_MODE_CONCURRENT : VK_SHARING_MODE_EXCLUSIVE;
    ci.queueFamilyIndexCount = two ? 2 : 0;
    ci.pQueueFamilyIndices = two ? fams : nullptr;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    const LinkFns& f = d.fn();
    O2G_CHECK(f.CreateImage(d.handle(), &ci, nullptr, &li.image));
    VkMemoryRequirements req;
    f.GetImageMemoryRequirements(d.handle(), li.image, &req);
    try {
        li.memory = d.allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    } catch (...) {
        f.DestroyImage(d.handle(), li.image, nullptr);
        throw;
    }
    O2G_CHECK(f.BindImageMemory(d.handle(), li.image, li.memory, 0));
    if (usage & (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) {
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = li.image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        O2G_CHECK(f.CreateImageView(d.handle(), &vi, nullptr, &li.view));
    }
    return li;
}

void destroy(Device& d, LinkImage& img) {
    if (img.view) d.fn().DestroyImageView(d.handle(), img.view, nullptr);
    if (img.image) d.fn().DestroyImage(d.handle(), img.image, nullptr);
    if (img.memory) d.free(img.memory);
    img = LinkImage{};
}

#ifndef O2G_LINK_NO_CORE
LinkImage createLinkImage(core::Device& d, VkExtent2D extent, VkFormat format, VkImageUsageFlags usage) {
    LinkDevice ld(d);
    return createLinkImage(ld, extent, format, usage);
}

void destroy(core::Device& d, LinkImage& img) {
    LinkDevice ld(d);
    destroy(ld, img);
}
#endif

}  // namespace o2g::link
