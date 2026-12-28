// SPDX-License-Identifier: Apache-2.0

#include "image_source.h"

#include "access_policy.h"
#include "embeds.h"
#include "markdown_parser.h"
#include "vault.h"
#include "../common/path.h"
#include "../common/string_growth.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#include <sys/stat.h>
#endif

#ifdef RAYOMD_USE_CURL
#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif
#include <curl/curl.h>
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <climits>
#include <cstring>
#include <mutex>
#include <type_traits>

namespace TinyPdf::Internal {

// Paths of UTF-8 names and back without exceptions (file_io.h): the standard library's filesystem::u8path and
// path::u8string threw on Windows for invalid UTF-8 in a document's image path or link and for an
// unpaired surrogate in a file name, which ended the process.
using RayoMd::File::PathFromUtf8;
using RayoMd::File::PathToUtf8;

// A whole regular file of at most 64 MB, not empty.
template <class Bytes>
static bool ReadWholeFile(const RayoMd::File::Path& path, Bytes& bytes) {
    return RayoMd::File::ReadAll(path, 64u * 1024u * 1024u, bytes) && !bytes.empty();
}

#ifdef _WIN32
WinLocalImageFile::WinLocalImageFile() : handle(INVALID_HANDLE_VALUE) {}

WinLocalImageFile::~WinLocalImageFile() { Reset(); }

void WinLocalImageFile::Reset() {
    if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    handle = INVALID_HANDLE_VALUE;
    size = 0;
}

// `str` as UTF-8; empty for text with an unpaired surrogate, which has none.
static std::string WideToUtf8(std::wstring_view str) {
    if (str.empty()) return {};
    int length = WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, str.data(), (int)str.size(), nullptr, 0, nullptr, nullptr);
    if (length <= 0) return {};
    std::string utf8((size_t)length, '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, str.data(), (int)str.size(),
            &utf8[0], length, nullptr, nullptr) != length) return {};
    return utf8;
}

static bool GetFinalNtPath(HANDLE handle, std::wstring& path) {
    constexpr DWORD flags = FILE_NAME_NORMALIZED | VOLUME_NAME_NT;
    std::array<wchar_t, 512> stack{};
    DWORD length = GetFinalPathNameByHandleW(handle, stack.data(), (DWORD)stack.size(), flags);
    if (length == 0) return false;
    if (length < stack.size()) {
        path.assign(stack.data(), length);
        return true;
    }

    if (length > 32767) return false;
    std::vector<wchar_t> buffer((size_t)length + 1, L'\0');
    length = GetFinalPathNameByHandleW(handle, buffer.data(), (DWORD)buffer.size(), flags);
    if (length == 0 || length >= buffer.size()) return false;
    path.assign(buffer.data(), length);
    return true;
}

static bool ExpectedNtPathForDirectDosPath(
    const RayoMd::File::Path& absolute, std::wstring& expected) {
    // The root name, a drive "C:".
    std::wstring drive = absolute.substr(0, absolute.size() >= 2 && absolute[1] == L':' ? 2 : 0);
    if (drive.size() != 2 || drive[1] != L':' ||
        !((drive[0] >= L'A' && drive[0] <= L'Z') ||
          (drive[0] >= L'a' && drive[0] <= L'z'))) return false;

    std::vector<wchar_t> targets(4096, L'\0');
    DWORD length = QueryDosDeviceW(drive.c_str(), targets.data(), (DWORD)targets.size());
    if (length == 0 && ::GetLastError() == ERROR_INSUFFICIENT_BUFFER) {
        targets.assign(32768, L'\0');
        length = QueryDosDeviceW(drive.c_str(), targets.data(), (DWORD)targets.size());
    }
    if (length == 0) return false;

    std::wstring device(targets.data());
    if (device.compare(0, 8, L"\\Device\\") != 0) return false;
    std::wstring relative(RayoMd::File::RelativePart(absolute));
    std::replace(relative.begin(), relative.end(), L'/', L'\\');
    while (!relative.empty() && relative.front() == L'\\') relative.erase(relative.begin());

    expected = std::move(device);
    if (!relative.empty()) {
        expected.push_back(L'\\');
        expected += relative;
    }
    while (!expected.empty() && expected.back() == L'\\') expected.pop_back();
    return !expected.empty();
}

