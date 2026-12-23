// SPDX-License-Identifier: Apache-2.0

#include "file_io.h"
#include "compiler.h"
#include "string_growth.h"

#include <algorithm>
#include <climits>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace RayoMd::File {

#ifdef _WIN32
intptr_t OpenRegular(const Path& path, uint64_t& size) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return (intptr_t)INVALID_HANDLE_VALUE;
    LARGE_INTEGER length = {};
    if (GetFileType(file) != FILE_TYPE_DISK || !GetFileSizeEx(file, &length) || length.QuadPart < 0) {
        CloseHandle(file);
        return (intptr_t)INVALID_HANDLE_VALUE;
    }
    size = (uint64_t)length.QuadPart;
    return (intptr_t)file;
}
#else
namespace {

// OpenRegular, with what its fstat said. Out of line: inlined into each ReadAll it added 137
// bytes to each.
RAYOMD_NOINLINE int OpenStat(const Path& path, struct stat& info) {
    // Non-blocking, as opening a FIFO without a writer waits for one; made blocking again once
    // fstat says it is a regular file, where O_NONBLOCK means nothing anyway.
    const int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
    if (fd < 0) return -1;
    const int flags = ::fstat(fd, &info) == 0 && S_ISREG(info.st_mode) && info.st_size >= 0 ? ::fcntl(fd, F_GETFL) : -1;
    if (flags < 0 || ::fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) != 0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

} // namespace

int OpenRegular(const Path& path, uint64_t& size) {
    struct stat info {};
    const int fd = OpenStat(path, info);
    if (fd >= 0) size = (uint64_t)info.st_size;
    return fd;
}

int OpenRegular(const Path& path, FileIdentity& identity) {
    identity = FileIdentity();
    struct stat info {};
    const int fd = OpenStat(path, info);
    if (fd < 0) return -1;
    IdentityOf(info, identity);
    identity.opened = true;
    return fd;
}

void IdentityOf(const struct stat& info, FileIdentity& identity) {
#ifdef __APPLE__
    const struct timespec modified = info.st_mtimespec, changed = info.st_ctimespec;
#else
    const struct timespec modified = info.st_mtim, changed = info.st_ctim;
#endif
    identity.volume = (uint64_t)info.st_dev;
    identity.index = (uint64_t)info.st_ino;
    identity.size = (uint64_t)info.st_size;
    identity.modified = (uint64_t)modified.tv_sec * 1000000000u + (uint64_t)modified.tv_nsec;
    identity.changed = (uint64_t)changed.tv_sec * 1000000000u + (uint64_t)changed.tv_nsec;
}
#endif

std::FILE* Open(const Path& path, const char* mode) {
    char flags[8] = {};
    size_t length = 0;
    while (length + 2 < sizeof(flags) && mode[length]) {
        flags[length] = mode[length];
        length++;
    }
#ifdef _WIN32
    wchar_t wideMode[8] = {};
    for (size_t i = 0; i < length; i++) wideMode[i] = (wchar_t)flags[i];
    if (flags[0] == 'r' && std::strchr(flags, '+') == nullptr) {
        // The handle OpenRegular checked, not inheritable (no security attributes), under a FILE.
        uint64_t size = 0;
        const intptr_t handle = OpenRegular(path, size);
        if (handle == (intptr_t)INVALID_HANDLE_VALUE) return nullptr;
        const int fd = _open_osfhandle(handle, _O_RDONLY | (std::strchr(flags, 'b') ? _O_BINARY : 0));
        if (fd < 0) {
            CloseHandle((HANDLE)handle);
            return nullptr;
        }
        std::FILE* file = _wfdopen(fd, wideMode);
        if (!file) _close(fd);
        return file;
    }
    wideMode[length] = L'N';   // _wfopen: the handle stays out of child processes
    return _wfopen(path.c_str(), wideMode);
#else
    if (flags[0] == 'r' && std::strchr(flags, '+') == nullptr) {
        uint64_t size = 0;
        const int fd = OpenRegular(path, size);
        if (fd < 0) return nullptr;
        std::FILE* file = ::fdopen(fd, flags);
        if (!file) ::close(fd);
        return file;
    }
    flags[length] = 'e';   // glibc: O_CLOEXEC, so the descriptor never leaks into a child process
    return std::fopen(path.c_str(), flags);
#endif
}

long long SizeOf(std::FILE* file) {
#ifdef _WIN32
    if (_fseeki64(file, 0, SEEK_END) != 0) return -1;
    return _ftelli64(file);
#else
    if (fseeko(file, 0, SEEK_END) != 0) return -1;
    return (long long)ftello(file);
#endif
}

bool SeekTo(std::FILE* file, long long offset) {
#ifdef _WIN32
    return _fseeki64(file, offset, SEEK_SET) == 0;
#else
    return fseeko(file, (off_t)offset, SEEK_SET) == 0;
#endif
}

// Makes `content` `size` bytes long for a read to fill: a string without zeroing it first (a
// picture's 260 KB were written twice), a vector as it must.
static void SizeForRead(std::string& content, size_t size) {
    ResizeForOverwrite(content, size);
}
static void SizeForRead(std::vector<uint8_t>& content, size_t size) {
    content.resize(size);
}

// `size` bytes of the open file `file` (OpenRegular) into `content`, at most `maximum`; closes it.
template <class Bytes>
static bool ReadOpened(
#ifdef _WIN32
    HANDLE file,
#else
    int fd,
#endif
    uint64_t size, size_t maximum, Bytes& content) {
    bool read = size <= maximum;
    if (read) SizeForRead(content, (size_t)size);
#ifdef _WIN32
    for (size_t offset = 0; read && offset < (size_t)size;) {
        DWORD got = 0;
        const DWORD chunk = (DWORD)std::min<uint64_t>(size - offset, 1u << 20);
        read = ReadFile(file, &content[offset], chunk, &got, nullptr) && got != 0;
        offset += got;
    }
    CloseHandle(file);
#else
    // A file that shrinks while it is read fails; one that grows keeps the size fstat said.
    for (size_t offset = 0; read && offset < (size_t)size;) {
        const ssize_t got = ::read(fd, &content[offset], (size_t)size - offset);
        if (got < 0 && errno == EINTR) continue;
        read = got > 0;
        if (read) offset += (size_t)got;
    }
    ::close(fd);
#endif
    return read;
}

template <class Bytes>
static bool ReadAllInto(const Path& path, size_t maximum, Bytes& content) {
    uint64_t size = 0;
#ifdef _WIN32
    const intptr_t handle = OpenRegular(path, size);
    if (handle == (intptr_t)INVALID_HANDLE_VALUE) return false;
    return ReadOpened((HANDLE)handle, size, maximum, content);
#else
    const int fd = OpenRegular(path, size);
    if (fd < 0) return false;
    return ReadOpened(fd, size, maximum, content);
#endif
}

#ifndef _WIN32
// Whether the file open as `fd` is the one its `canonical` path names, where the system tells (ReadCanonical).
static bool OpenedAt([[maybe_unused]] int fd, [[maybe_unused]] const Path& canonical) {
#ifdef __linux__
    char link[32];
    std::snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
    const std::string& expected = canonical;
    // One byte more than expected: a longer target is another file too.
    std::string target(expected.size() + 1, '\0');
    const ssize_t length = ::readlink(link, &target[0], target.size());
    return length >= 0 && (size_t)length == expected.size() && target.compare(0, expected.size(), expected) == 0;
#else
    return true;
#endif
}

bool ReadHead(const Path& path, bool canonical, size_t most, std::string& head, FileIdentity& identity) {
    const int fd = OpenRegular(path, identity);
    if (fd < 0) return false;
    if (canonical && !OpenedAt(fd, path)) {
        ::close(fd);
        return false;
    }
    return ReadOpened(fd, std::min<uint64_t>(identity.size, most), most, head);
}
#endif

template <class Bytes>
static bool ReadCanonicalInto(const Path& canonical, size_t maximum, Bytes& content) {
#ifndef _WIN32
    uint64_t size = 0;
    const int fd = OpenRegular(canonical, size);
    if (fd < 0) return false;
    if (!OpenedAt(fd, canonical)) {
        ::close(fd);
        return false;
    }
    return ReadOpened(fd, size, maximum, content);
#else
    return ReadAllInto(canonical, maximum, content);
#endif
}

bool ReadCanonical(const Path& canonical, size_t maximum, std::vector<uint8_t>& content) {
    return ReadCanonicalInto(canonical, maximum, content);
}

bool ReadCanonical(const Path& canonical, size_t maximum, std::string& content) {
    return ReadCanonicalInto(canonical, maximum, content);
}

bool ReadAll(const Path& path, size_t maximum, std::string& content) {
    return ReadAllInto(path, maximum, content);
}

bool ReadAll(const Path& path, size_t maximum, std::vector<uint8_t>& content) {
    return ReadAllInto(path, maximum, content);
}

bool ReadAll(const Path& path, size_t maximum, std::string& content, FileIdentity& identity) {
    identity = FileIdentity();
#ifdef _WIN32
    const intptr_t handle = OpenRegular(path, identity.size);
    if (handle == (intptr_t)INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle((HANDLE)handle, &info)) {
        CloseHandle((HANDLE)handle);
        return false;
    }
    identity.volume = info.dwVolumeSerialNumber;
    identity.index = (uint64_t)info.nFileIndexHigh << 32 | info.nFileIndexLow;
    identity.modified = (uint64_t)info.ftLastWriteTime.dwHighDateTime << 32 | info.ftLastWriteTime.dwLowDateTime;
    identity.changed = (uint64_t)info.ftCreationTime.dwHighDateTime << 32 | info.ftCreationTime.dwLowDateTime;
    identity.opened = true;
    return ReadOpened((HANDLE)handle, identity.size, maximum, content);
#else
    const int fd = OpenRegular(path, identity);
    if (fd < 0) return false;
    return ReadOpened(fd, identity.size, maximum, content);
#endif
}

bool WriteAll(const Path& path, std::string_view content, [[maybe_unused]] bool ownerOnly) {
#ifdef _WIN32
    std::FILE* file = Open(path, "wb");
    if (!file) return false;
    bool written = content.empty() || std::fwrite(content.data(), 1, content.size(), file) == content.size();
    if (std::fclose(file) != 0) written = false;
    return written;
#else
    uint64_t oldSize = 0;
    const int fd = OpenOutput(path, ownerOnly, oldSize);
    if (fd < 0) return false;
    bool written = true;
    const char* data = content.data();
    size_t left = content.size();
    while (written && left != 0) {
        const ssize_t count = ::write(fd, data, left);
        if (count > 0) {
            data += count;
            left -= (size_t)count;
        } else if (count == 0 || errno != EINTR) {
            written = false;
        }
    }
    return CloseOutput(fd, oldSize, content.size(), written);
#endif
}

#ifndef _WIN32
int OpenOutput(const Path& path, bool ownerOnly, uint64_t& oldSize) {
    // Overwrites an existing file in place and cuts it to the new size afterwards, instead of
    // fopen("wb")'s O_TRUNC: truncating an ext4 file to zero frees its blocks, and its close then
    // starts writeback (auto_da_alloc), about 0.1 ms per export onto an existing PDF. The cost: no
    // such flush, so a crash can leave old and new bytes mixed, as any in-place overwrite can.
    const int fd = ownerOnly ? ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600)
                             : ::open(path.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC, 0666);
    if (fd < 0) return -1;
    struct stat st;
    if (::fstat(fd, &st) != 0) {
        ::close(fd);
        return -1;
    }
    // Only a regular file that was longer has old bytes left past the end; pipes and devices cannot be truncated.
    oldSize = S_ISREG(st.st_mode) ? (uint64_t)st.st_size : 0;
    return fd;
}

