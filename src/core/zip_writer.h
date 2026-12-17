// SPDX-License-Identifier: Apache-2.0

#pragma once

// A ZIP archive written into one string, as EPUB's container takes it: entries stored or deflated
// (RayoMD's own encoder), no ZIP64, no extra fields, no comment, every entry dated 1980-01-01 00:00
// so the bytes depend only on the entries. Built at -Os.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace TinyPdf::Internal {

class ZipWriter {
public:
    static constexpr size_t kMaxEntries = 65000;   // no ZIP64: the end record counts 16 bits

    explicit ZipWriter(std::string& out);          // clears `out`

    // False, writing nothing, past kMaxEntries or once an offset or size would pass 4 GiB. Names
    // are ASCII.
    bool AddStored(std::string_view name, std::string_view data);
    // Stored instead when deflating does not make the entry smaller.
    bool AddDeflated(std::string_view name, std::string_view data);
    // The central directory and the end record.
    void Finish();
    size_t Entries() const { return entries; }

private:
    bool Add(std::string_view name, std::string_view data, bool deflate);

    std::string& out;
    std::string directory;   // the central directory's records, appended to `out` by Finish
    size_t entries = 0;
};

} // namespace TinyPdf::Internal
