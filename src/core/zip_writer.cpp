// SPDX-License-Identifier: Apache-2.0

#include "zip_writer.h"

#include "part_deflate.h"
#include "../common/crc32.h"
#include "../common/string_growth.h"
#include "../common/thread_object.h"

#include <cassert>
#include <cstring>

namespace TinyPdf::Internal {
namespace {

constexpr size_t kLocalHeaderBytes = 30;
constexpr size_t kDirectoryHeaderBytes = 46;
constexpr size_t kLocalCrc = 14;   // where they hold an entry's CRC
constexpr size_t kDirectoryCrc = 16;
constexpr uint64_t kMaxOffset = 0xFFFFFFFFu;
constexpr uint16_t kDosDate = 0x0021;   // 1980-01-01; the time is 00:00
// Entries from this size on are deflated a block of 64 KiB at a time where a build can be cancelled: one call
// for a chapter of 8 MB took 26 ms after the flag.
constexpr size_t kPolledBytes = size_t(1) << 20;

void Put16(char* at, uint32_t value) {
    at[0] = (char)(value & 0xFF);
    at[1] = (char)((value >> 8) & 0xFF);
}

void Put32(char* at, uint32_t value) {
    Put16(at, value & 0xFFFF);
    Put16(at + 2, value >> 16);
}

void Append16(std::string& out, uint32_t value) {
    char bytes[2];
    Put16(bytes, value);
    out.append(bytes, 2);
}

void Append32(std::string& out, uint32_t value) {
    char bytes[4];
    Put32(bytes, value);
    out.append(bytes, 4);
}

// The fields a local header and a directory record share, from "version needed" to the name's
// length; the extra field's length (0) follows.
void PutCommon(char* at, uint16_t method, uint32_t crc, uint32_t packed, uint32_t size, size_t nameBytes) {
    Put16(at, 20);   // version needed: 2.0
    Put16(at + 2, 0);
    Put16(at + 4, method);
    Put16(at + 6, 0);
    Put16(at + 8, kDosDate);
    Put32(at + 10, crc);
    Put32(at + 14, packed);
    Put32(at + 18, size);
    Put16(at + 22, (uint32_t)nameBytes);
}

// The entry's bytes of `data` at `body` in `target`, which ends after them: deflated where that is
// smaller, else stored. Sets `method` and `packed`, their length; false once `cancel` is set.
bool PackBody(std::string& target, size_t body, std::string_view data, bool deflate, const std::atomic<bool>* cancel,
    uint16_t& method, size_t& packed) {
    method = 0;
    packed = data.size();
    RayoMd::Flate::PartScratch& scratch = ZipWriter::ThreadScratch();
    if (deflate && cancel != nullptr && data.size() >= kPolledBytes) {
        // The blocks DeflatePart makes, one by one.
        const auto* const in = reinterpret_cast<const uint8_t*>(data.data());
        RayoMd::Flate::PartStream stream(scratch);
        for (size_t needed = 0; needed <= data.size(); needed = stream.Take(in, data.size())) {
            if (cancel->load(std::memory_order_relaxed)) return false;
        }
        stream.Finish(in, data.size());
        if (stream.Bytes().size() < data.size()) {
            packed = stream.Bytes().size();
            target.resize(body);
            target.append(stream.Bytes());
            method = 8;
            return true;
        }
    } else if (deflate && !data.empty()) {
        ResizeForOverwrite(target, body + RayoMd::Flate::PartBound(data.size()));   // DeflatePart writes it
        const size_t written = RayoMd::Flate::DeflatePart(data, reinterpret_cast<uint8_t*>(&target[body]), scratch);
        if (written < data.size()) {
            packed = written;
            method = 8;
        }
    }
    ResizeForOverwrite(target, body + packed);   // a stored entry's bytes copied below
    if (method == 0) std::memcpy(&target[body], data.data(), data.size());
    return true;
}

uint32_t CrcOf(std::string_view data) {
    return RayoMd::Crc32(reinterpret_cast<const uint8_t*>(data.data()), data.size());
}

} // namespace

RayoMd::Flate::PartScratch& ZipWriter::ThreadScratch() {
    RAYOMD_THREAD_OBJECT(RayoMd::Flate::PartScratch, scratch);
    return scratch;
}

bool ZipWriter::AddStored(std::string_view name, std::string_view data) {
    return Add(name, data, false);
}

bool ZipWriter::AddDeflated(std::string_view name, std::string_view data) {
    return Add(name, data, data.size() <= RayoMd::Flate::kMaxPart);
}

bool ZipWriter::AddPacked(std::string_view name, std::string_view bytes, uint16_t method, uint32_t crc, uint32_t size) {
    const size_t at = out.size();
    if (!Begin(name, bytes.size())) return false;
    out += bytes;
    Record(name, at, method, crc, bytes.size(), size);
    return true;
}

bool ZipWriter::Begin(std::string_view name, uint64_t size) {
    if (entries >= kMaxEntries || name.size() > 0xFFFF || pieces.Size() + kLocalHeaderBytes + name.size() + size > kMaxOffset)
        return false;
    out.resize(out.size() + kLocalHeaderBytes + name.size());
    return true;
}

bool ZipWriter::Take(std::string_view name, ZipPacked&& packed) {
    if (!IsApart(pieces, packed.bytes.size())) return AddPacked(name, packed);
    const size_t at = out.size();
    if (!Begin(name, packed.bytes.size())) return false;
    Record(name, at, packed.method, packed.crc, packed.bytes.size(), packed.size);
    pieces.Add(std::move(packed.bytes));
    return true;
}

bool ZipWriter::Take(std::string_view name, std::string&& data) {
    if (!IsApart(pieces, data.size())) return AddStored(name, data);
    const size_t at = out.size();
    if (!Begin(name, data.size())) return false;
    Record(name, at, 0, CrcOf(data), data.size(), data.size());
    pieces.Add(std::move(data));
    return true;
}

bool ZipWriter::Take(std::string_view name, std::shared_ptr<const std::string> data) {
    if (!IsApart(pieces, data->size())) return AddStored(name, *data);
    const size_t at = out.size();
    if (!Begin(name, data->size())) return false;
    Record(name, at, 0, CrcOf(*data), data->size(), data->size());
    pieces.Add(std::move(data));
    return true;
}

bool ZipWriter::Take(std::string_view name, std::shared_ptr<const RayoMd::File::KeptFile> file) {
    const uint64_t size = file->identity.size;
    const size_t at = out.size();
    if (!Begin(name, size)) return false;
    const size_t record = directory.size();
    Record(name, at, 0, 0, size, size);
    RayoMd::File::Pieces::Piece piece;
    piece.at = out.size();
    piece.file = std::move(file);
    piece.sum = RayoMd::Crc32;
    piece.sums[0] = at + kLocalCrc;
    piece.sums[1] = record + kDirectoryCrc;   // Finish adds where the directory begins
    pieces.Add(std::move(piece));
    return true;
}

size_t ZipWriter::Bound(size_t nameBytes, size_t dataBytes, bool deflate) {
    const size_t body = deflate && dataBytes <= RayoMd::Flate::kMaxPart ? RayoMd::Flate::PartBound(dataBytes) : dataBytes;
    return kLocalHeaderBytes + kDirectoryHeaderBytes + 2 * nameBytes + body;
}

bool ZipWriter::Pack(std::string_view data, ZipPacked& packed, const std::atomic<bool>* cancel) {
    if (data.size() > kMaxOffset) return false;
    packed.crc = CrcOf(data);
    packed.size = (uint32_t)data.size();
    size_t length = 0;
    return PackBody(packed.bytes, 0, data, data.size() <= RayoMd::Flate::kMaxPart, cancel, packed.method, length);
}

bool ZipWriter::Add(std::string_view name, std::string_view data, bool deflate) {
    const size_t at = out.size();
    if (entries >= kMaxEntries || name.size() > 0xFFFF || data.size() > kMaxOffset ||
        pieces.Size() + kLocalHeaderBytes + name.size() + data.size() > kMaxOffset)
        return false;
    const uint32_t crc = CrcOf(data);
    size_t packed = 0;
    uint16_t method = 0;
    if (!PackBody(out, at + kLocalHeaderBytes + name.size(), data, deflate, cancel, method, packed)) return false;
    Record(name, at, method, crc, packed, data.size());
    return true;
}

void ZipWriter::Record(std::string_view name, size_t at, uint16_t method, uint32_t crc, size_t packed, size_t size) {
#ifndef NDEBUG
    for (char c : name) assert((unsigned char)c >= 0x20 && (unsigned char)c < 0x7F);
#endif
    char* header = &out[at];
    Put32(header, 0x04034B50);
    PutCommon(header + 4, method, crc, (uint32_t)packed, (uint32_t)size, name.size());
    Put16(header + 28, 0);
    std::memcpy(header + kLocalHeaderBytes, name.data(), name.size());

    const size_t record = directory.size();
    directory.resize(record + kDirectoryHeaderBytes);
    char* entry = &directory[record];
    Put32(entry, 0x02014B50);
    Put16(entry + 4, 20);   // made by: MS-DOS, 2.0
    PutCommon(entry + 6, method, crc, (uint32_t)packed, (uint32_t)size, name.size());
    Put16(entry + 30, 0);   // extra field
    Put16(entry + 32, 0);   // comment
    Put16(entry + 34, 0);   // disk
    Put16(entry + 36, 0);   // internal attributes
    Put32(entry + 38, 0);   // external attributes
    Put32(entry + 42, (uint32_t)(at + pieces.outside));
    directory.append(name.data(), name.size());
    entries += 1;
}

void ZipWriter::Finish() {
    for (RayoMd::File::Pieces::Piece& piece : pieces.pieces) {
        if (piece.sum != nullptr) piece.sums[1] += out.size();
    }
    const uint64_t start = pieces.Size();
    out += directory;
    Append32(out, 0x06054B50);
    Append16(out, 0);
    Append16(out, 0);
    Append16(out, (uint32_t)entries);
    Append16(out, (uint32_t)entries);
    Append32(out, (uint32_t)directory.size());
    Append32(out, (uint32_t)start);
    Append16(out, 0);
    directory.clear();
}

} // namespace TinyPdf::Internal