bool CloseOutput(int fd, uint64_t oldSize, uint64_t size, bool written) {
    if (written && oldSize > size && ::ftruncate(fd, (off_t)size) != 0) written = false;
    if (::close(fd) != 0) written = false;
    return written;
}
#endif

Stamp StampOf(const Path& path) {
    Stamp stamp;
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return stamp;
    const auto time = [](FILETIME value) { return (uint64_t)value.dwHighDateTime << 32 | value.dwLowDateTime; };
    stamp.size = (uint64_t)data.nFileSizeHigh << 32 | data.nFileSizeLow;
    stamp.modified = time(data.ftLastWriteTime);
    stamp.changed = time(data.ftCreationTime);
#else
    struct stat info {};
    if (::stat(path.c_str(), &info) != 0) return stamp;
#ifdef __APPLE__
    const struct timespec modified = info.st_mtimespec, changed = info.st_ctimespec;
#else
    const struct timespec modified = info.st_mtim, changed = info.st_ctim;
#endif
    const auto time = [](const struct timespec& value) { return (uint64_t)value.tv_sec * 1000000000u + (uint64_t)value.tv_nsec; };
    stamp.size = (uint64_t)info.st_size;
    stamp.modified = time(modified);
    stamp.changed = time(changed);
    stamp.id = (uint64_t)info.st_ino ^ (uint64_t)info.st_dev << 32;
#endif
    return stamp;
}

Path PathFromUtf8(std::string_view utf8) {
#ifdef _WIN32
    if (utf8.empty() || utf8.size() > (size_t)INT_MAX) return Path();
    // UTF-16 never needs more code units than UTF-8 needs bytes.
    std::wstring wide(utf8.size(), L'\0');
    const int length = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), &wide[0], (int)wide.size());
    wide.resize(length > 0 ? (size_t)length : 0);
    return wide;
#else
    return Path(utf8);
#endif
}

std::string PathToUtf8(const Path& path) {
#ifdef _WIN32
    const std::wstring& wide = path;
    if (wide.empty() || wide.size() > (size_t)INT_MAX / 3) return std::string();
    // A UTF-16 code unit takes at most three UTF-8 bytes.
    std::string utf8(wide.size() * 3, '\0');
    const int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(), (int)wide.size(), &utf8[0], (int)utf8.size(),
        nullptr, nullptr);
    utf8.resize(length > 0 ? (size_t)length : 0);
    return utf8;
#else
    return path;
#endif
}

} // namespace RayoMd::File