static bool TryApprovedNtRootForPolicy(
    const RayoMd::File::Path& absolute, std::wstring& approved) {
    std::wstring expected;
    if (!ExpectedNtPathForDirectDosPath(absolute, expected)) return false;

    HANDLE handle = CreateFileW(absolute.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;

    BY_HANDLE_FILE_INFORMATION info{};
    std::wstring finalPath;
    bool valid = GetFileType(handle) == FILE_TYPE_DISK &&
        GetFileInformationByHandle(handle, &info) &&
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
        GetFinalNtPath(handle, finalPath) && finalPath == expected;
    CloseHandle(handle);
    if (!valid) return false;
    approved = std::move(expected);
    return true;
}

// Opens `path`, in the approved root by name, without following a link: a file that is a
// symbolic link (or another name surrogate) is rejected, so nothing outside the root, a share
// least of all, is opened before the final-path check. One GetFileInformationByHandle gives the
// attributes, the size and the stamp; only a reparse point has its tag read.
static DirectLocalImageResult TryOpenDirectLocalImage(
    const RayoMd::File::Path& path, const std::wstring& approvedRoot,
    std::string& key, WinLocalImageFile& file) {
    HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    BY_HANDLE_FILE_INFORMATION info{};
    if (handle != INVALID_HANDLE_VALUE) {
        if (!GetFileInformationByHandle(handle, &info)) {
            CloseHandle(handle);
            return DirectLocalImageResult::Rejected;
        }
        if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            FILE_ATTRIBUTE_TAG_INFO tag{};
            const bool tagged = GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &tag, sizeof(tag)) != 0;
            CloseHandle(handle);
            if (!tagged || IsReparseTagNameSurrogate(tag.ReparseTag)) return DirectLocalImageResult::Rejected;
            // A placeholder of a cloud file and the like: its data comes through a normal open.
            handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (handle != INVALID_HANDLE_VALUE && !GetFileInformationByHandle(handle, &info)) {
                CloseHandle(handle);
                return DirectLocalImageResult::Rejected;
            }
        }
    }
    if (handle == INVALID_HANDLE_VALUE) {
        DWORD error = ::GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND
            ? DirectLocalImageResult::Rejected
            : DirectLocalImageResult::NotApplicable;
    }

    if (GetFileType(handle) != FILE_TYPE_DISK) {
        CloseHandle(handle);
        return DirectLocalImageResult::Rejected;
    }

    std::wstring finalPath;
    if (!GetFinalNtPath(handle, finalPath)) {
        CloseHandle(handle);
        return DirectLocalImageResult::Rejected;
    }
    if (finalPath.size() <= approvedRoot.size() ||
        finalPath.compare(0, approvedRoot.size(), approvedRoot) != 0 ||
        finalPath[approvedRoot.size()] != L'\\') {
        CloseHandle(handle);
        return DirectLocalImageResult::Rejected;
    }

    const uint64_t size = (uint64_t)info.nFileSizeHigh << 32 | info.nFileSizeLow;
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0 || size == 0 || size > (uint64_t)kMaxImageBytes) {
        CloseHandle(handle);
        return DirectLocalImageResult::Rejected;
    }

    std::string finalUtf8 = WideToUtf8(finalPath);
    if (finalUtf8.empty()) {
        CloseHandle(handle);
        return DirectLocalImageResult::Rejected;
    }
    key = "file-nt:" + finalUtf8;
    file.Reset();
    file.handle = handle;
    file.size = (size_t)size;
    file.stamp.size = size;
    file.stamp.modified = (uint64_t)info.ftLastWriteTime.dwHighDateTime << 32 | info.ftLastWriteTime.dwLowDateTime;
    file.stamp.changed = (uint64_t)info.ftCreationTime.dwHighDateTime << 32 | info.ftCreationTime.dwLowDateTime;
    return DirectLocalImageResult::Opened;
}

template <class Bytes>
static bool ReadHandleInto(WinLocalImageFile& file, Bytes& bytes) {
    if (file.handle == INVALID_HANDLE_VALUE || file.size == 0 || file.size > kMaxImageBytes) return false;
    if constexpr (std::is_same_v<Bytes, std::string>) ResizeForOverwrite(bytes, file.size);   // the read fills it
    else bytes.resize(file.size);
    size_t offset = 0;
    while (offset < bytes.size()) {
        DWORD chunk = (DWORD)std::min<size_t>(bytes.size() - offset, 1024 * 1024);
        DWORD read = 0;
        if (!ReadFile(file.handle, &bytes[offset], chunk, &read, nullptr) || read == 0) return false;
        offset += read;
    }
    return true;
}

bool ReadLocalImageHandle(WinLocalImageFile& file, std::vector<uint8_t>& bytes) {
    return ReadHandleInto(file, bytes);
}
#endif

static bool HasUriScheme(std::string_view src) {
    if (src.empty() || !std::isalpha((unsigned char)src[0])) return false;
    for (size_t i = 1; i < src.size(); i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == ':') return true;
        if (c == '/' || c == '\\' || c == '?' || c == '#') return false;
        if (!std::isalnum(c) && c != '+' && c != '-' && c != '.') return false;
    }
    return false;
}

static bool HasUnsafeWindowsPathPrefix(std::string_view src) {
    if (src.size() >= 1 && (src[0] == '/' || src[0] == '\\')) return true;
    if (src.size() >= 2 && std::isalpha((unsigned char)src[0]) && src[1] == ':') return true;
    return false;
}

static bool IsUnsafeLocalImageSource(std::string_view src) {
    if (src.empty() || src.find('\0') != std::string_view::npos) return true;
    if (HasUnsafeWindowsPathPrefix(src) || HasUriScheme(src)) return true;
    return RayoMd::File::IsAbsolute(src);
}

