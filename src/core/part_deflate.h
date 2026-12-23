// SPDX-License-Identifier: Apache-2.0
#pragma once

// The DEFLATE encoder of a package's parts (EPUB, DOCX, PPTX, ODT): XML, of which most repeats within a few
// kilobytes. One table of 16-bit places, two for each hash of five bytes, 16 KB at most where
// flate.h's two take 320, so that a small package's first part faults in 4 pages instead of 80. A step enters four
// positions into it and rates four places without a branch: that beats choosing by comparing in turn, as flate.h does,
// by more than the work costs (a third of the mispredictions). Against ZlibCompress on parts of 13 documents in four
// formats 27 to 43 % fewer cycles for 1 to 6 % more bytes (2026-12-23). Raw DEFLATE data, which
// depends only on the input. Built at -O2.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace RayoMd::Flate {

// Working memory, kept from part to part. One per thread.
struct PartScratch {
    std::unique_ptr<uint32_t[]> places;   // cleared for each part, as far as it uses them
    std::unique_ptr<uint32_t[]> tokens;   // a block's, never cleared
    size_t tokenRoom = 0;
    bool plain = false;   // the matcher without AVX2, whose data is the same: for the tests
};

// The largest input DeflatePart takes.
constexpr size_t kMaxPart = (size_t(1) << 31) - 1;

// Every block but the last covers at least so many input bytes: a token starts only before them.
constexpr size_t kPartBlock = 65277;

// An input up to this size is one block in DEFLATE's fixed code: to work out its own took 40,000 instructions,
// most of what such a part costs, and saved 0 to 20 bytes.
constexpr size_t kFixedBytes = 512;

// The most bytes DeflatePart writes for `size` input bytes (stored blocks or, for a short one, 9 bits a byte at
// worst), plus the 8 bytes its whole-word stores may touch past the end of the output.
inline size_t PartBound(size_t size) { return size + 5 * (size / kPartBlock + 1) + 8 + kFixedBytes / 8; }

// Deflates `input`, at most kMaxPart bytes, to `out`, which has room for PartBound(input.size()) bytes; returns the
// number of bytes written.
size_t DeflatePart(std::string_view input, uint8_t* out, PartScratch& scratch);

// The same for an input that comes before a part deflated already, whose data follows the data written
// here: no block is the last, and an empty stored one ends it on a whole byte. Needs 5 bytes more.
size_t DeflateBefore(std::string_view input, uint8_t* out, PartScratch& scratch);

// The rest of `input` after its first `start` bytes, which the reader has already and matches may copy from. With
// `more` as DeflateBefore does it, else as DeflatePart. Needs PartBound(input.size() - start) + 5 bytes.
size_t DeflateAfter(std::string_view input, size_t start, bool more, uint8_t* out, PartScratch& scratch);

// The same data made while another thread still writes the input: Take compresses each block once
// its bytes and those a block looks at past its end have come, so it comes out as in the call on
// the whole input; Finish compresses the rest. The first block waits for 64 KiB and more, past the
// size that sets the table's. All calls on one thread, whose scratch it is meanwhile.
class PartStream {
public:
    explicit PartStream(PartScratch& scratch) : scratch_(scratch) {}
    PartStream(const PartStream&) = delete;
    PartStream& operator=(const PartStream&) = delete;

    // The next block, if in[0, available) holds all it reads; `in` may move between calls, its
    // first `available` bytes the same. Returns how many bytes the block after needs.
    size_t Take(const uint8_t* in, size_t available);
    // Lets the caller forget the start of the input, which no later block reads: returns how many bytes, whole
    // steps of 64 KiB. `in`, `available`, `size` and what Take returns count from there on.
    size_t Drop();
    // The rest: `in` is whole, `size` bytes (at most kMaxPart, at least the last Take's).
    void Finish(const uint8_t* in, size_t size);
    // The DEFLATE data, whole once Finish returned.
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

    PartScratch& scratch_;
    std::string out_;          // the blocks so far, then room
    size_t outSize_ = 0;       // bytes of out_ written; a partial byte's bits wait in bitBuffer_
    uint64_t bitBuffer_ = 0;
    unsigned bitCount_ = 0;
    size_t at_ = 0;            // where the next block starts
    unsigned bits_ = 0;        // of the table's hashes; 0 before the first block
};

} // namespace RayoMd::Flate
