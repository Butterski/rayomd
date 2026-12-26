// SPDX-License-Identifier: Apache-2.0
// From RayoPDF (Apache-2.0, same authors), src/pdf/syntax.h at commit 90736c6, cut to what pdf_page.cpp needs.
// A fix to either belongs in both.
// Forked from rayomd-gui src/pdf/syntax.h at 9fbbfaf (Apache-2.0, same author).
// PDF's lexical conventions (ISO 32000-1 section 7.2-7.3), shared by the object reader and the
// content-stream lexer. Every function stays within the cursor's data and consumes at least one
// byte per token, so a scan over any input ends.
#pragma once

#include "value.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace RayoPdf::Syntax {

// Arrays and dictionaries nest at most this deep; a deeper value fails.
constexpr int kMaxDepth = 64;

// The classes of the 256 bytes, one load per test: white space (NUL, HT, LF, FF, CR, space) and
// delimiters; the rest are regular characters.
struct ByteClasses {
    static constexpr uint8_t kWhite = 1;
    static constexpr uint8_t kDelimiter = 2;
    uint8_t of[256] = {};
    constexpr ByteClasses() {
        for (int c : {0, 9, 10, 12, 13, 32}) of[c] = kWhite;
        for (char c : {'(', ')', '<', '>', '[', ']', '{', '}', '/', '%'}) of[static_cast<unsigned char>(c)] = kDelimiter;
    }
};
inline constexpr ByteClasses kByteClasses;

inline bool IsWhite(unsigned char c) { return (kByteClasses.of[c] & ByteClasses::kWhite) != 0; }
inline bool IsDelimiter(unsigned char c) { return (kByteClasses.of[c] & ByteClasses::kDelimiter) != 0; }
inline bool IsRegular(unsigned char c) { return kByteClasses.of[c] == 0; }
// The value of a hexadecimal digit, -1 for any other byte.
struct HexValues {
    int8_t of[256] = {};
    constexpr HexValues() {
        for (int c = 0; c < 256; ++c) of[c] = -1;
        for (int c = 0; c < 10; ++c) of['0' + c] = static_cast<int8_t>(c);
        for (int c = 0; c < 6; ++c) of['a' + c] = of['A' + c] = static_cast<int8_t>(10 + c);
    }
};
inline constexpr HexValues kHexValues;

struct Cursor {
    std::string_view data;
    size_t pos = 0;

    // The byte `ahead` past the cursor, 0 past the end.
    unsigned char Peek(size_t ahead = 0) const {
        return pos + ahead < data.size() ? static_cast<unsigned char>(data[pos + ahead]) : 0;
    }
};

// Skips white space and % comments.
void SkipSpace(Cursor& c);
// Skips white space only.
void SkipWhite(Cursor& c);
// A run of regular characters at the cursor, possibly empty.
std::string_view ReadToken(Cursor& c);
// `token` as an Int or a Real: [+-]digits[.digits] or [+-].digits. An integer beyond int64 is a
// Real. False for anything else.
bool ParseNumber(std::string_view token, PdfValue& out);
// Appends a name to `decoded`, `run` its bytes after '/', its #xx escapes decoded.
void DecodeName(std::string_view run, std::string& decoded);

// Where ParseValue puts what it reads: strings, items and entries go to `arena`; arrays and
// dictionaries are read on the stacks (kept from value to value, so they stop allocating) and
// copied to the arena whole when they end. With `views`, a name without #xx escapes and a
// literal string without escapes, nested parentheses or line ends view the cursor's data instead
// of a copy: for readers whose data outlives the values they give.
struct Builder {
    explicit Builder(PdfArena& storage, bool viewData = false) : arena(storage), views(viewData) {}
    PdfArena& arena;
    bool views;
    std::vector<PdfValue> items;
    std::vector<PdfDictEntry> entries;
    std::string scratch;

    // Gives back what one large value took: many files may be open, and no account knows of this.
    void Trim() {
        constexpr size_t kKept = 1024;
        if (items.capacity() > kKept) std::vector<PdfValue>().swap(items);
        if (entries.capacity() > kKept) std::vector<PdfDictEntry>().swap(entries);
        if (scratch.capacity() > kKept) std::string().swap(scratch);
    }
};

// A name into the arena (or a view, Builder::views); the cursor is at '/'. False when the arena
// cannot hold it.
bool ReadName(Cursor& c, Builder& b, std::string_view& out);
// A literal string with its escapes and balanced parentheses (into the arena, or a view,
// Builder::views); the cursor is at '('. False when it does not end.
bool ReadLiteralString(Cursor& c, Builder& b, std::string_view& out);
// A hexadecimal string; the cursor is at '<' (not "<<"). False on a byte that is neither a hex
// digit nor white space, or when it does not end.
bool ReadHexString(Cursor& c, Builder& b, std::string_view& out);

// The value at the cursor (the caller skipped space before it): a number, true, false, null,
// a name, a string, an array, a dictionary or a reference ("n g R"). A bare keyword, a
// stray delimiter or nesting deeper than kMaxDepth fails; the cursor is then left anywhere
// at or after where it started, and what it read so far stays in the arena unused.
bool ParseValue(Cursor& c, int depth, Builder& b, PdfValue& out);

} // namespace RayoPdf::Syntax
