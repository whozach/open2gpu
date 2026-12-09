// Open2GPU layer: the GPU-side hand-off between the two GPUs, per platform.
// A batch on one GPU signals a binary semaphore; its payload is exported and
// imported into a semaphore of the other GPU, which a batch there waits. The
// CPU never waits for it.
//
// Linux (SyncFd): VK_KHR_external_semaphore_fd with SYNC_FD handles, which the
// Vulkan spec lets any two devices share ("External semaphore handle types
// compatibility": no restriction on driverUUID or deviceUUID).
//
// Windows (Win32): a stub. VK_KHR_external_semaphore_win32 has no handle type
// two GPUs can share: OPAQUE_WIN32, OPAQUE_WIN32_KMT and D3D12_FENCE must be
// imported on a device with the same driverUUID and deviceUUID they were
// exported from (same table), and two GPUs have two deviceUUIDs. So the
// Windows build never turns routing on: handoffBlocker() says why, and
// handOff() returns false without a call. A real Windows hand-off needs
// another route (a device group, or a CPU wait between the GPUs); see
// docs/portability.md.
//
// HostRelay (build option O2G_LAYER_HOST_RELAY, off by default on every
// platform): no semaphore crosses. The signalling GPU signals a timeline of its
// own device; the waiting GPU's batch is submitted at once and waits on a
// timeline of its device, which a worker thread signals from the host once
// the first value is reached (core/link/host_relay.h; spec-legal: a timeline
// wait may be submitted before its signal, and vkSignalSemaphore is core 1.2).
// It costs a CPU wake-up per hand-off, which the layer counts. Not run on
// Windows yet: the Windows default stays the stub until a real run exists.
//
// O2G_LAYER_HANDOFF_FORCE_WIN32 (tests only) builds the Windows choice on
// Linux, so the fake driver can show that the layer then stays off.
// SPDX-License-Identifier: MIT
#pragma once

#include "dispatch.h"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace o2g::layer {

enum class HandoffBackend : uint8_t { SyncFd, Win32, HostRelay };

#if defined(O2G_LAYER_HOST_RELAY)
inline constexpr HandoffBackend kHandoffBackend = HandoffBackend::HostRelay;
#elif defined(_WIN32) || defined(O2G_LAYER_HANDOFF_FORCE_WIN32)
inline constexpr HandoffBackend kHandoffBackend = HandoffBackend::Win32;
#else
inline constexpr HandoffBackend kHandoffBackend = HandoffBackend::SyncFd;
#endif

inline const char* handoffName(HandoffBackend b) {
    return b == HandoffBackend::Win32 ? "win32-stub" : b == HandoffBackend::HostRelay ? "host-relay" : "sync_fd";
}

// The device extension the hand-off needs on both GPUs (null: none; the host
// relay needs only timeline semaphores, which routing needs anyway).
inline const char* handoffExtension(HandoffBackend b) {
    return b == HandoffBackend::Win32       ? "VK_KHR_external_semaphore_win32"
           : b == HandoffBackend::HostRelay ? nullptr
                                            : "VK_KHR_external_semaphore_fd";
}

// The handle type hand-off semaphores are made exportable with (0: none are).
inline VkExternalSemaphoreHandleTypeFlags handoffHandleType(HandoffBackend b) {
    return b == HandoffBackend::Win32       ? VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT
           : b == HandoffBackend::HostRelay ? 0
                                            : VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
}

// The commands the hand-off needs on one device (besides DeviceDispatch::canRoute()).
inline bool canHandOff(HandoffBackend b, const DeviceDispatch& dd) {
    switch (b) {
        case HandoffBackend::SyncFd: return dd.GetSemaphoreFdKHR && dd.ImportSemaphoreFdKHR;
        case HandoffBackend::HostRelay: return dd.WaitSemaphores && dd.SignalSemaphore;
        case HandoffBackend::Win32: return false;  // the stub
    }
    return false;
}

// Why the two GPUs cannot hand semaphores to each other ("" = they can).
// `twinRequested`: the twin's extension list (the link's extensions are only
// requested when both GPUs have them).
inline std::string handoffBlocker(HandoffBackend b, const std::vector<std::string>& twinRequested) {
    if (b == HandoffBackend::Win32)
        return "no GPU-side hand-off between two GPUs on Windows (every Win32 semaphore handle type needs the "
               "same deviceUUID on both sides; the Windows hand-off is a stub)";
    if (b == HandoffBackend::HostRelay) return {};  // no extension; the commands are checked at setup (canHandOff)
    for (const std::string& e : twinRequested)
        if (e == handoffExtension(b)) return {};
    return std::string(handoffExtension(b)) + " is not on both GPUs";
}

// SyncFd: export the sync_fd of `src` (its signal submitted) on `fromDev` and
// import it into `dst` on `toDev`, temporarily (a sync_fd is copied, not
// referenced). A successful import owns the fd; otherwise `closeFd` closes it
// (-1, "already signalled", is not an open fd).
inline bool handOffSyncFd(PFN_vkGetSemaphoreFdKHR getFd, VkDevice fromDev, VkSemaphore src,
                          PFN_vkImportSemaphoreFdKHR importFd, VkDevice toDev, VkSemaphore dst, int (*closeFd)(int)) {
    if (!getFd || !importFd) return false;
    VkSemaphoreGetFdInfoKHR gi{};
    gi.sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR;
    gi.semaphore = src;
    gi.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
    int fd = -1;
    if (getFd(fromDev, &gi, &fd) != VK_SUCCESS) return false;
    VkImportSemaphoreFdInfoKHR ii{};
    ii.sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR;
    ii.semaphore = dst;
    ii.flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT;
    ii.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
    ii.fd = fd;  // -1 means "already signalled", valid for sync_fd
    if (importFd(toDev, &ii) == VK_SUCCESS) return true;  // the import owns the fd
    if (fd >= 0 && closeFd) closeFd(fd);
    return false;
}

// Win32 stub: never hands off (see the top of this file). A real one would
// call vkGetSemaphoreWin32HandleKHR on `fromDev`, vkImportSemaphoreWin32HandleKHR
// on `toDev`, then CloseHandle (importing a Win32 handle does not take it) -
// and would fail the import for two GPUs, whose deviceUUIDs differ.
inline bool handOffWin32(VkDevice /*fromDev*/, VkSemaphore /*src*/, VkDevice /*toDev*/, VkSemaphore /*dst*/) {
    return false;
}

// The platform's hand-off from `from`'s device to `to`'s.
// The host relay does not come through here (the layer posts to its relay).
inline bool handOff(const DeviceDispatch& from, VkDevice fromDev, VkSemaphore src, const DeviceDispatch& to,
                    VkDevice toDev, VkSemaphore dst) {
    if constexpr (kHandoffBackend == HandoffBackend::HostRelay) {
        (void)from, (void)fromDev, (void)src, (void)to, (void)toDev, (void)dst;
        return false;
    } else if constexpr (kHandoffBackend == HandoffBackend::Win32) {
        (void)from;
        (void)to;
        return handOffWin32(fromDev, src, toDev, dst);
    } else {
#if defined(_WIN32)
        return false;  // not reached: the Windows build is Win32
#else
        return handOffSyncFd(from.GetSemaphoreFdKHR, fromDev, src, to.ImportSemaphoreFdKHR, toDev, dst, ::close);
#endif
    }
}

}  // namespace o2g::layer
