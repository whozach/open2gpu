// Open2GPU core/link: move a finished image or buffer from one GPU to
// another (GPU1 -> GPU0) through pinned host memory. SPDX-License-Identifier: MIT
//
// How it works (numbers from docs/P0-RESULTS.md):
//   * A ring of 2-3 slots in ONE host allocation that we mmap ourselves
//     (anonymous, read-write, page aligned: an import of it is never refused)
//     and import into both devices with VK_EXT_external_memory_host.
//   * The source GPU's copy-engine queue copies image/buffer -> slot.
//   * The destination GPU's copy-engine queue waits for it and copies
//     slot -> image/buffer. Hand-off by sync_fd semaphore (GPU waits, no CPU in
//     the loop), or a CPU thread: one that waits and submits (CpuWait), or one
//     that waits and signals a timeline the copy-in already waits on (HostRelay,
//     link/host_relay.h: the copy-in is submitted by send() itself).
//
// Threading: one FrameLink must be used from one thread. It submits to the
// transfer() queue of both devices; the caller must not submit to those two
// queues at the same time from another thread.
//
// Typical use (AFR, frame N rendered on GPU1):
//   link.send(srcImage, TRANSFER_SRC_OPTIMAL, gpu1RenderDone, N + 1,
//             dstImage, SHADER_READ_ONLY_OPTIMAL)  -> Ticket
//   GPU0 work that reads dstImage waits on ticket.dstTimeline >= ticket.dstValue.
#pragma once

#include "link/host_relay.h"
#include "link/link_device.h"
#include "link/teardown.h"

#include <vulkan/vulkan.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace o2g::link {

enum class SyncMode {
    SyncFd,   // exported sync_fd semaphore, GPU0 waits on the GPU (default)
    CpuWait,  // worker thread waits for GPU1, then submits GPU0 (portable fallback)
    HostRelay,  // send() submits GPU0's copy-in at once, waiting on a GPU0 timeline that a
                // worker signals from the host once GPU1's copy-out is done (no worker submit;
                // the Windows route, docs/windows-link.md)
};

struct FrameLinkConfig {
    VkDeviceSize slotBytes = 0;   // >= largest image/buffer sent (e.g. 2560*1440*4)
    uint32_t slots = 3;           // 2..8
    SyncMode sync = SyncMode::SyncFd;
    bool timestamps = true;       // GPU timestamps around both copies (for timing())
    // HostRelay: the relay to post to (its owner stops it after this link's
    // shutdown); null = the link runs its own.
    HostRelay* relay = nullptr;
};

struct Ticket {
    uint64_t id = 0;                         // 1, 2, 3, ... in send order
    VkSemaphore dstTimeline = VK_NULL_HANDLE;  // timeline on the destination device
    uint64_t dstValue = 0;                   // dstTimeline >= dstValue: data is in dst
};

struct Timing {  // CLOCK_MONOTONIC ns (calibrated GPU timestamps)
    int64_t srcBegin = 0, srcEnd = 0;  // source GPU copy-out
    int64_t dstBegin = 0, dstEnd = 0;  // destination GPU copy-in
    int64_t submitted = 0;             // CPU time send() was called
};

class FrameLink {
public:
    // src = GPU that produced the data (GPU1), dst = GPU that needs it (GPU0).
#ifndef O2G_LINK_NO_CORE
    FrameLink(core::Device& src, core::Device& dst, const FrameLinkConfig& cfg);
#endif
    // Same on devices created elsewhere (e.g. by DXVK). Throws a clear
    // std::runtime_error if a device lacks an extension/feature the link needs.
    FrameLink(const ExternalDevice& src, const ExternalDevice& dst, const FrameLinkConfig& cfg);
    ~FrameLink();  // waits for all transfers
    FrameLink(const FrameLink&) = delete;
    FrameLink& operator=(const FrameLink&) = delete;

    // Image -> image (same extent and format on both sides, one mip/layer).
    // srcImage must be in srcLayout (TRANSFER_SRC_OPTIMAL or GENERAL) once
    //   srcWait >= srcWaitValue (a timeline on the src device; null = no wait).
    //   It must be usable from src.transfer()'s queue family (CONCURRENT
    //   sharing, or same family; see createLinkImage()).
    // dstImage content is discarded and replaced; it ends in dstFinalLayout.
    //   dstWait/dstWaitValue (timeline on dst, optional) = "dst image is free".
    // Blocks only when all slots are still in flight.
    Ticket send(VkImage srcImage, VkImageLayout srcLayout, VkSemaphore srcWait, uint64_t srcWaitValue,
                VkImage dstImage, VkImageLayout dstFinalLayout, VkExtent2D extent, VkFormat format,
                VkSemaphore dstWait = VK_NULL_HANDLE, uint64_t dstWaitValue = 0);