// the standard library's filesystem::canonical as libstdc++ makes it: on POSIX realpath(3) of the absolute path; on
// Windows, where it resolves no link, the path made normal and absolute (GetFullPathNameW), which
// must be there, then its root and each of its names joined again by '\', each found there
// (_wstat64, as libstdc++'s status and symlink_status call it). False when it names nothing.
bool TryCanonicalForPolicy(const RayoMd::File::Path& path, RayoMd::File::Path& normalized) {
    RayoMd::File::Path absolute;
#ifdef _WIN32
    RayoMd::File::Path normal = path;
    RayoMd::File::Normalize(normal);
    struct __stat64 info;
    if (!RayoMd::File::Absolute(normal, absolute)) return false;
    const size_t root = RayoMd::File::RootLength(RayoMd::File::PathView(absolute));
    // As libstdc++'s status: a path ending in a separator is stat'ed without it (_wstat64 fails
    // on one; GCC PR 88881).
    size_t last = absolute.size();
    while (last > root && (absolute[last - 1] == L'\\' || absolute[last - 1] == L'/')) last--;
    if (_wstat64(absolute.substr(0, last).c_str(), &info) != 0) return false;
    normalized.assign(absolute, 0, root);
    for (size_t at = root; at < absolute.size();) {
        size_t end = at;
        while (end < absolute.size() && absolute[end] != L'\\' && absolute[end] != L'/') end++;
        if (end > at) {
            if (normalized.size() > root) normalized += L'\\';
            normalized.append(absolute, at, end - at);
            if (_wstat64(normalized.c_str(), &info) != 0) return false;
        }
        at = end + 1;
    }
    return normalized.size() > root || _wstat64(normalized.c_str(), &info) == 0;
#else
    if (!RayoMd::File::Absolute(path, absolute)) return false;
    normalized = RayoMd::File::Resolved(absolute);
    return !normalized.empty();
#endif
}

// The components of a path as the standard library's filesystem::path's iterator gives them: its root name, its root
// directory, each name, and an empty name after a separator that ends it.
struct PolicyPathParts {
    RayoMd::File::PathView path;
    size_t rootLength;
    size_t at = 0;
    bool afterName = false;

    explicit PolicyPathParts(RayoMd::File::PathView text) : path(text), rootLength(RayoMd::File::RootLength(text)) {}
    static bool IsSeparator(RayoMd::File::PathChar c) {
#ifdef _WIN32
        return c == L'/' || c == L'\\';
#else
        return c == '/';
#endif
    }
    bool Next(RayoMd::File::PathView& part) {
        if (at < rootLength) {
            const size_t nameEnd = IsSeparator(path[rootLength - 1]) ? rootLength - 1 : rootLength;
            const size_t start = at;
            at = at < nameEnd ? nameEnd : rootLength;
            part = path.substr(start, at - start);
            return true;
        }
        part = RayoMd::File::PathView();
        if (at > path.size()) return false;
        size_t start = at;
        while (start < path.size() && IsSeparator(path[start])) start++;
        if (start == path.size()) {
            const bool trailing = afterName && start > at;
            at = path.size() + 1;
            return trailing;
        }
        at = start;
        while (at < path.size() && !IsSeparator(path[at])) at++;
        part = path.substr(start, at - start);
        afterName = true;
        return true;
    }
};

// Whether two components of paths are the same name: on Windows their UTF-16 as it is, with ASCII
// letters folded unless `exact`. Never converted to UTF-8, which threw on an unpaired surrogate and
// would make two different such names one.
static bool PathPartEqualForPolicy(RayoMd::File::PathView a, RayoMd::File::PathView b, [[maybe_unused]] bool exact) {
#ifdef _WIN32
    if (exact || a.size() != b.size()) return a == b;
    const auto fold = [](wchar_t c) { return c >= L'A' && c <= L'Z' ? (wchar_t)(c - L'A' + L'a') : c; };
    for (size_t at = 0; at < a.size(); at++) {
        if (fold(a[at]) != fold(b[at])) return false;
    }
    return true;
#else
    return a == b;
#endif
}

struct DirectRootCacheEntry {
    RayoMd::File::Path root;
    std::wstring approvedNtRoot;
};

struct DirectRootCache {
    std::mutex mutex;
    std::array<DirectRootCacheEntry, 4> entries;
    size_t next = 0;
};

static DirectRootCache& RootCache() {
    static DirectRootCache cache;
    return cache;
}

