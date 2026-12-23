// SPDX-License-Identifier: Apache-2.0

#pragma once

// A ZIP archive as EPUB's container takes it, in one string or in pieces (RayoMd::File::Pieces): entries stored
// or deflated (RayoMD's own encoder), no ZIP64, no extra fields, no comment, every entry dated 1980-01-01 00:00
// so the bytes depend only on the entries. Built at -Os.

#include "../common/file_pieces.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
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

    // Into `output`, which is empty. `flag`: the build's cancel flag, asked while a large entry is deflated.
    explicit ZipWriter(RayoMd::File::Pieces& output, const std::atomic<bool>* flag = nullptr)
        : out(output.bytes), pieces(output), cancel(flag) {}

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
    // The same bytes as the calls above, which stay where they are when the output takes pieces (IsApart).
    // Data that is not packed is stored.
    bool Take(std::string_view name, ZipPacked&& packed);
    bool Take(std::string_view name, std::string&& data);
    bool Take(std::string_view name, std::shared_ptr<const std::string> data);
    // A file stored, which is read when the output is written: its CRC is noted then.
    bool Take(std::string_view name, std::shared_ptr<const RayoMd::File::KeptFile> file);
    // Whether `size` bytes given to them become a piece of the output.
    static bool IsApart(const RayoMd::File::Pieces& output, size_t size) {
        return output.apart && size >= RayoMd::File::Pieces::kLeastApart;
    }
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
    // Whether an entry of `size` bytes there is still fits, and its header, not written yet, at the end of `out`.
    bool Begin(std::string_view name, uint64_t size);

    std::string& out;   // the output's own bytes: all of them where it takes no pieces
    RayoMd::File::Pieces& pieces;
    const std::atomic<bool>* const cancel;
    std::string directory;   // the central directory's records, appended to `out` by Finish
    size_t entries = 0;
};

} // namespace TinyPdf::Internal
