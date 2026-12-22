// SPDX-License-Identifier: Apache-2.0

#pragma once

// A DEFLATE (RFC 1951) encoder in the zlib format (RFC 1950), for the FlateDecode streams of
// PDF files: page content, font subsets, CMaps. One call compresses a whole buffer; no
// dependency. Greedy matching over two hash tables (8-byte and 4-byte keys) and, per block of at
// most 64 KB, the cheapest of a stored, a fixed-code and a dynamic-code block by exact bit
// count. Output depends only on the input.

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace RayoMd::Flate {

// The most bytes ZlibCompress writes for `size` input bytes (stored blocks, at worst), plus the
// 8 bytes its whole-word stores may touch past the end of the output.
inline size_t ZlibBound(size_t size) {
    const size_t blocks = std::max<size_t>(1, (size + 65277) / 65278);
    return size + 5 * blocks + 6 + 8;
}

// The encoder's two hash tables in one block of zeros from calloc, 320 KB, large enough to be
// mapped fresh (a block from the heap calloc clears itself, touching every page): the system maps
// a page only as it is first written, and an input small enough to hash into the first entries
// touches those alone. Filled vectors touched all 80 pages, of a fresh process too.
class HashTables {
public:
    static constexpr size_t kLongEntries = size_t(2) << 15;   // 2^15 buckets of two
    static constexpr size_t kShortEntries = size_t(1) << 14;

    HashTables() = default;
    HashTables(const HashTables&) = delete;
    HashTables& operator=(const HashTables&) = delete;
    ~HashTables() { std::free(entries); }
    // All entries zero again (fresh ones; the old let go).
    void Reset();
    // The entries a call with 2^bits buckets reaches, written once (with zeros) before a call
    // reads them: a page first read is mapped to the zero page and faults again when written.
    void Touch(unsigned bits);
    bool empty() const { return entries == nullptr; }
    uint32_t* Long() const { return entries; }                   // two positions a bucket, 8-byte keys
    uint32_t* Short() const { return entries + kLongEntries; }   // one position a slot, 4-byte keys

private:
    uint32_t* entries = nullptr;
    unsigned touchedBits = 0;   // 0: none yet
};

// Working memory for ZlibCompress, kept from call to call: up to about 600 KB. One per thread.
struct Scratch {
    HashTables tables;
    // A block's tokens: literal byte, or distance symbol << 25 | length << 16 | (distance - 1).
    // Room for the most a block makes, never cleared: a block writes only the tokens it makes, so
    // a fresh process faults in their pages alone (a vector zeroed all 255 KB).
    std::unique_ptr<uint32_t[]> tokens;
    size_t tokenRoom = 0;
    uint32_t base = 0;                  // table position of the next input's first byte
    std::unique_ptr<uint8_t[]> window;  // SparseDeflater's
};

// The largest input ZlibCompress takes.
constexpr size_t kMaxInput = (size_t(1) << 31) - 1;

// Compresses `input`, at most kMaxInput bytes, to `out`, which has room for
// ZlibBound(input.size()) bytes; returns the number of bytes written (at most
// ZlibBound(input.size()) - 8).
size_t ZlibCompress(std::string_view input, uint8_t* out, Scratch& scratch);

// The raw DEFLATE data ZlibCompress makes of an input (its bytes between the zlib header and the
// Adler-32), made while another thread still writes the input: Take compresses each block once
// its bytes and the 266 after them (a match's reach and a hash's eight bytes) have come, which is
// all a block reads, so it comes out as in the call on the whole input; Finish compresses the
// rest. The first block waits for 64 KiB and more, past the 2^14 bytes that set the table size.
// All calls on one thread, whose Scratch it is.
class DeflateStream {
public:
    explicit DeflateStream(Scratch& scratch) : scratch_(scratch) {}
    DeflateStream(const DeflateStream&) = delete;
    DeflateStream& operator=(const DeflateStream&) = delete;

    // The next block, if in[0, available) holds all it reads; `in` may move between calls, its
    // first `available` bytes the same. Returns how many bytes the block after needs.
    size_t Take(const uint8_t* in, size_t available);
    // The rest: `in` is whole, `size` bytes (at most kMaxInput, at least the last Take's).
    void Finish(const uint8_t* in, size_t size);
    // The raw DEFLATE data, whole once Finish returned.
    std::string_view Bytes() const { return std::string_view(out_.data(), outSize_); }
    // Moves it into `bytes`, without a copy; Bytes() is empty after.
    void Release(std::string& bytes) {
        out_.resize(outSize_);
        bytes.swap(out_);
        out_.clear();
        outSize_ = 0;
    }

private:
    void Block(const uint8_t* in, size_t size);
    void Extend(size_t size);

    Scratch& scratch_;
    std::string out_;          // the blocks so far, then room
    size_t outSize_ = 0;       // bytes of out_ written; a partial byte's bits wait in bitBuffer_
    uint64_t bitBuffer_ = 0;
    unsigned bitCount_ = 0;
    size_t at_ = 0;            // where the next block starts
    size_t prepared_ = 0;      // the bytes the scratch's base is past
    bool started_ = false;
    uint32_t base_ = 0;
    unsigned bits_ = 0;
};

// The rows of a PNG-predicted image (/Predictor 15) are compressed in segments, each on its own
// and in any order or thread, the stream being the zlib header, the segments in order, and the
// Adler-32 of all the rows. A segment's matches reach back into the kImageSegmentHistory bytes
// before it, not past its end, and a segment but the last ends on a byte with an empty stored
// block, so the bytes do not depend on how many threads compress. Only the 8-byte table is
// searched: on filtered pixels the 4-byte table finds short distant matches that cost as many
// bits as the literals they replace and up to six times the time. On the test images the
// segments cost 1.7 % of the time and 0.02 % of the size of one segment for a whole plane; 8 KiB
// of history saved 0.01 % of the size for 3 % more time (2026-10-13).
constexpr size_t kImageSegmentHistory = size_t(2) << 10;

// The size of the next segment when `remaining` bytes are left: up to 256 KiB one, then 1 MiB
// ones while more than 2 MiB are left, then each half the rest, down to 128 KiB, so that the
// segment left when the last rows arrive is small.
inline size_t ImageSegmentSize(size_t remaining) {
    constexpr size_t kSmall = size_t(256) << 10;
    constexpr size_t kLarge = size_t(1) << 20;
    if (remaining <= kSmall) return remaining;
    if (remaining > 2 * kLarge) return kLarge;
    return std::max(kSmall / 2, (remaining + 1) / 2);
}

// The most bytes DeflateImageSegment writes for a segment of `size` bytes, plus its 8 bytes of
// slack.
inline size_t ImageSegmentBound(size_t size) {
    const size_t blocks = std::max<size_t>(1, (size + 65277) / 65278);
    return size + 5 * blocks + 5 + 8;
}

// The bytes of a buffer that another thread is still writing.
struct InputProgress {
    static constexpr size_t kAbandoned = ~size_t(0);
    const std::atomic<size_t>* written = nullptr;   // so far, stored with release order after them, or
                                                   // kAbandoned when no more will be
    size_t offset = 0;                              // where the compressed data starts in that buffer
};

// Raw DEFLATE blocks of the segment data[history, history + size): `data` starts `history` bytes
// before the segment (at most kImageSegmentHistory). Writes at most ImageSegmentBound(size) - 8
// bytes to `out`; returns how many. `last` gives the final block. With `progress`, each block
// waits for its bytes, and an abandoned buffer returns 0. `fast` searches one candidate a
// position instead of two and skips incompressible data sooner (--fast-images): seven RGBA
// screenshots came out 0.6 to 2.6 % larger, their exports about a tenth faster (2026-10-14); the
// output still depends only on the input and `fast`.
size_t DeflateImageSegment(const uint8_t* data, size_t history, size_t size, bool last, uint8_t* out,
    Scratch& scratch, const InputProgress* progress = nullptr, bool fast = false);

// The most bytes ZlibCompressImage writes for `size` input bytes, plus 8 bytes of slack.
inline size_t ZlibImageBound(size_t size) {
    size_t bound = 2 + 4 + 8;
    size_t start = 0;
    do {
        const size_t segment = ImageSegmentSize(size - start);
        bound += ImageSegmentBound(segment) - 8;
        start += segment;
    } while (start < size);
    return bound;
}

// The whole stream of an image's rows, its segments compressed in turn: the bytes that segments
// compressed in any threads and put together make. `out` has room for ZlibImageBound(input.size())
// bytes. `fast` as for DeflateImageSegment.
size_t ZlibCompressImage(std::string_view input, uint8_t* out, Scratch& scratch, bool fast = false);

// A zlib stream of bytes among runs of zeros that its writer knows of: the rows of a PNG page, most of
// which repeat the row above (page_png.cpp). A run costs its few tokens and is not looked at; the bytes
// between are matched as DeflateImageSegment's fast mode matches them, in the 32 KB before. Its blocks
// end when their tokens have filled the scratch, so a page takes one or two. The output depends only on
// the calls. Appends to `out`; all calls on one thread, whose Scratch it is.
class SparseDeflater {
public:
    // Matches start and end at multiples of `step` bytes from where a piece begins: a pixel's bytes.
    SparseDeflater(Scratch& scratch, std::string& out, unsigned step);
    SparseDeflater(const SparseDeflater&) = delete;
    SparseDeflater& operator=(const SparseDeflater&) = delete;

    // The most bytes one Room gives, and the most a stream may have: positions are 32 bits.
    static constexpr size_t kMaxPiece = size_t(256) << 10;
    static constexpr size_t kMaxBytes = size_t(1) << 28;

    void Byte(uint8_t value);
    void Zeros(size_t count);
    // `rows` times `first` and `zeros` zeros.
    void Rows(size_t rows, uint8_t first, size_t zeros);
    // Where the next bytes go, room for `count` of them; then Take says how many were written there.
    uint8_t* Room(size_t count);
    void Take(size_t count);
    // The last block and the checksum.
    void Finish();

private:
    void Literal(uint8_t value);
    void Match(uint32_t length, uint32_t distance);
    void ZeroTokens(size_t count);
    void Search(size_t end);
    void EndBlock(bool last);

    Scratch& scratch_;
    std::string& out_;
    const unsigned step_;
    uint8_t* window_;            // the scratch's: the bytes of the last 32 KB and more, `at_` of them
    size_t at_ = 0;
    uint32_t base_ = 0;          // the table position of window_[0]
    bool zero_ = false;          // the last byte is one
    uint32_t adler_ = 1;
    size_t count_ = 0;           // of the block's tokens
    uint32_t litFreq_[286] = {};
    uint32_t distanceFreq_[30] = {};
    uint64_t bits_ = 0;          // of the byte being written
    unsigned bitCount_ = 0;
};

// The Adler-32 of two byte runs one after the other, from their own: zlib's adler32_combine.
uint32_t Adler32Combine(uint32_t first, uint32_t second, size_t secondSize);

// The Adler-32 checksum (RFC 1950) of `size` bytes, as zlib's adler32(adler, data, size): the
// trailer of a zlib stream. Start with 1; pass the result on to continue over more bytes. SSE2
// where the target has it.
uint32_t Adler32(const uint8_t* data, size_t size, uint32_t adler = 1);

} // namespace RayoMd::Flate
