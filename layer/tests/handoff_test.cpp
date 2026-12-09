// Open2GPU layer: the GPU hand-off seam (src/sem_handoff.h), CPU only: the
// per-platform choices for both backends, and the sync_fd hand-off against
// stand-in driver commands that record what they get. No Vulkan driver.
// SPDX-License-Identifier: MIT
#include "sem_handoff.h"
#include "twin_plan.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <type_traits>
#include <vector>

namespace {

int gChecks = 0, gFailed = 0;
#define CHECK(c)                                                         \
    do {                                                                 \
        ++gChecks;                                                       \
        if (!(c)) {                                                      \
            ++gFailed;                                                   \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
        }                                                                \
    } while (0)

using o2g::layer::HandoffBackend;

// Stand-in driver: what the hand-off asked for, and what it answers.
struct Drv {
    VkResult exportResult = VK_SUCCESS, importResult = VK_SUCCESS;
    int exportFd = 7;
    int exports = 0, imports = 0;
    VkSemaphoreGetFdInfoKHR gi{};
    VkImportSemaphoreFdInfoKHR ii{};
    VkDevice exportDev = VK_NULL_HANDLE, importDev = VK_NULL_HANDLE;
    std::vector<int> closed;
} D;

VKAPI_ATTR VkResult VKAPI_CALL getFd(VkDevice dev, const VkSemaphoreGetFdInfoKHR* gi, int* fd) {
    D.exports++;
    D.exportDev = dev;
    D.gi = *gi;
    if (D.exportResult == VK_SUCCESS) *fd = D.exportFd;
    return D.exportResult;
}
VKAPI_ATTR VkResult VKAPI_CALL importFd(VkDevice dev, const VkImportSemaphoreFdInfoKHR* ii) {
    D.imports++;
    D.importDev = dev;
    D.ii = *ii;
    return D.importResult;
}
int closeFd(int fd) {
    D.closed.push_back(fd);
    return 0;
}

template <typename H>
H h(uintptr_t v) {
    if constexpr (std::is_pointer_v<H>)
        return reinterpret_cast<H>(v);
    else
        return static_cast<H>(v);
}

bool run() {
    return o2g::layer::handOffSyncFd(getFd, h<VkDevice>(0x10), h<VkSemaphore>(0x21), importFd, h<VkDevice>(0x30),
                                     h<VkSemaphore>(0x41), closeFd);
}

void testChoices() {
    using namespace o2g::layer;
#if defined(O2G_LAYER_HOST_RELAY)
    CHECK(kHandoffBackend == HandoffBackend::HostRelay);
#elif defined(_WIN32) || defined(O2G_LAYER_HANDOFF_FORCE_WIN32)
    CHECK(kHandoffBackend == HandoffBackend::Win32);
#else
    CHECK(kHandoffBackend == HandoffBackend::SyncFd);
#endif
    CHECK(std::string(handoffExtension(HandoffBackend::SyncFd)) == VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME);
    CHECK(std::string(handoffExtension(HandoffBackend::Win32)) == "VK_KHR_external_semaphore_win32");
    CHECK(handoffHandleType(HandoffBackend::SyncFd) == VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT);
    CHECK(handoffHandleType(HandoffBackend::Win32) == VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT);
    CHECK(handoffExtension(HandoffBackend::HostRelay) == nullptr && handoffHandleType(HandoffBackend::HostRelay) == 0);
    CHECK(std::string(handoffName(HandoffBackend::SyncFd)) == "sync_fd" &&
          std::string(handoffName(HandoffBackend::Win32)) == "win32-stub" &&
          std::string(handoffName(HandoffBackend::HostRelay)) == "host-relay");
    // the twin requests the platform's hand-off extension, the host relay none (twin_plan.h keeps its own copy
    // of the choice)
    if (handoffExtension(kHandoffBackend))
        CHECK(linkOptionalExtensions().size() == 1 && linkOptionalExtensions()[0] == handoffExtension(kHandoffBackend));
    else
        CHECK(linkOptionalExtensions().empty());

    // the commands each hand-off needs on a device
    DeviceDispatch none, fd, relay;
    fd.GetSemaphoreFdKHR = getFd;
    fd.ImportSemaphoreFdKHR = importFd;
    relay.WaitSemaphores = reinterpret_cast<PFN_vkWaitSemaphores>(+[](VkDevice, const VkSemaphoreWaitInfo*, uint64_t) {
        return VK_SUCCESS;
    });
    relay.SignalSemaphore = reinterpret_cast<PFN_vkSignalSemaphore>(+[](VkDevice, const VkSemaphoreSignalInfo*) {
        return VK_SUCCESS;
    });
    CHECK(canHandOff(HandoffBackend::SyncFd, fd) && !canHandOff(HandoffBackend::SyncFd, relay) &&
          !canHandOff(HandoffBackend::SyncFd, none));
    CHECK(canHandOff(HandoffBackend::HostRelay, relay) && !canHandOff(HandoffBackend::HostRelay, fd) &&
          !canHandOff(HandoffBackend::HostRelay, none));
    DeviceDispatch waitOnly = relay;
    waitOnly.SignalSemaphore = nullptr;
    CHECK(!canHandOff(HandoffBackend::HostRelay, waitOnly));
    CHECK(!canHandOff(HandoffBackend::Win32, fd) && !canHandOff(HandoffBackend::Win32, relay));
    // the host relay needs no extension: never blocked by the twin's list (its commands are checked at setup)
    CHECK(handoffBlocker(HandoffBackend::HostRelay, {}).empty());

    // SyncFd: on when the twin's list has the fd extension, else the reason
    const std::vector<std::string> withFd = {"VK_KHR_swapchain", "VK_KHR_external_semaphore_fd"};
    const std::vector<std::string> noFd = {"VK_KHR_swapchain", "VK_EXT_external_memory_host"};
    CHECK(handoffBlocker(HandoffBackend::SyncFd, withFd).empty());
    CHECK(handoffBlocker(HandoffBackend::SyncFd, noFd) == "VK_KHR_external_semaphore_fd is not on both GPUs");
    CHECK(handoffBlocker(HandoffBackend::SyncFd, {}) == "VK_KHR_external_semaphore_fd is not on both GPUs");
    // Win32: always off, whatever the GPUs have, and says why
    const std::vector<std::string> withWin32 = {"VK_KHR_external_semaphore_win32", "VK_KHR_external_semaphore_fd"};
    for (const auto* l : {&withFd, &noFd, &withWin32}) {
        const std::string w = handoffBlocker(HandoffBackend::Win32, *l);
        CHECK(w.find("no GPU-side hand-off between two GPUs on Windows") == 0);
        CHECK(w.find("deviceUUID") != std::string::npos && w.find("stub") != std::string::npos);
    }
    CHECK(!handOffWin32(h<VkDevice>(1), h<VkSemaphore>(2), h<VkDevice>(3), h<VkSemaphore>(4)));
}

void testSyncFd() {
    // success: one export of src on the source device, one temporary import into dst; the import owns the fd
    D = {};
    CHECK(run());
    CHECK(D.exports == 1 && D.imports == 1 && D.closed.empty());
    CHECK(D.exportDev == h<VkDevice>(0x10) && D.importDev == h<VkDevice>(0x30));
    CHECK(D.gi.sType == VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR && D.gi.pNext == nullptr);
    CHECK(D.gi.semaphore == h<VkSemaphore>(0x21) && D.gi.handleType == VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT);
    CHECK(D.ii.sType == VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR && D.ii.pNext == nullptr);
    CHECK(D.ii.semaphore == h<VkSemaphore>(0x41) && D.ii.fd == 7);
    CHECK(D.ii.flags == VK_SEMAPHORE_IMPORT_TEMPORARY_BIT);  // a sync_fd is copied: temporary only
    CHECK(D.ii.handleType == VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT);

    // "already signalled" (-1) is handed on as it is
    D = {};
    D.exportFd = -1;
    CHECK(run() && D.ii.fd == -1 && D.closed.empty());

    // export fails: nothing imported, nothing closed
    D = {};
    D.exportResult = VK_ERROR_OUT_OF_HOST_MEMORY;
    CHECK(!run());
    CHECK(D.exports == 1 && D.imports == 0 && D.closed.empty());

    // import fails: the fd is closed once, by the hand-off
    D = {};
    D.importResult = VK_ERROR_INVALID_EXTERNAL_HANDLE;
    CHECK(!run());
    CHECK(D.imports == 1 && D.closed == std::vector<int>{7});

    // import of -1 fails: no fd to close
    D = {};
    D.exportFd = -1;
    D.importResult = VK_ERROR_INVALID_EXTERNAL_HANDLE;
    CHECK(!run() && D.closed.empty());

    // a device without the commands: no call
    D = {};
    CHECK(!o2g::layer::handOffSyncFd(nullptr, h<VkDevice>(1), h<VkSemaphore>(2), importFd, h<VkDevice>(3),
                                     h<VkSemaphore>(4), closeFd));
    CHECK(!o2g::layer::handOffSyncFd(getFd, h<VkDevice>(1), h<VkSemaphore>(2), nullptr, h<VkDevice>(3),
                                     h<VkSemaphore>(4), closeFd));
    CHECK(D.exports == 0 && D.imports == 0);

    // the platform entry with dispatch tables: the same calls on Linux, none with the Win32 stub
    o2g::layer::DeviceDispatch from, to;
    from.GetSemaphoreFdKHR = getFd;
    to.ImportSemaphoreFdKHR = importFd;
    D = {};
    const bool ok = o2g::layer::handOff(from, h<VkDevice>(0x10), h<VkSemaphore>(0x21), to, h<VkDevice>(0x30),
                                        h<VkSemaphore>(0x41));
    if (o2g::layer::kHandoffBackend == HandoffBackend::SyncFd)
        CHECK(ok && D.exports == 1 && D.imports == 1 && D.ii.semaphore == h<VkSemaphore>(0x41));
    else
        CHECK(!ok && D.exports == 0 && D.imports == 0);
}

}  // namespace

int main() {
    testChoices();
    testSyncFd();
    std::printf("handoff_test: %d checks, %d failed\n", gChecks, gFailed);
    return gFailed ? 1 : 0;
}