static bool TryCanonicalRootForPolicy(
    const RayoMd::File::Path& path, RayoMd::File::Path& normalized,
    bool& direct, std::wstring& approvedNtRoot) {
    direct = false;
    approvedNtRoot.clear();
    RayoMd::File::Path absolute;
    if (!RayoMd::File::Absolute(path, absolute)) return false;
    RayoMd::File::Normalize(absolute);

    DirectRootCache& cache = RootCache();
    {
        std::lock_guard<std::mutex> lock(cache.mutex);
        for (const DirectRootCacheEntry& entry : cache.entries) {
            if (!entry.root.empty() && entry.root == absolute) {
                normalized = absolute;
                direct = true;
                approvedNtRoot = entry.approvedNtRoot;
                return true;
            }
        }
    }

    RayoMd::File::Path canonical;
    if (!TryCanonicalForPolicy(absolute, canonical)) return false;
    std::wstring approved;
    if (canonical == absolute) {
#ifdef _WIN32
        TryApprovedNtRootForPolicy(absolute, approved);
#endif
        std::lock_guard<std::mutex> lock(cache.mutex);
        for (const DirectRootCacheEntry& entry : cache.entries) {
            if (!entry.root.empty() && entry.root == absolute) {
                normalized = absolute;
                direct = true;
                approvedNtRoot = entry.approvedNtRoot;
                return true;
            }
        }
        DirectRootCacheEntry& entry = cache.entries[cache.next++ % cache.entries.size()];
        entry.root = absolute;
        entry.approvedNtRoot = approved;
    }
    normalized = std::move(canonical);
    direct = normalized == absolute;
    if (direct) approvedNtRoot = std::move(approved);
    return true;
}

static bool IsPathContainedInRoot(const RayoMd::File::Path& child, const RayoMd::File::Path& root, bool exact) {
    RayoMd::File::Path childNorm = child;
    RayoMd::File::Normalize(childNorm);
    RayoMd::File::Path rootNorm = root;
    RayoMd::File::Normalize(rootNorm);
    PolicyPathParts childParts(childNorm);
    PolicyPathParts rootParts(rootNorm);
    RayoMd::File::PathView a;
    RayoMd::File::PathView b;
    while (rootParts.Next(b)) {
        if (!childParts.Next(a) || !PathPartEqualForPolicy(a, b, exact)) return false;
    }
    return true;
}

// `base` / `path`, as the standard library's filesystem::path's operator/ joins them.
static RayoMd::File::Path Joined(const RayoMd::File::Path& base, const RayoMd::File::Path& path) {
    RayoMd::File::Path joined = base;
    RayoMd::File::AppendPath(joined, path);
    return joined;
}

void LocalImagePolicy::SetChapter(const std::string& pathUtf8) {
    chapterBase = PathFromUtf8(RayoMd::File::ParentOf(pathUtf8));
    if (chapterBase.empty()) chapterBase = RayoMd::File::PathOfAscii(".");
    chapterRootReady = false;
}

#ifdef _WIN32
DirectLocalImageResult LocalImagePolicy::TryOpenDirect(
    const std::string& src, std::string& key, WinLocalImageFile& file, uint32_t base) {
    if (src.empty() || IsHttpUrl(src)) return DirectLocalImageResult::Rejected;
    if (allowUnsafe) return DirectLocalImageResult::NotApplicable;
    if (!hasSourcePath || IsUnsafeLocalImageSource(src)) return DirectLocalImageResult::Rejected;
    if (!chapterBase.empty() || base != 0 || (vaultRoot != nullptr && !vaultRoot->empty())) {
        return DirectLocalImageResult::NotApplicable;
    }

    const RayoMd::File::Path& root = SafeRoot();
    if (!safeRootValid) return DirectLocalImageResult::Rejected;
    if (!safeRootDirect || safeRootNt.empty()) return DirectLocalImageResult::NotApplicable;

    RayoMd::File::Path path = Joined(root, PathFromUtf8(src));
    RayoMd::File::Normalize(path);
    // In the root by name before anything is opened ("..", wildcards), and through no link.
    if (path == root || !IsPathContainedInRoot(path, root, false) ||
        path.find_first_of(L"*?") != std::wstring::npos || Internal::DirectPathHasLink(root, path)) {
        return DirectLocalImageResult::Rejected;
    }
    return TryOpenDirectLocalImage(path, safeRootNt, key, file);
}
#endif

bool LocalImagePolicy::Resolve(const std::string& src, std::string& key, std::string& pathUtf8, uint32_t embedBase,
    RayoMd::File::Stamp& stamp) {
    if (src.empty() || IsHttpUrl(src)) return false;
    if (embedBase != 0) return ResolveEmbedded(src, key, pathUtf8, embedBase, stamp);
    if (allowUnsafe) return ResolveUnsafe(src, key, pathUtf8, stamp);
    if (!hasSourcePath || IsUnsafeLocalImageSource(src)) return false;

    const RayoMd::File::Path& root = SafeRoot();
    if (!safeRootValid) return false;
    const RayoMd::File::Path* base = &root;
    if (!chapterBase.empty()) {
        if (!chapterRootReady) {
            chapterRootValid = TryCanonicalForPolicy(chapterBase, chapterRoot);
            chapterRootReady = true;
        }
        if (!chapterRootValid) return false;
        base = &chapterRoot;
    }
    const RayoMd::File::Path joined = Joined(*base, PathFromUtf8(src));
#ifndef _WIN32
    // A file found in this root before, while it is the file found then: one stat, where
    // resolving it takes one a component of its path (Internal::KeptImagePath).
    pathUtf8 = Internal::KeptImagePath(joined, root, stamp);
    if (!pathUtf8.empty()) {
        key = "file:" + pathUtf8;
        return true;
    }
#endif
    RayoMd::File::Path normalized;
    if (!TryCanonicalForPolicy(joined, normalized) || !IsPathContainedInRoot(normalized, root, safeRootDirect)) return false;

    pathUtf8 = PathToUtf8(normalized);
    key = "file:" + pathUtf8;
    stamp = RayoMd::File::StampOf(normalized);
#ifndef _WIN32
    Internal::KeepImagePath(joined, root, pathUtf8, stamp);
#endif
    return true;
}

