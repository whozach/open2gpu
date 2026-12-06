// Open2GPU core: CPU-memcpy frame transport. SPDX-License-Identifier: MIT
#include "afr/cpu_transport.h"

#include "vk/check.h"
#include "vk/clock.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace o2g::core {

namespace {

void beginOneTime(VkCommandBuffer cb) {
    O2G_CHECK(vkResetCommandBuffer(cb, 0));
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    O2G_CHECK(vkBeginCommandBuffer(cb, &bi));
}

void submit(VkQueue q, VkCommandBuffer cb, VkSemaphore wait, uint64_t waitValue,
            VkSemaphore signal, uint64_t signalValue) {
    VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cbi.commandBuffer = cb;
    VkSemaphoreSubmitInfo w{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    w.semaphore = wait;
    w.value = waitValue;
    w.stageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    VkSemaphoreSubmitInfo s{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    s.semaphore = signal;
    s.value = signalValue;
    s.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    si.waitSemaphoreInfoCount = wait ? 1 : 0;
    si.pWaitSemaphoreInfos = &w;
    si.commandBufferInfoCount = 1;
    si.pCommandBufferInfos = &cbi;
    si.signalSemaphoreInfoCount = 1;
    si.pSignalSemaphoreInfos = &s;
    O2G_CHECK(vkQueueSubmit2(q, 1, &si, VK_NULL_HANDLE));
}

}  // namespace

CpuCopyTransport::CpuCopyTransport(Device& src, Device& dst, VkExtent2D extent,
                                   uint32_t bytesPerPixel, uint32_t slots)
    : src_(src), dst_(dst), extent_(extent),
      bytes_(VkDeviceSize(extent.width) * extent.height * bytesPerPixel) {
    if (slots < 2 || slots > 8) throw std::invalid_argument("CpuCopyTransport: slots must be 2..8");
    const auto vis = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    slots_.resize(slots);
    for (Slot& s : slots_) {
        try {  // source side is read by the CPU: cached memory reads much faster
            s.srcBuf = createBuffer(src_, bytes_, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                                    vis | VK_MEMORY_PROPERTY_HOST_CACHED_BIT,
                                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        } catch (const std::runtime_error&) {
            s.srcBuf = createBuffer(src_, bytes_, VK_BUFFER_USAGE_TRANSFER_DST_BIT, vis,
                                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        }
        s.dstBuf = createBuffer(dst_, bytes_, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, vis,
                                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        s.srcCmd = allocateCommandBuffer(src_, src_.transfer());
        s.dstCmd = allocateCommandBuffer(dst_, dst_.transfer());
    }
    srcCopied_ = createTimelineSemaphore(src_, 0);
    dstDone_ = createTimelineSemaphore(dst_, 0);
    worker_ = std::thread([this] { workerLoop(); });
}

CpuCopyTransport::~CpuCopyTransport() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        stop_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) worker_.join();
    vkDeviceWaitIdle(src_.handle());
    vkDeviceWaitIdle(dst_.handle());
    for (Slot& s : slots_) {
        destroy(src_, s.srcBuf);
        destroy(dst_, s.dstBuf);
        if (s.srcCmd) vkFreeCommandBuffers(src_.handle(), src_.transfer().pool, 1, &s.srcCmd);
        if (s.dstCmd) vkFreeCommandBuffers(dst_.handle(), dst_.transfer().pool, 1, &s.dstCmd);
    }
    if (srcCopied_) vkDestroySemaphore(src_.handle(), srcCopied_, nullptr);
    if (dstDone_) vkDestroySemaphore(dst_.handle(), dstDone_, nullptr);
}

FrameTransport::Done CpuCopyTransport::send(uint64_t /*frame*/, VkImage src, VkSemaphore srcReady,
                                            uint64_t srcReadyValue, VkImage dst,
                                            VkImageLayout dstFinalLayout) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!error_.empty()) throw std::runtime_error("cpu transport: " + error_);
    }
    const uint64_t id = nextId_++;
    const size_t si = size_t(id % slots_.size());
    Slot& s = slots_[si];
    // Slot reuse: the transfer that used it last must have landed.
    if (id > slots_.size()) {
        if (waitTimeline(dst_, dstDone_, id - slots_.size(), 5'000'000'000ull) == VK_TIMEOUT)
            throw std::runtime_error("cpu transport: slot wait timed out");
    }

    // Source copy engine: image -> host buffer, after the frame is rendered.
    beginOneTime(s.srcCmd);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {extent_.width, extent_.height, 1};
    vkCmdCopyImageToBuffer(s.srcCmd, src, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, s.srcBuf.buffer, 1, &region);
    VkBufferMemoryBarrier2 hb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    hb.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    hb.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    hb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    hb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    hb.srcQueueFamilyIndex = hb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    hb.buffer = s.srcBuf.buffer;
    hb.size = VK_WHOLE_SIZE;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.bufferMemoryBarrierCount = 1;
    dep.pBufferMemoryBarriers = &hb;
    vkCmdPipelineBarrier2(s.srcCmd, &dep);
    O2G_CHECK(vkEndCommandBuffer(s.srcCmd));
    submit(src_.transfer().queue, s.srcCmd, srcReady, srcReadyValue, srcCopied_, id);

    {
        std::lock_guard<std::mutex> lk(mu_);
        jobs_.push_back({id, si, dst, dstFinalLayout});
    }
    cv_.notify_one();
    return {dstDone_, id};
}

void CpuCopyTransport::workerLoop() {
    for (;;) {
        Job j;
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [this] { return stop_ || !jobs_.empty(); });
            if (jobs_.empty()) return;  // stop requested and nothing left
            j = jobs_.front();
            jobs_.pop_front();
        }
        try {
            runJob(j);
        } catch (const std::exception& e) {
            std::lock_guard<std::mutex> lk(mu_);
            error_ = e.what();
            return;
        }
    }
}