    // Buffer -> buffer, 'bytes' <= slotBytes.
    Ticket sendBuffer(VkBuffer srcBuffer, VkDeviceSize srcOffset, VkSemaphore srcWait, uint64_t srcWaitValue,
                      VkBuffer dstBuffer, VkDeviceSize dstOffset, VkDeviceSize bytes,
                      VkSemaphore dstWait = VK_NULL_HANDLE, uint64_t dstWaitValue = 0);

    // CPU wait until transfer 'id' landed on dst. VK_SUCCESS or VK_TIMEOUT.
    VkResult wait(uint64_t id, uint64_t timeoutNs = 2'000'000'000ull);
    void waitIdle();

    // Wait until every transfer submitted so far has landed (own timelines on
    // both devices only; never vkDeviceWaitIdle). false on timeout, device loss
    // or a worker error; *why says which. Sending may continue afterwards.
    bool drain(uint64_t timeoutNs = 5'000'000'000ull, std::string* why = nullptr);
    // drain(), then destroy everything. If the drain fails, nothing the GPUs may
    // still touch is destroyed or unmapped (see link/teardown.h, rule 2).
    // Idempotent; the destructor calls it. No send() after shutdown().
    TeardownReport shutdown(uint64_t timeoutNs = 5'000'000'000ull);
    // Non-blocking: true and fills 't' once transfer 'id' finished and is
    // still in the ring's history (last 'slots' * 4 transfers).
    bool timing(uint64_t id, Timing& t);

    VkSemaphore dstTimeline() const { return dstTl_; }
    VkSemaphore srcTimeline() const { return srcTl_; }  // value id = copy-out done
    SyncMode syncMode() const { return cfg_.sync; }
    // After send() threw: true if the failing call was on the destination device
    // (the hand-off import or the copy-in submit), false if on the source device.
    bool failedOnDestination() const { return dstStep_; }
    const FrameLinkConfig& config() const { return cfg_; }
    // Bytes of pinned host memory in the ring.
    size_t hostBytes() const { return hostBytes_; }
    std::string describe() const;

private:
    struct Slot;
    LinkDevice src_;
    LinkDevice dst_;
    FrameLinkConfig cfg_;
    VkDeviceSize stride_ = 0;
    void* host_ = nullptr;
    size_t hostBytes_ = 0;
    VkBuffer srcHostBuf_ = VK_NULL_HANDLE, dstHostBuf_ = VK_NULL_HANDLE;
    VkDeviceMemory srcHostMem_ = VK_NULL_HANDLE, dstHostMem_ = VK_NULL_HANDLE;
    VkCommandPool srcPool_ = VK_NULL_HANDLE, dstPool_ = VK_NULL_HANDLE;
    VkSemaphore srcTl_ = VK_NULL_HANDLE, dstTl_ = VK_NULL_HANDLE;
    VkSemaphore relayTl_ = VK_NULL_HANDLE;  // HostRelay: on dst, value id = copy-out done (host-signalled)
    std::unique_ptr<HostRelay> ownRelay_;
    HostRelay* relay_ = nullptr;
    VkQueryPool srcQp_ = VK_NULL_HANDLE, dstQp_ = VK_NULL_HANDLE;
    std::vector<std::unique_ptr<Slot>> slots_;
    uint64_t nextId_ = 1;
    uint64_t lastSubmitted_ = 0;            // highest id whose source copy was submitted
    std::atomic<uint64_t> dstSubmitted_{0};  // highest id whose destination copy was submitted
    bool dstStep_ = false;                   // send() is in its destination-device part
    bool down_ = false;
    TeardownReport downReport_;
    std::vector<Timing> history_;
    std::vector<uint64_t> historyId_;

    // CpuWait worker
    std::thread worker_;
    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<uint64_t> pending_;
    bool stop_ = false;
    bool abort_ = false;  // shutdown after a failed drain: drop pending work
    std::string workerError_;

    void init();
    Slot& acquire(uint64_t id);
    void destroyAll();
    void abandonAll();
    void submitSrc(Slot& s, uint64_t id, VkSemaphore srcWait, uint64_t srcWaitValue);
    void submitDst(Slot& s, uint64_t id);
    void collect(Slot& s);
    void workerLoop();
};

// Image helper: device-local 2D image whose sharing mode lets both the
// graphics and the copy-engine queue family of 'd' use it without
// ownership transfers (CONCURRENT when the families differ).
struct LinkImage {
    VkImage image = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;  // created when usage has SAMPLED/STORAGE/COLOR_ATTACHMENT
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkExtent2D extent{};
    VkFormat format = VK_FORMAT_UNDEFINED;
};
LinkImage createLinkImage(LinkDevice& d, VkExtent2D extent, VkFormat format, VkImageUsageFlags usage);
void destroy(LinkDevice& d, LinkImage& img);
#ifndef O2G_LINK_NO_CORE
LinkImage createLinkImage(core::Device& d, VkExtent2D extent, VkFormat format, VkImageUsageFlags usage);
void destroy(core::Device& d, LinkImage& img);
#endif

}  // namespace o2g::link