// The source's directory, and the one images must lie in: "." for a source path without one;
// with a vault (Obsidian's dialect, PdfOptions::vaultRoot), the vault, the images resolving
// from the source's directory as a book's from its file's.
void LocalImagePolicy::PrepareBases() {
    if (basesReady) return;
    basesReady = true;
    if (!hasSourcePath) return;
    sourceBase = PathFromUtf8(sourcePath);
    if (!RayoMd::File::FileNameOf(RayoMd::File::PathView(sourceBase)).empty()) {
        sourceBase.resize(RayoMd::File::ParentOf(RayoMd::File::PathView(sourceBase)).size());
    }
    safeBase = sourceBase;
    if (safeBase.empty()) safeBase = RayoMd::File::PathOfAscii(".");
    if (vaultRoot != nullptr && !vaultRoot->empty()) {
        if (chapterBase.empty()) chapterBase = safeBase;
        safeBase = PathFromUtf8(*vaultRoot);
    }
}

// An image of a note the document embeds: from that note's folder, inside the root.
bool LocalImagePolicy::ResolveEmbedded(const std::string& src, std::string& key, std::string& pathUtf8, uint32_t base,
    RayoMd::File::Stamp& stamp) {
    const std::string* folder = Internal::EmbedFolder(base);
    if (folder == nullptr || !hasSourcePath || (!allowUnsafe && IsUnsafeLocalImageSource(src))) return false;
    RayoMd::File::Path normalized;
    if (!TryCanonicalForPolicy(Joined(PathFromUtf8(*folder), PathFromUtf8(src)), normalized)) return false;
    if (!allowUnsafe) {
        const RayoMd::File::Path& root = SafeRoot();
        if (!safeRootValid || !IsPathContainedInRoot(normalized, root, safeRootDirect)) return false;
    }
    pathUtf8 = PathToUtf8(normalized);
    key = "file:" + pathUtf8;
    stamp = RayoMd::File::StampOf(normalized);
    return true;
}

const RayoMd::File::Path& LocalImagePolicy::SafeRoot() {
    if (!safeRootReady) {
        PrepareBases();
        safeRootValid = TryCanonicalRootForPolicy(
            safeBase, safeRoot, safeRootDirect, safeRootNt);
        safeRootReady = true;
    }
    return safeRoot;
}

bool LocalImagePolicy::ResolveUnsafe(const std::string& src, std::string& key, std::string& pathUtf8,
    RayoMd::File::Stamp& stamp) {
    RayoMd::File::Path path = PathFromUtf8(src);
    if (!RayoMd::File::IsAbsolute(RayoMd::File::PathView(path)) && hasSourcePath) {
        PrepareBases();
        path = Joined(chapterBase.empty() ? sourceBase : chapterBase, path);
    }

    RayoMd::File::Path normalized;
    if (!TryCanonicalForPolicy(path, normalized)) return false;
    pathUtf8 = PathToUtf8(normalized);
    key = "file:" + pathUtf8;
    stamp = RayoMd::File::StampOf(normalized);
    return true;
}

// The image file at `pathUtf8`, a canonical path. `contained`: the policy found it inside its root
// (LocalImagePolicy::Resolve), which holds only while no directory on the way has been swapped for
// a link since; RayoMd::File::ReadCanonical refuses a file the opened descriptor finds elsewhere
// (on Windows TryOpenDirect checks the handle's final path).
template <class Bytes>
static bool ReadLocalImageInto(const std::string& pathUtf8, Bytes& bytes, bool contained) {
#ifdef _WIN32
    (void)contained;
    return ReadWholeFile(PathFromUtf8(pathUtf8), bytes);
#else
    if (!contained) return ReadWholeFile(pathUtf8, bytes);
    return RayoMd::File::ReadCanonical(pathUtf8, 64u * 1024u * 1024u, bytes) && !bytes.empty();
#endif
}

bool ReadLocalImageFile(const std::string& pathUtf8, std::vector<uint8_t>& bytes, bool contained) {
    return ReadLocalImageInto(pathUtf8, bytes, contained);
}

// PdfOptions::cancel of the fetch running on this thread (FetchUrlBytes), which the transfer's
// loops and callbacks ask: a cancelled build stops waiting for a server. Relaxed: no data travels
// with the flag.
static thread_local const std::atomic<bool>* t_cancel = nullptr;