void CpuCopyTransport::runJob(const Job& j) {
    if (waitTimeline(src_, srcCopied_, j.id, 5'000'000'000ull) == VK_TIMEOUT)
        throw std::runtime_error("source copy timed out");
    const int64_t t0 = monotonicNs();
    Slot& s = slots_[j.slot];
    std::memcpy(s.dstBuf.mapped, s.srcBuf.mapped, size_t(bytes_));

    // Recorded and submitted after the memcpy: the submission makes the host
    // writes visible to the destination GPU.
    VkCommandBuffer cb = s.dstCmd;
    beginOneTime(cb);
    imageBarrier(cb, j.dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                 VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_COPY_BIT,
                 VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {extent_.width, extent_.height, 1};
    vkCmdCopyBufferToImage(cb, s.dstBuf.buffer, j.dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    if (j.dstLayout != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)
        imageBarrier(cb, j.dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, j.dstLayout,
                     VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT,
                     VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT);
    O2G_CHECK(vkEndCommandBuffer(cb));
    submit(dst_.transfer().queue, cb, VK_NULL_HANDLE, 0, dstDone_, j.id);
    const double ms = double(monotonicNs() - t0) / 1e6;
    std::lock_guard<std::mutex> lk(mu_);
    copyMs_.push_back(ms);
    if (ms > 6.0) ++slow_;
}

FrameTransport::Stats CpuCopyTransport::stats() const {
    std::lock_guard<std::mutex> lk(mu_);
    Stats st;
    st.copies = copyMs_.size();
    st.slowCopies = slow_;
    if (!copyMs_.empty()) {
        std::vector<double> v = copyMs_;
        std::sort(v.begin(), v.end());
        st.p50Ms = v[v.size() / 2];
        st.p95Ms = v[std::min(v.size() - 1, size_t(double(v.size()) * 0.95))];
    }
    return st;
}

}  // namespace o2g::core
