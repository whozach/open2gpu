// Open2GPU core platform layer: files mapped into memory and shared with other
// processes (the live frame ring, metrics/frame_ring.cpp). SPDX-License-Identifier: MIT
//
// Linux: open + mmap(MAP_SHARED). Windows: CreateFileW (shared for read, write
// and delete) + CreateFileMappingW / MapViewOfFile. Paths are UTF-8.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace o2g::core::platform {

struct Mapping {
    uint8_t* base = nullptr;
    size_t size = 0;
};

// Which file a path names right now (inode and device; on Windows file index and volume serial).
struct FileId {
    uint64_t volume = 0, index = 0;
    bool operator==(const FileId& o) const { return volume == o.volume && index == o.index; }
    bool operator!=(const FileId& o) const { return !(*this == o); }
};

// Opens or creates 'path' for reading and writing ('fresh': emptied first),
// grows it to at least 'size' bytes and maps its first 'size' bytes shared.
// Never shrinks the file: another process may have it mapped (on Linux reading
// past a shrunk end kills the reader; on Windows the shrink is refused).
// Throws std::runtime_error with the reason.
Mapping mapReadWrite(const std::string& path, size_t size, bool fresh);

enum class MapStatus { Ok, Missing, Invalid };
// Maps an existing regular file read-only. 'sizeFor' gets up to 'headBytes'
// first bytes of the file and the file size, and returns how many bytes to map
// (0 = not a file to map: Invalid). The bytes it saw and the mapping come from
// one open file, so a rename over the path in between cannot mix two files.
MapStatus mapReadOnly(const std::string& path, size_t headBytes,
                      const std::function<size_t(const uint8_t* head, size_t n, uint64_t fileSize)>& sizeFor,
                      Mapping* out, FileId* id);

void unmap(Mapping& m);

// false = no such file (or it cannot be opened).
bool fileId(const std::string& path, FileId* id);

// Replaces 'to' by 'from' in one step (POSIX rename; on Windows MoveFileEx,
// which fails while another process has 'to' mapped). false + reason on failure.
bool replaceFile(const std::string& from, const std::string& to, std::string* err);
void removeFile(const std::string& path);

}  // namespace o2g::core::platform