[[maybe_unused]] static bool BuildCancelled() {
    const std::atomic<bool>* const cancel = t_cancel;
    return cancel != nullptr && cancel->load(std::memory_order_relaxed);
}

#if defined(_WIN32) || defined(RAYOMD_USE_CURL)
static bool IsUnsafeSocketAddress(const sockaddr* address) {
    if (!address) return true;
    if (address->sa_family == AF_INET) {
        const sockaddr_in* ipv4 = reinterpret_cast<const sockaddr_in*>(address);
        return Internal::IsUnsafeIpv4Address(ntohl(ipv4->sin_addr.s_addr));
    }
    if (address->sa_family == AF_INET6) {
        const sockaddr_in6* ipv6 = reinterpret_cast<const sockaddr_in6*>(address);
        return Internal::IsUnsafeIpv6Address(reinterpret_cast<const unsigned char*>(&ipv6->sin6_addr));
    }
    return true;
}

// The milliseconds left until `deadline`, 0 once it has passed.
static int RemainingMs(std::chrono::steady_clock::time_point deadline) {
    const long long left =
        std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
    return left <= 0 ? 0 : (int)std::min<long long>(left, INT_MAX);
}
#endif

#ifdef _WIN32
static bool EnsureWinsockReady() {
    static bool ready = []() {
        WSADATA data = {};
        return WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();
    return ready;
}

static bool IsFetchHostAllowed(const std::wstring& host) {
    if (host.empty() || !EnsureWinsockReady()) return false;

    ADDRINFOW hints = {};
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    ADDRINFOW* result = nullptr;
    int rc = GetAddrInfoW(host.c_str(), nullptr, &hints, &result);
    if (rc != 0 || !result) return false;

    bool sawAddress = false;
    bool allowed = true;
    for (ADDRINFOW* current = result; current; current = current->ai_next) {
        sawAddress = true;
        if (IsUnsafeSocketAddress(current->ai_addr)) {
            allowed = false;
            break;
        }
    }
    FreeAddrInfoW(result);
    return sawAddress && allowed;
}

static std::wstring ResolveRedirectUrl(const std::wstring& currentUrl, const std::wstring& location) {
    if (location.empty()) return L"";
    if (location.rfind(L"http://", 0) == 0 || location.rfind(L"https://", 0) == 0) return location;

    URL_COMPONENTSW parts = {};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = (DWORD)-1;
    parts.dwHostNameLength = (DWORD)-1;
    parts.dwUrlPathLength = (DWORD)-1;
    if (!WinHttpCrackUrl(currentUrl.c_str(), (DWORD)currentUrl.size(), 0, &parts)) return L"";

    std::wstring base;
    base.assign(parts.lpszScheme, parts.dwSchemeLength);
    base += L"://";
    base.append(parts.lpszHostName, parts.dwHostNameLength);
    if ((parts.nScheme == INTERNET_SCHEME_HTTP && parts.nPort != 80) ||
        (parts.nScheme == INTERNET_SCHEME_HTTPS && parts.nPort != 443)) {
        base += L":";
        // Digits by hand: swprintf links MinGW's printf (its pformat and gdtoa, 15 KB).
        wchar_t digits[5];
        size_t count = 0;
        for (unsigned value = parts.nPort; value != 0 || count == 0; value /= 10) {
            digits[count++] = static_cast<wchar_t>(L'0' + value % 10);
        }
        while (count != 0) base += digits[--count];
    }

    if (location[0] == L'/') return base + location;

    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    size_t slash = path.find_last_of(L'/');
    if (slash == std::wstring::npos) path = L"/";
    else path.resize(slash + 1);
    return base + path + location;
}

// Whether the server the request reached, after WinHttpReceiveResponse, is one URL images may
// reach: WinHttpConnect resolved the host again, after IsFetchHostAllowed (DNS rebinding).
static bool IsConnectedPeerAllowed(HINTERNET request) {
    WINHTTP_CONNECTION_INFO info{};
    info.cbSize = sizeof(info);
    DWORD size = sizeof(info);
    return WinHttpQueryOption(request, WINHTTP_OPTION_CONNECTION_INFO, &info, &size) &&
        !IsUnsafeSocketAddress(reinterpret_cast<const sockaddr*>(&info.RemoteAddress));
}

// One request a hop, up to 5 redirects, each checked again; no cookies, never the user's
// credentials; the first error or status other than 2xx and 3xx ends the fetch, and so does
// `deadline`, which bounds every wait.
static bool FetchUrlBytesPlatform(const std::string& url, std::chrono::steady_clock::time_point deadline,
    std::vector<uint8_t>& bytes) {
    std::wstring currentUrl = RayoMd::File::PathFromUtf8(url);
    if (currentUrl.empty()) return false;

    HINTERNET session = WinHttpOpen(L"RayoMD/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return false;

    bool ok = false;
    for (int redirect = 0; redirect < 6 && !BuildCancelled(); redirect++) {
        URL_COMPONENTSW parts = {};
        parts.dwStructSize = sizeof(parts);
        parts.dwSchemeLength = (DWORD)-1;
        parts.dwHostNameLength = (DWORD)-1;
        parts.dwUrlPathLength = (DWORD)-1;
        parts.dwExtraInfoLength = (DWORD)-1;
        if (!WinHttpCrackUrl(currentUrl.c_str(), (DWORD)currentUrl.size(), 0, &parts)) break;
        if (parts.nScheme != INTERNET_SCHEME_HTTP && parts.nScheme != INTERNET_SCHEME_HTTPS) break;

        std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
        std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
        if (parts.dwExtraInfoLength > 0) path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
        if (path.empty()) path = L"/";
        if (!IsFetchHostAllowed(host)) break;
        const int left = RemainingMs(deadline);
        if (left == 0) break;

        HINTERNET connect = WinHttpConnect(session, host.c_str(), parts.nPort, 0);
        if (!connect) break;

        DWORD flags = parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
        HINTERNET request = WinHttpOpenRequest(connect, L"GET", path.c_str(), nullptr,
            WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
        if (!request) {
            WinHttpCloseHandle(connect);
            break;
        }

        WinHttpSetTimeouts(request, std::min(left, 5000), std::min(left, 5000), std::min(left, 8000),
            std::min(left, 15000));
        DWORD disableRedirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &disableRedirects, sizeof(disableRedirects));
        DWORD disableCookies = WINHTTP_DISABLE_COOKIES;
        WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &disableCookies, sizeof(disableCookies));
        DWORD autologon = WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH;
        WinHttpSetOption(request, WINHTTP_OPTION_AUTOLOGON_POLICY, &autologon, sizeof(autologon));

        bool gotResponse = WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
            WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(request, nullptr) &&
            IsConnectedPeerAllowed(request);

        DWORD status = 0;
        DWORD statusSize = sizeof(status);
        if (gotResponse) {
            WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
        }

        bool follow = false;
        if (status >= 200 && status < 300) {
            bytes.clear();
            while (RemainingMs(deadline) > 0) {
                DWORD available = 0;
                if (BuildCancelled() || !WinHttpQueryDataAvailable(request, &available)) break;
                if (available == 0) {
                    ok = !bytes.empty();
                    break;
                }
                if (bytes.size() + available > kMaxImageBytes) break;
                size_t old = bytes.size();
                bytes.resize(old + available);
                DWORD read = 0;
                if (!WinHttpReadData(request, bytes.data() + old, available, &read) || read == 0) break;
                bytes.resize(old + read);
            }
        } else if (status >= 300 && status < 400) {
            DWORD locationSize = 0;
            WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX,
                nullptr, &locationSize, WINHTTP_NO_HEADER_INDEX);
            std::wstring location(locationSize / sizeof(wchar_t), L'\0');
            if (locationSize > 0 && WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION,
                WINHTTP_HEADER_NAME_BY_INDEX, &location[0], &locationSize, WINHTTP_NO_HEADER_INDEX)) {
                location.resize(wcslen(location.c_str()));
                std::wstring next = ResolveRedirectUrl(currentUrl, location);
                follow = !next.empty() && next != currentUrl;
                if (follow) currentUrl = std::move(next);
            }
        }

        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connect);
        if (!follow) break;
    }

    WinHttpCloseHandle(session);
    return ok;
}
#elif defined(RAYOMD_USE_CURL)
struct CurlImageBuffer {
    std::vector<uint8_t>* bytes = nullptr;
    bool tooLarge = false;
};

