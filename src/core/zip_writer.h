// SPDX-License-Identifier: Apache-2.0

#pragma once

// A ZIP archive written into one string, as EPUB's container takes it: entries stored or deflated
// (RayoMD's own encoder), no ZIP64, no extra fields, no comment, every entry dated 1980-01-01 00:00
// so the bytes depend only on the entries. Built at -Os.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace RayoMd::Flate {
struct PartScratch;
}

namespace TinyPdf::Internal {

// An entry's bytes after its local header, with its CRC and sizes: what AddDeflated would write
// of some data, made once (ZipWriter::Pack) to be added as often as that data comes.
struct ZipPacked {
    std::string bytes;
    uint32_t crc = 0;
    uint32_t size = 0;     // of the data
    uint16_t method = 0;   // 0 stored, 8 deflated
};

class ZipWriter {
public:
    static constexpr size_t kMaxEntries = 65000;   // no ZIP64: the end record counts 16 bits
    static constexpr size_t kEndBytes = 22;        // the end record

    // Clears `out`. `cancel`: the build's flag, asked while a large entry is deflated.
    explicit ZipWriter(std::string& out, const std::atomic<bool>* cancel = nullptr);

    // False, writing nothing, past kMaxEntries, once an offset or size would pass 4 GiB, and for an
    // entry whose deflating the flag ended. Names are ASCII.
    bool AddStored(std::string_view name, std::string_view data);
    // Stored instead when deflating does not make the entry smaller.
    bool AddDeflated(std::string_view name, std::string_view data);
    // The same bytes as AddDeflated(name, data) for the data `packed` was made of.
    bool AddPacked(std::string_view name, const ZipPacked& packed) {
        return AddPacked(name, packed.bytes, packed.method, packed.crc, packed.size);
    }
    // An entry of `size` bytes with this CRC, `bytes` by `method` (0 stored, 8 deflated).
    bool AddPacked(std::string_view name, std::string_view bytes, uint16_t method, uint32_t crc, uint32_t size);
    // An entry of `data` whose first `head` bytes, of CRC `headCrc`, `packed` holds deflated: blocks none of
    // which is the last, whole bytes. The rest is deflated after them.
    bool AddContinued(std::string_view name, std::string_view packed, uint32_t headCrc, std::string_view data, size_t head);
    // The central directory and the end record.
    void Finish();
    size_t Entries() const { return entries; }

    // False for data of 4 GiB or more, or once `cancel` is set.
    static bool Pack(std::string_view data, ZipPacked& packed, const std::atomic<bool>* cancel = nullptr);
    // The most an entry adds to the ZIP, its record in the central directory included, and the
    // room it takes while it is written: reserved once, the output never moves.
    static size_t Bound(size_t nameBytes, size_t dataBytes, bool deflate);
    // The encoder's working memory of this thread, which Pack uses too.
    static RayoMd::Flate::PartScratch& ThreadScratch();

private:
    bool Add(std::string_view name, std::string_view data, bool deflate);
    // The local header at `at`, before the entry's bytes, and the directory's record.
    void Record(std::string_view name, size_t at, uint16_t method, uint32_t crc, size_t packed, size_t size);

    std::string& out;
    const std::atomic<bool>* const cancel;
    std::string directory;   // the central directory's records, appended to `out` by Finish
    size_t entries = 0;
};

} // namespace TinyPdf::Internal
