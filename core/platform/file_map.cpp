// Open2GPU core platform layer: shared file mappings (see file_map.h). SPDX-License-Identifier: MIT
#include "platform/file_map.h"

#include <cstring>
#include <stdexcept>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#endif

namespace o2g::core::platform {

#ifdef _WIN32

namespace {
std::wstring wide(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n > 0 ? n : 0), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), &w[0], n);
    return w;
}
std::string lastError(const char* what) { return std::string(what) + " (error " + std::to_string(GetLastError()) + ")"; }
constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
}  // namespace

Mapping mapReadWrite(const std::string& path, size_t size, bool fresh) {
    HANDLE f = CreateFileW(wide(path).c_str(), GENERIC_READ | GENERIC_WRITE, kShareAll, nullptr,
                           fresh ? CREATE_ALWAYS : OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) throw std::runtime_error(lastError(("cannot open " + path).c_str()));
    LARGE_INTEGER cur{};
    if (!GetFileSizeEx(f, &cur)) {
        const std::string e = lastError("cannot read the file size");
        CloseHandle(f);
        throw std::runtime_error(e);
    }
    // The mapping's size grows the file when it is smaller; a larger file keeps its size.
    const uint64_t mapSize = uint64_t(cur.QuadPart) > size ? uint64_t(cur.QuadPart) : uint64_t(size);
    HANDLE m = CreateFileMappingW(f, nullptr, PAGE_READWRITE, DWORD(mapSize >> 32), DWORD(mapSize), nullptr);
    if (!m) {
        const std::string e = lastError("CreateFileMapping failed");
        CloseHandle(f);
        throw std::runtime_error(e);
    }
    void* v = MapViewOfFile(m, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, size);
    const std::string e = v ? std::string() : lastError("MapViewOfFile failed");
    CloseHandle(m);  // the view keeps the mapping and the file alive
    CloseHandle(f);
    if (!v) throw std::runtime_error(e);
    return Mapping{static_cast<uint8_t*>(v), size};
}

MapStatus mapReadOnly(const std::string& path, size_t headBytes,
                      const std::function<size_t(const uint8_t*, size_t, uint64_t)>& sizeFor, Mapping* out,
                      FileId* id) {
    *out = Mapping{};
    HANDLE f = CreateFileW(wide(path).c_str(), GENERIC_READ, kShareAll, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        return (e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND) ? MapStatus::Missing : MapStatus::Invalid;
    }
    BY_HANDLE_FILE_INFORMATION fi{};
    if (!GetFileInformationByHandle(f, &fi) || (fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        CloseHandle(f);
        return MapStatus::Invalid;
    }
    const uint64_t fileSize = (uint64_t(fi.nFileSizeHigh) << 32) | fi.nFileSizeLow;
    std::vector<uint8_t> head(headBytes);
    DWORD got = 0;
    if (headBytes && !ReadFile(f, head.data(), DWORD(headBytes), &got, nullptr)) got = 0;
    const size_t size = sizeFor(head.data(), size_t(got), fileSize);
    if (size == 0 || size > fileSize) {
        CloseHandle(f);
        return MapStatus::Invalid;
    }
    HANDLE m = CreateFileMappingW(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
    void* v = m ? MapViewOfFile(m, FILE_MAP_READ, 0, 0, size) : nullptr;
    if (m) CloseHandle(m);
    CloseHandle(f);
    if (!v) return MapStatus::Invalid;
    *out = Mapping{static_cast<uint8_t*>(v), size};
    if (id) *id = FileId{fi.dwVolumeSerialNumber, (uint64_t(fi.nFileIndexHigh) << 32) | fi.nFileIndexLow};
    return MapStatus::Ok;
}

void unmap(Mapping& m) {
    if (m.base) UnmapViewOfFile(m.base);
    m = Mapping{};
}

bool fileId(const std::string& path, FileId* id) {
    // No data access: only the file's identity (works while others have it open or mapped).
    HANDLE f = CreateFileW(wide(path).c_str(), 0, kShareAll, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION fi{};
    const bool ok = GetFileInformationByHandle(f, &fi) != 0;
    CloseHandle(f);
    if (ok && id) *id = FileId{fi.dwVolumeSerialNumber, (uint64_t(fi.nFileIndexHigh) << 32) | fi.nFileIndexLow};
    return ok;
}

bool replaceFile(const std::string& from, const std::string& to, std::string* err) {
    if (MoveFileExW(wide(from).c_str(), wide(to).c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    if (err) *err = lastError("MoveFileEx failed");
    return false;
}

void removeFile(const std::string& path) { DeleteFileW(wide(path).c_str()); }

#else  // POSIX

Mapping mapReadWrite(const std::string& path, size_t size, bool fresh) {
    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | (fresh ? O_TRUNC : 0), 0644);
    if (fd < 0) throw std::runtime_error("cannot open " + path + ": " + std::strerror(errno));
    struct stat sb {};
    if (fstat(fd, &sb) != 0 || (uint64_t(sb.st_size) < size && ftruncate(fd, off_t(size)) != 0)) {
        const int e = errno;
        ::close(fd);
        throw std::runtime_error(std::string("cannot size ") + path + ": " + std::strerror(e));
    }
    void* m = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    const int e = errno;
    ::close(fd);
    if (m == MAP_FAILED) throw std::runtime_error(std::string("mmap failed: ") + std::strerror(e));
    return Mapping{static_cast<uint8_t*>(m), size};
}

MapStatus mapReadOnly(const std::string& path, size_t headBytes,
                      const std::function<size_t(const uint8_t*, size_t, uint64_t)>& sizeFor, Mapping* out,
                      FileId* id) {
    *out = Mapping{};
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return errno == ENOENT || errno == ENOTDIR ? MapStatus::Missing : MapStatus::Invalid;
    struct stat sb {};
    if (fstat(fd, &sb) != 0 || !S_ISREG(sb.st_mode)) {
        ::close(fd);
        return MapStatus::Invalid;
    }
    std::vector<uint8_t> head(headBytes);
    const ssize_t got = headBytes ? pread(fd, head.data(), headBytes, 0) : 0;
    const size_t size = sizeFor(head.data(), got > 0 ? size_t(got) : 0, uint64_t(sb.st_size));
    if (size == 0 || size > uint64_t(sb.st_size)) {
        ::close(fd);
        return MapStatus::Invalid;
    }
    void* m = mmap(nullptr, size, PROT_READ, MAP_SHARED, fd, 0);
    ::close(fd);
    if (m == MAP_FAILED) return MapStatus::Invalid;
    *out = Mapping{static_cast<uint8_t*>(m), size};
    if (id) *id = FileId{uint64_t(sb.st_dev), uint64_t(sb.st_ino)};
    return MapStatus::Ok;
}

void unmap(Mapping& m) {
    if (m.base) munmap(m.base, m.size);
    m = Mapping{};
}

bool fileId(const std::string& path, FileId* id) {
    struct stat sb {};
    if (::stat(path.c_str(), &sb) != 0) return false;
    if (id) *id = FileId{uint64_t(sb.st_dev), uint64_t(sb.st_ino)};
    return true;
}

bool replaceFile(const std::string& from, const std::string& to, std::string* err) {
    if (std::rename(from.c_str(), to.c_str()) == 0) return true;
    if (err) *err = std::strerror(errno);
    return false;
}

void removeFile(const std::string& path) { ::unlink(path.c_str()); }

#endif

}  // namespace o2g::core::platform