static size_t CurlWriteImageBytes(char* ptr, size_t size, size_t nmemb, void* userdata) {
    size_t count = size * nmemb;
    CurlImageBuffer* buffer = static_cast<CurlImageBuffer*>(userdata);
    if (!buffer || !buffer->bytes || BuildCancelled()) return 0;
    if (buffer->bytes->size() + count > kMaxImageBytes) {
        buffer->tooLarge = true;
        return 0;
    }
    buffer->bytes->insert(buffer->bytes->end(), ptr, ptr + count);
    return count;
}

// Called by curl while it waits and transfers, on the build's thread: non-zero ends the transfer of
// a cancelled build (PdfOptions::cancel).
static int CurlProgressCancel(void*, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    return BuildCancelled() ? 1 : 0;
}

static curl_socket_t CurlOpenSocketChecked(void*, curlsocktype purpose, struct curl_sockaddr* address) {
    if (!address) return CURL_SOCKET_BAD;
    if (purpose == CURLSOCKTYPE_IPCXN && IsUnsafeSocketAddress(&address->addr)) {
        return CURL_SOCKET_BAD;
    }
    return socket(address->family, address->socktype, address->protocol);
}

static bool FetchUrlBytesPlatform(const std::string& url, std::chrono::steady_clock::time_point deadline,
    std::vector<uint8_t>& bytes) {
    const int left = RemainingMs(deadline);
    if (left == 0) return false;
    static bool curlReady = []() { return curl_global_init(CURL_GLOBAL_DEFAULT) == 0; }();
    if (!curlReady) return false;

    CURL* curl = curl_easy_init();
    if (!curl) return false;

    bytes.clear();
    CurlImageBuffer buffer{ &bytes, false };
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
#else
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, (long)(CURLPROTO_HTTP | CURLPROTO_HTTPS));
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS, (long)(CURLPROTO_HTTP | CURLPROTO_HTTPS));
#endif
    curl_easy_setopt(curl, CURLOPT_PROXY, "");
    curl_easy_setopt(curl, CURLOPT_OPENSOCKETFUNCTION, CurlOpenSocketChecked);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, (long)std::min(left, 5000));
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, (long)left);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "RayoMD/1.0");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, CurlWriteImageBytes);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &buffer);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, CurlProgressCancel);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);

    CURLcode result = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);
    return result == CURLE_OK && !buffer.tooLarge && status >= 200 && status < 300 && !bytes.empty();
}
#else
static bool FetchUrlBytesPlatform(const std::string&, std::chrono::steady_clock::time_point, std::vector<uint8_t>&) {
    return false;
}
#endif

