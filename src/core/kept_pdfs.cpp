// SPDX-License-Identifier: Apache-2.0

#include "kept_pdfs.h"

#include <algorithm>
#include <atomic>
#include <mutex>
#include <unordered_map>

namespace TinyPdf::Internal {

namespace {

constexpr size_t kLeastFileBytes = size_t(64) << 10;
constexpr size_t kMostBytes = size_t(64) << 20;

// What a file takes of kMostBytes: a small one, from a URL, as much as the smallest of the others.
size_t CostOf(const PdfBytes& bytes) { return std::max(bytes->size(), kLeastFileBytes); }

struct Cache {
    struct Entry {
        RayoMd::File::Stamp stamp;
        PdfBytes bytes;
        uint64_t used = 0;
    };
    std::mutex mutex;
    std::unordered_map<std::string, Entry> files;    // at most 1,024, by the two sizes above
    size_t bytes = 0;
    uint64_t uses = 0;

    void Drop(std::unordered_map<std::string, Entry>::iterator entry) {
        bytes -= CostOf(entry->second.bytes);
        files.erase(entry);
    }
};

// Never destroyed, as vault.cpp's TheKept.
Cache& TheCache() {
    static Cache* const cache = new Cache;
    return *cache;
}

std::atomic<bool> g_any{ false };

} // namespace

bool HasKeptPdfs() { return g_any.load(std::memory_order_relaxed); }

PdfBytes KeptPdf(const std::string& key, const RayoMd::File::Stamp& stamp) {
    if (!HasKeptPdfs()) return nullptr;
    Cache& cache = TheCache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    const auto found = cache.files.find(key);
    if (found == cache.files.end()) return nullptr;
    if (found->second.stamp != stamp) {
        cache.Drop(found);
        return nullptr;
    }
    found->second.used = ++cache.uses;
    return found->second.bytes;
}

void KeepPdf(const std::string& key, const RayoMd::File::Stamp& stamp, const PdfBytes& bytes) {
    const bool fromUrl = stamp == RayoMd::File::Stamp();
    const size_t cost = CostOf(bytes);
    if ((bytes->size() < kLeastFileBytes && !fromUrl) || cost > kMostBytes) return;
    Cache& cache = TheCache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    const auto known = cache.files.find(key);
    if (known != cache.files.end()) cache.Drop(known);
    while (cache.bytes + cost > kMostBytes) {
        auto oldest = cache.files.begin();
        for (auto entry = cache.files.begin(); entry != cache.files.end(); ++entry) {
            if (entry->second.used < oldest->second.used) oldest = entry;
        }
        cache.Drop(oldest);
    }
    cache.files.emplace(key, Cache::Entry{ stamp, bytes, ++cache.uses });
    cache.bytes += cost;
    g_any.store(true, std::memory_order_relaxed);
}

} // namespace TinyPdf::Internal
