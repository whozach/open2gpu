// Open2GPU core/link: GPU1 -> GPU0 frame transfer. SPDX-License-Identifier: MIT
#include "link/frame_link.h"

#include "metrics/submit_trace.h"
#include "vk/check.h"
#include "vk/clock.h"

#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <utility>

namespace o2g::link {

using core::Device;

std::vector<std::string> requiredDeviceExtensions() {
    return {VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME, VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME};
}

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
    vkGetPhysicalDeviceProperties2(d.phys(), &p);
    return std::max<uint64_t>(hp.minImportedHostPointerAlignment, 4096);
}

bool hostQueryReset(const Device& d) {
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12};
    vkGetPhysicalDeviceFeatures2(d.phys(), &f);
    return f12.hostQueryReset;  // core::Device enables it whenever supported
}

bool syncFdSupported(const Device& d, bool exportIt) {
    VkPhysicalDeviceExternalSemaphoreInfo si{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO, nullptr,
                                             VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
    VkExternalSemaphoreProperties ep{VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES};
    vkGetPhysicalDeviceExternalSemaphoreProperties(d.phys(), &si, &ep);
    auto need = exportIt ? VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT : VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
    return ep.externalSemaphoreFeatures & need;
}

VkCommandPool makePool(Device& d, uint32_t family) {
    VkCommandPoolCreateInfo ci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
                               VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, family};
    VkCommandPool p;
    O2G_CHECK(vkCreateCommandPool(d.handle(), &ci, nullptr, &p));
    return p;
}

VkCommandBuffer makeCb(Device& d, VkCommandPool pool) {
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool,
                                   VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer cb;
    O2G_CHECK(vkAllocateCommandBuffers(d.handle(), &ai, &cb));
    return cb;
}

VkSemaphore makeTimeline(Device& d) {
    VkSemaphoreTypeCreateInfo t{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr, VK_SEMAPHORE_TYPE_TIMELINE, 0};
    VkSemaphoreCreateInfo ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &t};
    VkSemaphore s;
    O2G_CHECK(vkCreateSemaphore(d.handle(), &ci, nullptr, &s));
    return s;
}

VkQueryPool makeQp(Device& d, uint32_t n) {
    VkQueryPoolCreateInfo ci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0, VK_QUERY_TYPE_TIMESTAMP, n};
    VkQueryPool p;
    O2G_CHECK(vkCreateQueryPool(d.handle(), &ci, nullptr, &p));
    vkResetQueryPool(d.handle(), p, 0, n);
    return p;
}

void begin(VkCommandBuffer cb) {
    O2G_CHECK(vkResetCommandBuffer(cb, 0));
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    O2G_CHECK(vkBeginCommandBuffer(cb, &bi));
}

void memBarrier(VkCommandBuffer cb, VkPipelineStageFlags2 ss, VkAccessFlags2 sa, VkPipelineStageFlags2 ds,
                VkAccessFlags2 da) {
    VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, nullptr, ss, sa, ds, da};
    VkDependencyInfo di{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    di.memoryBarrierCount = 1;
    di.pMemoryBarriers = &mb;
    vkCmdPipelineBarrier2(cb, &di);
}

void layout(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 ss,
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
    vkCmdPipelineBarrier2(cb, &di);
}

struct HostImport {
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
};

// Only ever called with our own anonymous RW mapping: never refused.
HostImport importHost(Device& d, void* ptr, size_t bytes) {
    auto getProps = reinterpret_cast<PFN_vkGetMemoryHostPointerPropertiesEXT>(
        vkGetDeviceProcAddr(d.handle(), "vkGetMemoryHostPointerPropertiesEXT"));
    if (!getProps) throw std::runtime_error(d.label() + ": VK_EXT_external_memory_host not enabled (see requiredDeviceExtensions())");
    VkMemoryHostPointerPropertiesEXT hp{VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    O2G_CHECK(getProps(d.handle(), VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, ptr, &hp));
    HostImport h;
    VkExternalMemoryBufferCreateInfo eb{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, nullptr,
                                        VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};
    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &eb, 0, bytes,
                           VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                           VK_SHARING_MODE_EXCLUSIVE};
    O2G_CHECK(vkCreateBuffer(d.handle(), &bci, nullptr, &h.buf));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(d.handle(), h.buf, &req);
    req.memoryTypeBits &= hp.memoryTypeBits;
    req.size = bytes;
    VkImportMemoryHostPointerInfoEXT imp{VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT, nullptr,
                                         VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, ptr};
    h.mem = d.allocate(req, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT, 0, &imp);
    O2G_CHECK(vkBindBufferMemory(d.handle(), h.buf, h.mem, 0));
    return h;
}

}  // namespace

