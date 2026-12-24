// SPDX-License-Identifier: Apache-2.0

#pragma once

// An output made of pieces that lie where they were made: a package's headers and small entries in one
// string, its deflated parts and pictures in theirs, its image files on disk. A command line writes it
// without putting it together first: a page of fresh memory costs 6,500 cycles, a page copied 400. Files are
// read as they are written, 64 KiB at a time. The library's callers get the same bytes as one string.

#include "file_io.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace RayoMd::File {

// A file as its header was read. An output that takes its bytes later takes them only while it is the same.
struct KeptFile {
    Path path;
    FileIdentity identity;
};

class Pieces {
public:
    // Pieces of fewer bytes are copied to the output's own: another range for the kernel to walk costs as much.
    static constexpr size_t kLeastApart = 4096;

    // What the output's own bytes hold, `text`, is cleared. `apart`: pieces may stay where they are (else
    // `text` ends as the whole output); `files`: and be files not read yet.
    explicit Pieces(std::string& text, bool piecesApart = false, bool filesApart = false)
        : bytes(text), apart(piecesApart), files(filesApart) {
        bytes.clear();
    }

    struct Piece {
        size_t at = 0;   // the output's own bytes up to here come before it
        std::string data;
        std::string_view held;                     // instead of `data`, bytes that
        std::shared_ptr<const void> keeper;        // this keeps
        std::shared_ptr<const KeptFile> file;      // or a file, written as it is or as
        char* (*encode)(const uint8_t* data, size_t size, char* out) = nullptr;   // this makes of it, 4 bytes of 3
        uint32_t (*sum)(const uint8_t* data, size_t size, uint32_t before) = nullptr;   // its checksum, noted
        size_t sums[2] = { 0, 0 };   // in the output's own bytes here, 4 bytes each, the lowest first

        std::string_view Bytes() const { return keeper ? held : std::string_view(data); }
        uint64_t Size() const { return !file ? Bytes().size() : encode ? (file->identity.size + 2) / 3 * 4 : file->identity.size; }
    };

    // The next piece, after what the output's own bytes hold now.
    void Add(std::string&& data);
    void Add(std::shared_ptr<const std::string> held);
    // One made by the caller, `at` where the output's own bytes end or before.
    void Add(Piece&& piece);

    uint64_t Size() const { return bytes.size() + outside; }
    // Nothing of an output that failed.
    void Clear();
    // fn(std::string_view) for each range of the output in order, until one gives false. Not of files.
    template <typename Fn>
    bool ForEach(const Fn& fn) const {
        const std::string_view own(bytes);
        size_t from = 0;
        for (const Piece& piece : pieces) {
            if (piece.at != from && !fn(own.substr(from, piece.at - from))) return false;
            if (!fn(piece.Bytes())) return false;
            from = piece.at;
        }
        return from == own.size() || fn(own.substr(from));
    }

    std::string& bytes;
    const bool apart;
    const bool files;
    std::vector<Piece> pieces;   // by `at`, which may repeat
    uint64_t outside = 0;        // the bytes of `pieces`
};

enum class Written : uint8_t {
    Yes,
    No,        // the system's error is set
    Changed,   // a piece's file is not the one it was, or the output is that file or no regular one: the output, of
               // which a part may have been written, is to be made again without files (Pieces::files)
};

#ifndef _WIN32
// WriteAll of an output in pieces.
Written WriteAll(const Path& path, Pieces& output);
#endif

} // namespace RayoMd::File
