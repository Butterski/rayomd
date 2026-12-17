// SPDX-License-Identifier: Apache-2.0

#include "zip_writer.h"

#include "flate.h"
#include "../common/crc32.h"
#include "../common/thread_object.h"

#include <cassert>
#include <cstring>

namespace TinyPdf::Internal {
namespace {

constexpr size_t kLocalHeaderBytes = 30;
constexpr size_t kDirectoryHeaderBytes = 46;
constexpr uint64_t kMaxOffset = 0xFFFFFFFFu;
constexpr uint16_t kDosDate = 0x0021;   // 1980-01-01; the time is 00:00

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

} // namespace

ZipWriter::ZipWriter(std::string& target) : out(target) {
    out.clear();
}

bool ZipWriter::AddStored(std::string_view name, std::string_view data) {
    return Add(name, data, false);
}

bool ZipWriter::AddDeflated(std::string_view name, std::string_view data) {
    return Add(name, data, data.size() <= RayoMd::Flate::kMaxInput);
}

bool ZipWriter::Add(std::string_view name, std::string_view data, bool deflate) {
#ifndef NDEBUG
    for (char c : name) assert((unsigned char)c >= 0x20 && (unsigned char)c < 0x7F);
#endif
    const size_t at = out.size();
    if (entries >= kMaxEntries || name.size() > 0xFFFF || data.size() > kMaxOffset ||
        (uint64_t)at + kLocalHeaderBytes + name.size() + data.size() > kMaxOffset)
        return false;
    const uint32_t crc = RayoMd::Crc32(reinterpret_cast<const uint8_t*>(data.data()), data.size());
    const size_t body = at + kLocalHeaderBytes + name.size();
    uint16_t method = 0;
    size_t packed = data.size();
    if (deflate && !data.empty()) {
        RAYOMD_THREAD_OBJECT(RayoMd::Flate::Scratch, scratch);
        out.resize(body + RayoMd::Flate::ZlibBound(data.size()));
        const size_t written =
            RayoMd::Flate::ZlibCompress(data, reinterpret_cast<uint8_t*>(&out[body]), scratch);
        // The raw DEFLATE data between zlib's 2-byte header and its Adler-32 trailer.
        if (written >= 6 && written - 6 < data.size()) {
            packed = written - 6;
            std::memmove(&out[body], &out[body + 2], packed);
            method = 8;
        }
    }
    out.resize(body + packed);
    if (method == 0) std::memcpy(&out[body], data.data(), data.size());
    char* header = &out[at];
    Put32(header, 0x04034B50);
    PutCommon(header + 4, method, crc, (uint32_t)packed, (uint32_t)data.size(), name.size());
    Put16(header + 28, 0);
    std::memcpy(header + kLocalHeaderBytes, name.data(), name.size());

    const size_t record = directory.size();
    directory.resize(record + kDirectoryHeaderBytes);
    char* entry = &directory[record];
    Put32(entry, 0x02014B50);
    Put16(entry + 4, 20);   // made by: MS-DOS, 2.0
    PutCommon(entry + 6, method, crc, (uint32_t)packed, (uint32_t)data.size(), name.size());
    Put16(entry + 30, 0);   // extra field
    Put16(entry + 32, 0);   // comment
    Put16(entry + 34, 0);   // disk
    Put16(entry + 36, 0);   // internal attributes
    Put32(entry + 38, 0);   // external attributes
    Put32(entry + 42, (uint32_t)at);
    directory.append(name.data(), name.size());
    entries += 1;
    return true;
}

void ZipWriter::Finish() {
    const size_t start = out.size();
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