FrameLink::FrameLink(Device& src, Device& dst, const FrameLinkConfig& cfg) : src_(src), dst_(dst), cfg_(cfg) {
    if (cfg_.slotBytes == 0) throw std::invalid_argument("FrameLink: slotBytes is 0");
    cfg_.slots = std::clamp<uint32_t>(cfg_.slots, 2, 8);
    for (auto* d : {&src_, &dst_})
        for (auto& e : requiredDeviceExtensions())
            if (!d->extensionEnabled(e.c_str()))
                throw std::runtime_error("FrameLink: " + d->label() + " lacks " + e +
                                         " (add o2g::link::requiredDeviceExtensions() to Device::Options)");
    if (cfg_.sync == SyncMode::SyncFd && !(syncFdSupported(src_, true) && syncFdSupported(dst_, false)))
        cfg_.sync = SyncMode::CpuWait;  // describe() says so
    if (cfg_.timestamps && !(hostQueryReset(src_) && hostQueryReset(dst_) && src_.hasCalibratedClock() &&
                             dst_.hasCalibratedClock()))
        cfg_.timestamps = false;

    const uint64_t align = std::max(hostAlign(src_), hostAlign(dst_));
    stride_ = (cfg_.slotBytes + align - 1) / align * align;
    hostBytes_ = size_t(stride_) * cfg_.slots;
    void* p = mmap(nullptr, hostBytes_, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    if (p == MAP_FAILED) throw std::runtime_error("FrameLink: mmap of " + std::to_string(hostBytes_) + " bytes failed");
    host_ = p;
    try {
        HostImport s = importHost(src_, host_, hostBytes_);
        srcHostBuf_ = s.buf; srcHostMem_ = s.mem;
        HostImport d = importHost(dst_, host_, hostBytes_);
        dstHostBuf_ = d.buf; dstHostMem_ = d.mem;
    } catch (...) {
        release();
        throw;
    }

    srcPool_ = makePool(src_, src_.transfer().family);
    dstPool_ = makePool(dst_, dst_.transfer().family);
    srcTl_ = makeTimeline(src_);
    dstTl_ = makeTimeline(dst_);
    if (cfg_.timestamps) {
        srcQp_ = makeQp(src_, 2 * cfg_.slots);
        dstQp_ = makeQp(dst_, 2 * cfg_.slots);
    }
    if (cfg_.sync == SyncMode::SyncFd) {
        getSemFd_ = reinterpret_cast<PFN_vkGetSemaphoreFdKHR>(vkGetDeviceProcAddr(src_.handle(), "vkGetSemaphoreFdKHR"));
        importSemFd_ = reinterpret_cast<PFN_vkImportSemaphoreFdKHR>(vkGetDeviceProcAddr(dst_.handle(), "vkImportSemaphoreFdKHR"));
    }
    for (uint32_t i = 0; i < cfg_.slots; ++i) {
        auto s = std::make_unique<Slot>();
        s->index = i;
        s->offset = stride_ * i;
        s->srcCb = makeCb(src_, srcPool_);
        s->dstCb = makeCb(dst_, dstPool_);
        if (cfg_.sync == SyncMode::SyncFd) {
            VkExportSemaphoreCreateInfo es{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO, nullptr,
                                           VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
            VkSemaphoreCreateInfo ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &es};
            O2G_CHECK(vkCreateSemaphore(src_.handle(), &ci, nullptr, &s->srcBin));
            VkSemaphoreCreateInfo ci2{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
            O2G_CHECK(vkCreateSemaphore(dst_.handle(), &ci2, nullptr, &s->dstBin));
        }
        slots_.push_back(std::move(s));
    }
    history_.resize(cfg_.slots * 4);
    historyId_.assign(cfg_.slots * 4, 0);
    if (cfg_.sync == SyncMode::CpuWait) worker_ = std::thread([this] { workerLoop(); });
}

FrameLink::~FrameLink() { release(); }

void FrameLink::release() {
    if (worker_.joinable()) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stop_ = true;
        }
        cv_.notify_all();
        worker_.join();
    }
    if (src_.handle()) vkDeviceWaitIdle(src_.handle());
    if (dst_.handle()) vkDeviceWaitIdle(dst_.handle());
    for (auto& s : slots_) {
        if (s->srcBin) vkDestroySemaphore(src_.handle(), s->srcBin, nullptr);
        if (s->dstBin) vkDestroySemaphore(dst_.handle(), s->dstBin, nullptr);
    }
    slots_.clear();
    if (srcQp_) vkDestroyQueryPool(src_.handle(), srcQp_, nullptr);
    if (dstQp_) vkDestroyQueryPool(dst_.handle(), dstQp_, nullptr);
    if (srcTl_) vkDestroySemaphore(src_.handle(), srcTl_, nullptr);
    if (dstTl_) vkDestroySemaphore(dst_.handle(), dstTl_, nullptr);
    if (srcPool_) vkDestroyCommandPool(src_.handle(), srcPool_, nullptr);
    if (dstPool_) vkDestroyCommandPool(dst_.handle(), dstPool_, nullptr);
    if (srcHostBuf_) vkDestroyBuffer(src_.handle(), srcHostBuf_, nullptr);
    if (dstHostBuf_) vkDestroyBuffer(dst_.handle(), dstHostBuf_, nullptr);
    if (srcHostMem_) src_.free(srcHostMem_);
    if (dstHostMem_) dst_.free(dstHostMem_);
    // memory must be freed on both devices before the pages go away
    if (host_) munmap(host_, hostBytes_);
    srcQp_ = dstQp_ = VK_NULL_HANDLE;
    srcTl_ = dstTl_ = VK_NULL_HANDLE;
    srcPool_ = dstPool_ = VK_NULL_HANDLE;
    srcHostBuf_ = dstHostBuf_ = VK_NULL_HANDLE;
    srcHostMem_ = dstHostMem_ = VK_NULL_HANDLE;
    host_ = nullptr;
}

