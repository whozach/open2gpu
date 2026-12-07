// Open2GPU core platform layer: anonymous host memory for the GPUs to import
// (the link's pinned ring, core/link/frame_link.cpp, and the paired host heap,
// core/link/paired_alloc.cpp). SPDX-License-Identifier: MIT
//
// Linux: mmap(MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE), mlock when asked.
// Windows: VirtualAlloc(MEM_COMMIT | MEM_RESERVE), every page touched, and
// when asked VirtualLock after the working-set minimum was raised by the block
// (VirtualLock can only pin what fits into the minimum).
//
// The memory is our own: a Vulkan import of it (VK_EXT_external_memory_host)
// is never refused for a foreign mapping. Pinning by the driver at import time
// does not need the lock (Linux: imports do not count against RLIMIT_MEMLOCK);
// the lock is for tests and for a driver that would want it.
#pragma once

#include <cstddef>
#include <string>

namespace o2g::core::platform {

struct HostMemory {
    void* base = nullptr;
    size_t bytes = 0;     // rounded up to pageSize()
    bool locked = false;  // pinned by us (mlock / VirtualLock)
    explicit operator bool() const { return base != nullptr; }
};

size_t pageSize();
// Alignment of the address a new block starts at: the page size on Linux, the
// allocation granularity (64 KiB) on Windows. A host import alignment up to
// this needs no padding.
size_t allocationAlignment();

// Zeroed, read-write, committed and touched memory of at least 'bytes'
// (rounded up to the page size). lock = also pin it; a failed lock leaves the
// block allocated and usable but unlocked (locked = false, *err says why).
// Empty result (and *err) when the memory cannot be had. bytes 0 = empty.
HostMemory allocHostMemory(size_t bytes, bool lock = false, std::string* err = nullptr);
// Unlocks (if locked) and releases. Every GPU import of it must be freed first.
// Safe on an empty block; leaves it empty.
void freeHostMemory(HostMemory& m);

}  // namespace o2g::core::platform
