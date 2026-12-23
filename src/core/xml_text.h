// SPDX-License-Identifier: Apache-2.0

#pragma once

// The text of the XML documents the package formats write (EPUB's chapters and package documents,
// DOCX's parts): literals, character data and attribute values escaped, and decimal numbers.
// Built at -Os.

#include "../common/string_growth.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace TinyPdf::Internal {

// `literal` appended with its length known when compiled: at -Os `out += "..."` calls strlen,
// 3 % of an EPUB build of text.
template <size_t N>
inline void Lit(std::string& out, const char (&literal)[N]) {
    out.append(literal, N - 1);
}

// Writes to the end of `out` through a raw pointer, for the elements a document writes many of
// (paragraphs, runs, cells): a write is a test of the room left, a copy and a step, where
// std::string::append is a call into libstdc++ (65 instructions with its memcpy). With libstdc++
// it writes into the string's capacity, whose bytes its end makes the string's (string_growth.h);
// elsewhere into what Grow adds with resize. Room is made out of line, the string growing as
// append grows it. Nothing else may change `out` while the writer lives.
class XmlTail {
public:
    RAYOMD_HOT_INLINE explicit XmlTail(std::string& out) : out_(out), cursor_(out.data() + out.size()) {
#ifdef RAYOMD_STRING_SET_LENGTH
        end_ = out.data() + out.capacity();
#else
        end_ = cursor_;
#endif
    }
    ~XmlTail();
    XmlTail(const XmlTail&) = delete;
    XmlTail& operator=(const XmlTail&) = delete;

    template <size_t N>
    RAYOMD_HOT_INLINE void Lit(const char (&literal)[N]) {
        Room(N - 1);
        std::memcpy(cursor_, literal, N - 1);
        cursor_ += N - 1;
    }
    RAYOMD_HOT_INLINE void Bytes(const char* bytes, size_t size) {
        Room(size);
        std::memcpy(cursor_, bytes, size);
        cursor_ += size;
    }
    RAYOMD_HOT_INLINE void Bytes(std::string_view bytes) { Bytes(bytes.data(), bytes.size()); }
    RAYOMD_HOT_INLINE void Byte(char c) {
        Room(1);
        *cursor_++ = c;
    }
    // `value` in decimal, with leading zeros to `width` digits: a multiply a digit below 2^32.
    void Unsigned(uint64_t value, int width = 0);
    void Int(int64_t value);
    // `rgb` as six upper-case hexadecimal digits.
    void Hex(uint32_t rgb);
    // AppendXmlText's text, which must not lie in the string written.
    void Text(std::string_view text, bool attribute = false);
    // The same up to the first tab, LF or CR of `text`; returns the bytes before it.
    size_t TextToBreak(std::string_view text);
    // The beginning of inline Markdown that is plain text (its symbols kept: KeepSymbolsScope), as
    // Text writes it; returns its bytes. All of `text`, or up to the space before the word with the
    // first byte that may be syntax: what follows parses alone as it does after them, as the parser
    // looks back no further than to white space.
    size_t PlainText(std::string_view text);

    // How long the string is with what is written, and what was written past `size` given up.
    size_t Size() const { return static_cast<size_t>(cursor_ - out_.data()); }
    // The bytes written so far, and `literal` put before the last `size` of them.
    std::string_view Written() const { return std::string_view(out_.data(), Size()); }
    template <size_t N>
    void Insert(size_t size, const char (&literal)[N]) {
        Room(N - 1);
        std::memmove(cursor_ - size + N - 1, cursor_ - size, size);
        std::memcpy(cursor_ - size, literal, N - 1);
        cursor_ += N - 1;
    }
    void Cut(size_t size) { cursor_ = out_.data() + size; }
    // Room for `size` bytes more at once.
    void Reserve(size_t size) { Room(size); }

private:
    RAYOMD_HOT_INLINE void Room(size_t size) {
        if (static_cast<size_t>(end_ - cursor_) < size) Grow(size);
    }
    void Grow(size_t size);
    template <int kMode>
    size_t Put(std::string_view text);

    std::string& out_;
    char* cursor_;
    char* end_;
};

// `text` as XML character data, or in an attribute value with `attribute`: & < > (and ")
// escaped, a byte that is not UTF-8 as U+FFFD, and what XML and HTML forbid or discourage left
// out (C0 controls but tab, LF and CR, so the parser's \x01 to \x03 too; DEL, C1 controls,
// U+FFFE, U+FFFF). Printable ASCII is copied 16 bytes a step (SSE2).
void AppendXmlText(std::string& out, std::string_view text, bool attribute = false);

// `value` in decimal, written into the end of `buffer`: a note's label or number without a string.
inline std::string_view Decimal(char (&buffer)[20], uint64_t value) {
    char* at = buffer + sizeof(buffer);
    do {
        *--at = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value != 0);
    return std::string_view(at, static_cast<size_t>(buffer + sizeof(buffer) - at));
}

// `value` in decimal, with leading zeros to `width` digits.
void AppendUnsigned(std::string& out, uint64_t value, int width = 0);

} // namespace TinyPdf::Internal