std::string FrameLink::describe() const {
    return std::string(cfg_.sync == SyncMode::SyncFd ? "sync_fd" : "cpu-wait") + ", " + std::to_string(cfg_.slots) +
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
        VkResult r = vkWaitSemaphores(dst_.handle(), &wi, 5'000'000'000ull);
        if (r != VK_SUCCESS) throw std::runtime_error("FrameLink: slot still busy after 5 s (transfer " + std::to_string(s.lastId) + ")");
        collect(s);
    }
    s.lastId = id;
    s.collected = false;
    if (cfg_.timestamps) {
        vkResetQueryPool(src_.handle(), srcQp_, 2 * s.index, 2);
        vkResetQueryPool(dst_.handle(), dstQp_, 2 * s.index, 2);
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
        if (vkGetQueryPoolResults(src_.handle(), srcQp_, 2 * s.index, 2, sizeof a, a, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS &&
            vkGetQueryPoolResults(dst_.handle(), dstQp_, 2 * s.index, 2, sizeof b, b, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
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
    memBarrier(cb, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT,
               VK_ACCESS_2_HOST_READ_BIT);
    if (cfg_.timestamps) vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, srcQp_, 2 * s.index + 1);
    O2G_CHECK(vkEndCommandBuffer(cb));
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
        O2G_CHECK(vkQueueSubmit2(src_.transfer().queue, 1, &si, VK_NULL_HANDLE));
    }

    if (cfg_.sync == SyncMode::SyncFd) {
        int fd = -1;
        VkSemaphoreGetFdInfoKHR gi{VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR, nullptr, s.srcBin,
                                   VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
        {
            core::SubmitTrace::Call trace(core::SubmitCall::SemFdExport, core::traceKey(src_.handle()));
            O2G_CHECK(getSemFd_(src_.handle(), &gi, &fd));
        }
        // fd == -1 means "already signaled"; importing -1 is valid for sync_fd.
        VkImportSemaphoreFdInfoKHR ii{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR, nullptr, s.dstBin,
                                      VK_SEMAPHORE_IMPORT_TEMPORARY_BIT, VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT, fd};
        VkResult r;
        {
            core::SubmitTrace::Call trace(core::SubmitCall::SemFdImport, core::traceKey(dst_.handle()));
            r = importSemFd_(dst_.handle(), &ii);
        }
        if (r != VK_SUCCESS) {
            if (fd >= 0) close(fd);
            O2G_CHECK(r);
        }
        submitDst(s, id);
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
    core::SubmitTrace* tr = core::SubmitTrace::active();
    const int64_t rec0 = tr ? tr->now() : 0;
    begin(cb);
    if (cfg_.timestamps) vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, dstQp_, 2 * s.index);
    if (s.isImage) {
        layout(cb, s.dstImage, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
               VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, 0, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        VkBufferImageCopy r{};
        r.bufferOffset = s.offset;
        r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        r.imageExtent = {s.extent.width, s.extent.height, 1};
        vkCmdCopyBufferToImage(cb, dstHostBuf_, s.dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &r);
        if (s.dstFinal != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)
            layout(cb, s.dstImage, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, s.dstFinal, VK_PIPELINE_STAGE_2_COPY_BIT,
                   VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_NONE, 0);
    } else {
        VkBufferCopy c{s.offset, s.dstOffset, s.bytes};
        vkCmdCopyBuffer(cb, dstHostBuf_, s.dstBuffer, 1, &c);
    }
    if (cfg_.timestamps) vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, dstQp_, 2 * s.index + 1);
    O2G_CHECK(vkEndCommandBuffer(cb));
    if (tr) tr->record(core::SubmitCall::LinkRecordDst, rec0, tr->now(), core::traceKey(dst_.handle()), 0);

    VkSemaphoreSubmitInfo waits[2];
    uint32_t nw = 0;
    if (cfg_.sync == SyncMode::SyncFd)
        waits[nw++] = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, s.dstBin, 0, VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, 0};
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
    O2G_CHECK(vkQueueSubmit2(dst_.transfer().queue, 1, &si, VK_NULL_HANDLE));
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
            VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, nullptr, 0, 1, &srcTl_, &id};
            if (vkWaitSemaphores(src_.handle(), &wi, 5'000'000'000ull) != VK_SUCCESS)
                throw std::runtime_error("source copy " + std::to_string(id) + " not done after 5 s");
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
    core::SubmitTrace* tr = core::SubmitTrace::active();
    s.traceRecordStart = tr ? tr->now() : 0;
    begin(cb);
    if (cfg_.timestamps) vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, srcQp_, 2 * s.index);
    VkBufferImageCopy r{};
    r.bufferOffset = s.offset;
    r.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    r.imageExtent = {extent.width, extent.height, 1};
    vkCmdCopyImageToBuffer(cb, srcImage, srcLayout, srcHostBuf_, 1, &r);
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
    core::SubmitTrace* tr = core::SubmitTrace::active();
    s.traceRecordStart = tr ? tr->now() : 0;
    begin(cb);
    if (cfg_.timestamps) vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, srcQp_, 2 * s.index);
    VkBufferCopy c{srcOffset, s.offset, bytes};
    vkCmdCopyBuffer(cb, srcBuffer, srcHostBuf_, 1, &c);
    submitSrc(s, id, srcWait, srcWaitValue);
    return {id, dstTl_, id};
}

VkResult FrameLink::wait(uint64_t id, uint64_t timeoutNs) {
    VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, nullptr, 0, 1, &dstTl_, &id};
    VkResult r = vkWaitSemaphores(dst_.handle(), &wi, timeoutNs);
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
    vkGetSemaphoreCounterValue(dst_.handle(), dstTl_, &v);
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
    O2G_CHECK(vkCreateImage(d.handle(), &ci, nullptr, &li.image));
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(d.handle(), li.image, &req);
    try {
        li.memory = d.allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    } catch (...) {
        vkDestroyImage(d.handle(), li.image, nullptr);
        throw;
    }
    O2G_CHECK(vkBindImageMemory(d.handle(), li.image, li.memory, 0));
    if (usage & (VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT)) {
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = li.image;
        vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vi.format = format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        O2G_CHECK(vkCreateImageView(d.handle(), &vi, nullptr, &li.view));
    }
    return li;
}

void destroy(Device& d, LinkImage& img) {
    if (img.view) vkDestroyImageView(d.handle(), img.view, nullptr);
    if (img.image) vkDestroyImage(d.handle(), img.image, nullptr);
    if (img.memory) d.free(img.memory);
    img = LinkImage{};
}

}  // namespace o2g::link