// The time a build's URL images may take: each at most kUrlFetchTime, redirects included, and
// all of them together kBuildUrlFetchTime from the first; after that, later URL images of the
// build show their alt text without a request.
constexpr std::chrono::milliseconds kUrlFetchTime{20000};
constexpr std::chrono::milliseconds kBuildUrlFetchTime{60000};

bool FetchUrlBytes(const std::string& src, const PdfOptions& options, UrlFetchBudget& budget,
    std::vector<uint8_t>& bytes) {
    if (!options.enableUrlImages || !IsHttpUrl(src)) return false;
    const auto now = std::chrono::steady_clock::now();
    if (!budget.started) {
        budget.started = true;
        budget.end = now + kBuildUrlFetchTime;
    }
    if (now >= budget.end) return false;
    // Read by the platform's loops and curl's callbacks: no options reach them.
    const std::atomic<bool>* const saved = t_cancel;
    t_cancel = options.cancel;
    const bool fetched = FetchUrlBytesPlatform(src, std::min(budget.end, now + kUrlFetchTime), bytes);
    t_cancel = saved;
    return fetched;
}

bool ResolveImageSource(LocalImagePolicy& policy, const PdfOptions& options, const std::string& src, uint32_t embedBase,
    ResolvedImage& image) {
    image.key.clear();
    image.pathUtf8.clear();
    image.url = IsHttpUrl(src);
    if (image.url) {
        if (!options.enableUrlImages) return false;
        image.key = "url:" + src;
        return true;
    }
#ifdef _WIN32
    const DirectLocalImageResult direct = policy.TryOpenDirect(src, image.key, image.direct, embedBase);
    if (direct == DirectLocalImageResult::Rejected) return false;
    image.opened = direct == DirectLocalImageResult::Opened;
    if (image.opened) return true;
#endif
    RayoMd::File::Stamp stamp;
    return policy.Resolve(src, image.key, image.pathUtf8, embedBase, stamp);
}

bool ReadResolvedImage(ResolvedImage& image, const PdfOptions& options, UrlFetchBudget& budget, const std::string& src,
    std::string& bytes) {
    bytes.clear();
    if (image.url) {
        std::vector<uint8_t> fetched;
        if (!FetchUrlBytes(src, options, budget, fetched) || fetched.size() > kMaxImageBytes) return false;
        bytes.assign(reinterpret_cast<const char*>(fetched.data()), fetched.size());
        return true;
    }
#ifdef _WIN32
    if (image.opened) return ReadHandleInto(image.direct, bytes) && bytes.size() <= kMaxImageBytes;
#endif
    return ReadLocalImageInto(image.pathUtf8, bytes, !options.allowUnsafeLocalImages) && bytes.size() <= kMaxImageBytes;
}

bool ReadImageHead([[maybe_unused]] const ResolvedImage& image, [[maybe_unused]] const PdfOptions& options,
    [[maybe_unused]] size_t most, [[maybe_unused]] std::string& head, [[maybe_unused]] RayoMd::File::KeptFile& file) {
#ifdef _WIN32
    return false;
#else
    if (image.url) return false;
    file.path = image.pathUtf8;
    return RayoMd::File::ReadHead(file.path, !options.allowUnsafeLocalImages, most, head, file.identity) &&
        file.identity.size >= kKeptImageBytes && file.identity.size <= kMaxImageBytes;
#endif
}

void PlacePicture(const ImageSource& source, double roomW, double roomH, bool covers, double& w, double& h) {
    const double wantW = source.widthPercent ? source.widthHint * roomW : source.widthHint;
    const double wantH = source.heightHint;
    if (wantW > 0.0 && wantH > 0.0) {
        w = wantW;
        h = wantH;
    } else if (wantW > 0.0) {
        h *= wantW / w;
        w = wantW;
    } else if (wantH > 0.0) {
        w *= wantH / h;
        h = wantH;
    }
    const double across = roomW / w, down = roomH / h;
    const double scale = std::min(1.0, covers ? std::max(across, down) : std::min(across, down));
    w *= scale;
    h *= scale;
}

} // namespace TinyPdf::Internal
