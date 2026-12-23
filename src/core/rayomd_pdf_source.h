// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace RayoMd::PdfSource {

constexpr size_t kMaxPdfBytes = 256u * 1024u * 1024u;
constexpr size_t kMaxSourceBytes = 10u * 1024u * 1024u;

enum class Status : uint8_t {
    Ok,
    NotReversible,
    UnsupportedProfile,
    CorruptPdf,
    IntegrityMismatch,
    LimitExceeded,
    InvalidUtf8,
};

struct Info {
    std::string profile;
    std::string producerVersion;
    std::string encoding;
    std::string attachmentName;
    size_t sourceBytes = 0;
    bool digestValid = false;
};

struct Result {
    Status status = Status::CorruptPdf;
    Info info;
    std::string source;

    bool Ok() const { return status == Status::Ok; }
};

// SHA-256 of `input` as 64 lowercase hex digits: with the x86 SHA extensions where the CPU has
// them, else as Sha256HexPortable, the portable code the tests compare them with.
std::string Sha256Hex(std::string_view input);
std::string Sha256HexPortable(std::string_view input);
// Sha256Hex of `input`, `cancel` (when not null) asked before each 256 KiB of it: false once it is
// set, `hex` then as it was. For a digest of a whole document inside a build that may be
// cancelled: without the SHA extensions an EPUB's identifier, the digest of its 7 MB source, was
// 60 % of its build's instructions, all of which a cancel waited for.
bool Sha256Hex(std::string_view input, const std::atomic<bool>* cancel, std::string& hex);
// The same of `count` pieces as if they were one string (a book's files).
bool Sha256Hex(const std::string_view* pieces, size_t count, const std::atomic<bool>* cancel, std::string& hex);
bool IsValidUtf8(std::string_view input);
std::string BuildXmpMetadata(std::string_view source, std::string_view producerVersion);
Result Inspect(std::string_view pdfBytes, bool recoverSource);
const char* StatusMessage(Status status);

} // namespace RayoMd::PdfSource
