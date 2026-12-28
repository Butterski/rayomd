// SPDX-License-Identifier: Apache-2.0

#pragma once

// A zlib (RFC 1950) and DEFLATE (RFC 1951) decoder that hands out its output a piece at a time,
// for the PNG rows RayoMD re-encodes: the stream is in memory, the output goes through a window
// of the last 32 KB plus a chunk, so a whole image is never inflated at once. It accepts what
// zlib's uncompress() accepts for an output of known size: a header without a preset dictionary
// and with a window up to 32 KB, codes no longer than the format allows (an incomplete code only
// for a single code of one bit, or a distance code with no codes at all), no distance past the
// start of the output, deflate data that ends exactly at that size, and its Adler-32. No
// dependency.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace RayoMd::Inflate {

class ZlibReader {
public:
    ZlibReader();
    ~ZlibReader();
    ZlibReader(const ZlibReader&) = delete;
    ZlibReader& operator=(const ZlibReader&) = delete;

    // Starts on the zlib stream data[0, size), which must inflate to exactly `outputSize` bytes,
    // handed out at most `largestTake` at a time; once per reader. False for a header zlib would
    // refuse or when the window cannot be allocated. `tables`: the code tables it may read, for data of
    // others: a block of 14 bytes may be nothing but 2,000 entries of them (InflateAll's kTables). One more
    // is malformed.
    bool Start(const uint8_t* data, size_t size, size_t outputSize, size_t largestTake, uint32_t tables = UINT32_MAX);

    // The next `bytes` bytes of output (at most `largestTake`), valid until the next call; null
    // when the stream is malformed or ends short of them.
    const uint8_t* Take(size_t bytes);

    // What is left of the output, valid as Take's, where the data has come to its end; 0 before that and where it breaks.
    size_t Left() const;

    // Hands the last `bytes` bytes of the latest Take out again with the next one.
    void Unread(size_t bytes);

    // After all the output was taken: true when the deflate data ends there and is followed by
    // its Adler-32.
    bool Finish();

    struct State;

private:
    std::unique_ptr<State> state_;
};

// Who is asked on the way through data of any length, about every 64 KB, whether it goes on. Where not, it ends as at damage.
struct Asked {
    bool (*goesOn)(void* who) = nullptr;    // null: it always does
    void* who = nullptr;

    bool operator()() const { return goesOn == nullptr || goesOn(who); }
};
inline constexpr size_t kAskedBytes = size_t(64) << 10;

enum class Result : uint8_t {
    Ok,        // the final block ended
    Salvaged,  // corrupt or truncated data after some output, which is kept
    TooLarge,  // more than `limit` bytes, the first `limit` kept
    Corrupt,   // no output
};

// The streams of a PDF file someone else wrote, of an unknown size: all output into `out` (replaced), at most
// `limit` bytes. Data without a zlib header is read as raw DEFLATE, and the Adler-32 is not checked, as PDF
// viewers do. `work` is what it may cost, a unit a byte of output and 8,192 for the tables of a block, and becomes what it did
// cost, whatever is left of the output.
Result InflateAll(std::string_view in, std::string& out, size_t limit, uint64_t& work, const Asked& asked = {});

} // namespace RayoMd::Inflate
