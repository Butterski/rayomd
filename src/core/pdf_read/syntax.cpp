// SPDX-License-Identifier: Apache-2.0
// From RayoPDF (Apache-2.0, same authors), src/pdf/syntax.cpp at commit 90736c6, cut to what pdf_page.cpp needs.
// A fix to either belongs in both.
// Forked from rayomd-gui src/pdf/syntax.cpp at 9fbbfaf (Apache-2.0, same author).
#include "syntax.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace RayoPdf {

int64_t PdfValue::Int(int64_t fallback) const {
    if (type == Type::Int) return integer;
    // 2^63 is exact in a double; a NaN fails both comparisons.
    if (type == Type::Real && real > -9223372036854775808.0 && real < 9223372036854775808.0) {
        return static_cast<int64_t>(real);
    }
    return fallback;
}

const PdfValue* PdfValue::Find(std::string_view key) const {
    // Keys of one dictionary often share their length and first bytes (/F1 … /F12, /Im3, /GS2):
    // the last byte tells most of them apart before the comparison call.
    const size_t n = key.size();
    if (n == 0) {
        for (const PdfDictEntry& entry : Entries())
            if (entry.key.empty()) return &entry.value;
        return nullptr;
    }
    const char last = key[n - 1];
    const char* const k = key.data();
    for (const PdfDictEntry& entry : Entries()) {
        if (entry.key.size() != n || entry.key[n - 1] != last) continue;
        // The rest byte by byte: keys are a few bytes, shorter than a comparison call.
        const char* const e = entry.key.data();
        size_t i = 0;
        while (i + 1 < n && e[i] == k[i]) ++i;
        if (i + 1 >= n) return &entry.value;
    }
    return nullptr;
}

PdfArena::~PdfArena() {
    while (head_) {
        Chunk* next = head_->next;
        std::free(head_);
        head_ = next;
    }
}

void* PdfArena::AllocateNew(size_t bytes) {
    // Far beyond any input: a size that cannot be meant.
    if (static_cast<uint64_t>(bytes) > (uint64_t(1) << 40)) return nullptr;
    bytes = (bytes + 7) & ~size_t(7);
    if (bytes > static_cast<size_t>(end_ - at_)) {
        // Chunks double from 4 KiB to 1 MiB with their header; a bigger block gets a chunk of its own.
        constexpr size_t kLargest = (size_t(1) << 20) - sizeof(Chunk);
        const size_t grown = std::min<size_t>(std::max<size_t>(head_ ? head_->size * 2 : 0, 4096), kLargest);
        const size_t size = std::max(grown, bytes);
        if (!budget_.Hold(sizeof(Chunk) + size)) return nullptr;
        Chunk* chunk = static_cast<Chunk*>(std::malloc(sizeof(Chunk) + size));
        if (!chunk) return nullptr;
        chunk->next = head_;
        chunk->size = size;
        head_ = chunk;
        at_ = reinterpret_cast<char*>(chunk + 1);
        end_ = at_ + size;
    }
    void* block = at_;
    at_ += bytes;
    return block;
}

namespace Syntax {
namespace {

int HexDigit(unsigned char c) { return kHexValues.of[c]; }

// 10^n for n >= 0, exact up to 10^22; larger powers multiply up and saturate to infinity.
double PowerOfTen(size_t n) {
    static const double kExact[] = {1e0,  1e1,  1e2,  1e3,  1e4,  1e5,  1e6,  1e7,
                                    1e8,  1e9,  1e10, 1e11, 1e12, 1e13, 1e14, 1e15,
                                    1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
    if (n <= 22) return kExact[n];
    double value = kExact[22];
    for (n -= 22; n > 0 && value < 1e308; n--) value *= 10.0;
    return n > 0 ? value * 10.0 : value;
}

bool AllDigits(std::string_view token) {
    if (token.empty()) return false;
    for (char ch : token) {
        if (ch < '0' || ch > '9') return false;
    }
    return true;
}

} // namespace

void SkipSpace(Cursor& c) {
    while (c.pos < c.data.size()) {
        const unsigned char ch = static_cast<unsigned char>(c.data[c.pos]);
        if (IsWhite(ch)) {
            c.pos++;
        } else if (ch == '%') {
            while (c.pos < c.data.size() && c.data[c.pos] != '\n' && c.data[c.pos] != '\r') c.pos++;
        } else {
            break;
        }
    }
}

void SkipWhite(Cursor& c) {
    while (c.pos < c.data.size() && IsWhite(static_cast<unsigned char>(c.data[c.pos]))) c.pos++;
}

std::string_view ReadToken(Cursor& c) {
    const size_t start = c.pos;
    while (c.pos < c.data.size() && IsRegular(static_cast<unsigned char>(c.data[c.pos]))) c.pos++;
    return c.data.substr(start, c.pos - start);
}

bool ParseNumber(std::string_view token, PdfValue& out) {
    size_t i = 0;
    bool negative = false;
    if (i < token.size() && (token[i] == '+' || token[i] == '-')) negative = token[i++] == '-';
    // Up to 19 significant digits in `mantissa`; integer digits past them raise `scale`,
    // fraction digits past them are dropped.
    uint64_t mantissa = 0;
    size_t significant = 0;
    size_t scale = 0;
    size_t fraction = 0;
    size_t digits = 0;
    bool point = false;
    for (; i < token.size(); i++) {
        const char ch = token[i];
        if (ch == '.') {
            if (point) return false;
            point = true;
            continue;
        }
        if (ch < '0' || ch > '9') return false;
        digits++;
        const unsigned d = static_cast<unsigned>(ch - '0');
        if (significant < 19) {
            if (mantissa != 0 || d != 0) significant++;
            mantissa = mantissa * 10 + d;
            if (point) fraction++;
        } else if (!point) {
            scale++;
        }
    }
    if (digits == 0) return false;
    // 19 digits stay below 2^64; past INT64_MAX the number is a Real.
    if (!point && scale == 0 && mantissa <= static_cast<uint64_t>(INT64_MAX)) {
        out = PdfValue();
        out.type = PdfValue::Type::Int;
        out.integer = negative ? -static_cast<int64_t>(mantissa) : static_cast<int64_t>(mantissa);
        return true;
    }
    double value = static_cast<double>(mantissa);
    if (scale > 0) value *= PowerOfTen(scale);
    if (fraction > 0) value /= PowerOfTen(fraction);
    out = PdfValue();
    out.type = PdfValue::Type::Real;
    out.real = negative ? -value : value;
    return true;
}

namespace {

// `bytes` copied into the arena (a value counts at most UINT32_MAX of them).
bool Store(Builder& b, std::string_view bytes, std::string_view& out) {
    if (bytes.empty()) {
        out = {};
        return true;
    }
    if (bytes.size() > UINT32_MAX) return false;
    char* block = static_cast<char*>(b.arena.Allocate(bytes.size()));
    if (!block) return false;
    std::memcpy(block, bytes.data(), bytes.size());
    out = std::string_view(block, bytes.size());
    return true;
}

// `bytes` copied into the arena, or with Builder::views the bytes themselves.
bool Keep(Builder& b, std::string_view bytes, std::string_view& out) {
    if (!b.views) return Store(b, bytes, out);
    if (bytes.size() > UINT32_MAX) return false;
    out = bytes.empty() ? std::string_view() : bytes;
    return true;
}

// The end of the literal string run from `at`: the first byte that needs a look, or `size`.
size_t LiteralRunEnd(const char* data, size_t at, size_t size) {
    while (at < size && data[at] != '\\' && data[at] != '(' && data[at] != ')' && data[at] != '\r') at++;
    return at;
}

// A name with #xx escapes, `run` its bytes after '/': decoded into the arena.
bool DecodeName(Builder& b, std::string_view run, std::string_view& out) {
    std::string& decoded = b.scratch;
    decoded.clear();
    for (size_t i = 0; i < run.size(); i++) {
        const unsigned char ch = static_cast<unsigned char>(run[i]);
        if (ch == '#' && i + 2 < run.size() && HexDigit(static_cast<unsigned char>(run[i + 1])) >= 0 &&
            HexDigit(static_cast<unsigned char>(run[i + 2])) >= 0) {
            decoded.push_back(static_cast<char>(HexDigit(static_cast<unsigned char>(run[i + 1])) * 16 +
                                                HexDigit(static_cast<unsigned char>(run[i + 2]))));
            i += 2;
        } else {
            decoded.push_back(static_cast<char>(ch));
        }
    }
    return Store(b, decoded, out);
}

// A literal string past its first run (bytes c.pos to `runEnd`, then a byte that needs a look):
// escapes, nested parentheses and line ends decoded into b.scratch, then into the arena. Every
// step writes its run and at most one byte more, so the buffer grows ahead of each.
bool ReadEscapedString(Cursor& c, Builder& b, size_t runEnd, std::string_view& out) {
    const char* const data = c.data.data();
    const size_t size = c.data.size();
    std::string& text = b.scratch;
    size_t n = 0;
    size_t pos = c.pos;
    int depth = 1;
    for (;;) {
        const size_t run = runEnd - pos;
        if (text.size() < n + run + 1) text.resize(std::max(n + run + 1, text.size() * 2));
        char* const w = &text[0];
        std::memcpy(w + n, data + pos, run);
        n += run;
        pos = runEnd;
        if (pos >= size) break;
        const char ch = data[pos++];
        if (ch == '\\') {
            if (pos >= size) break;
            const char e = data[pos++];
            switch (e) {
                case 'n': w[n++] = '\n'; break;
                case 'r': w[n++] = '\r'; break;
                case 't': w[n++] = '\t'; break;
                case 'b': w[n++] = '\b'; break;
                case 'f': w[n++] = '\f'; break;
                case '\r':  // a line continuation
                    if (pos < size && data[pos] == '\n') pos++;
                    break;
                case '\n': break;
                default:
                    if (e >= '0' && e <= '7') {
                        // Up to two more octal digits.
                        unsigned value = static_cast<unsigned>(e - '0');
                        unsigned d;
                        if (pos < size && (d = static_cast<unsigned>(static_cast<unsigned char>(data[pos])) - '0') < 8) {
                            value = value * 8 + d;
                            pos++;
                            if (pos < size &&
                                (d = static_cast<unsigned>(static_cast<unsigned char>(data[pos])) - '0') < 8) {
                                value = value * 8 + d;
                                pos++;
                            }
                        }
                        w[n++] = static_cast<char>(value & 0xFF);
                    } else {
                        w[n++] = e;  // \( \) \\ and an unknown escape: the character itself
                    }
                    break;
            }
        } else if (ch == '(') {
            depth++;
            w[n++] = ch;
        } else if (ch == ')') {
            if (--depth == 0) {
                c.pos = pos;
                return Store(b, std::string_view(w, n), out);
            }
            w[n++] = ch;
        } else {  // '\r': an end of line in a string is a line feed
            w[n++] = '\n';
            if (pos < size && data[pos] == '\n') pos++;
        }
        runEnd = LiteralRunEnd(data, pos, size);
    }
    c.pos = pos;
    return false;
}

} // namespace

bool ReadName(Cursor& c, Builder& b, std::string_view& out) {
    c.pos++;  // '/'
    // A #xx escape is three regular bytes: the name ends where they do.
    const std::string_view run = ReadToken(c);
    return run.find('#') == std::string_view::npos ? Keep(b, run, out) : DecodeName(b, run, out);
}

bool ReadLiteralString(Cursor& c, Builder& b, std::string_view& out) {
    c.pos++;  // '('
    const size_t size = c.data.size();
    // Most strings hold no escape, nested parenthesis or line end before their closing one: the
    // bytes up to it, read at once.
    const size_t end = LiteralRunEnd(c.data.data(), c.pos, size);
    if (end < size && c.data[end] == ')') {
        const std::string_view run = c.data.substr(c.pos, end - c.pos);
        c.pos = end + 1;
        return Keep(b, run, out);
    }
    return ReadEscapedString(c, b, end, out);
}

bool ReadHexString(Cursor& c, Builder& b, std::string_view& out) {
    const size_t first = c.pos + 1;  // after '<'
    // The closing '>' found first; the cursor goes as far as was looked, also when this fails.
    const size_t end = c.data.find('>', first);
    c.pos = end == std::string_view::npos ? c.data.size() : end + 1;
    if (end == std::string_view::npos) return false;
    std::string& decoded = b.scratch;
    decoded.clear();
    int high = -1;
    for (size_t i = first; i < end; i++) {
        const unsigned char ch = static_cast<unsigned char>(c.data[i]);
        if (IsWhite(ch)) continue;
        const int digit = HexDigit(ch);
        if (digit < 0) return false;
        if (high < 0) {
            high = digit;
        } else {
            decoded.push_back(static_cast<char>(high << 4 | digit));
            high = -1;
        }
    }
    // An odd last digit is its byte's high half.
    if (high >= 0) decoded.push_back(static_cast<char>(high << 4));
    return Store(b, decoded, out);
}

namespace {

// How far a reference may reach after its number. Bounded, as what is read ahead is not charged: many objects of an object
// stream could begin at one number before a megabyte of blanks.
constexpr size_t kReferenceWindow = 256;

// "n g R" after the Int `out` (all digits, at most UINT32_MAX): read ahead, the cursor and `out`
// moved to the reference only when it is one.
void ReadReference(Cursor& c, PdfValue& out) {
    Cursor ahead{c.data.substr(0, c.pos + std::min(kReferenceWindow, c.data.size() - c.pos)), c.pos};
    SkipSpace(ahead);
    const std::string_view generation = ReadToken(ahead);
    if (!AllDigits(generation) || generation.size() > 5) return;
    uint32_t gen = 0;
    for (char g : generation) gen = gen * 10 + static_cast<uint32_t>(g - '0');
    SkipSpace(ahead);
    if (gen > 65535 || ReadToken(ahead) != "R") return;
    const uint32_t num = static_cast<uint32_t>(out.integer);
    out = PdfValue();
    out.type = PdfValue::Type::Ref;
    out.refNum = num;
    out.refGen = static_cast<uint16_t>(gen);
    c.pos = ahead.pos;
}

// The items or entries of the arrays and dictionaries that are being read, one in another: a byte of a file may be an item,
// which takes 32.
constexpr size_t kMaxStacked = size_t(1) << 20;

// The items of `stack` from `base` on, copied to the arena as the value `out` of `type`, and taken off the stack. False when
// the array or dictionary did not end (`ok`) or the arena cannot hold it.
template <typename Item>
bool Finish(std::vector<Item>& stack, size_t base, bool ok, Builder& b, PdfValue::Type type, PdfValue& out) {
    const size_t n = stack.size() - base;
    Item* items = nullptr;
    ok = b.arena.Charge(n) && ok;
    if (ok && n > 0) {
        items = static_cast<Item*>(b.arena.Allocate(n * sizeof(Item)));
        if (items) std::memcpy(static_cast<void*>(items), stack.data() + base, n * sizeof(Item));
        ok = items != nullptr;
    }
    stack.erase(stack.begin() + static_cast<std::ptrdiff_t>(base), stack.end());  // resize would bring code to grow it
    if (!ok) return false;
    out = PdfValue();
    out.type = type;
    out.count = static_cast<uint32_t>(n);
    out.data = items;
    return true;
}

// The array at the cursor ('['), read on the builder's stack above what the values around it hold there.
bool ParseArray(Cursor& c, int depth, Builder& b, PdfValue& out) {
    c.pos++;
    const size_t base = b.items.size();
    bool ok = false;
    for (;;) {
        if (b.items.size() >= kMaxStacked) return b.arena.GiveUp();
        SkipSpace(c);
        if (c.Peek() == ']') {
            c.pos++;
            ok = true;
            break;
        }
        PdfValue item;
        if (!ParseValue(c, depth + 1, b, item)) break;
        b.items.push_back(item);
    }
    return Finish(b.items, base, ok, b, PdfValue::Type::Array, out);
}

// The dictionary at the cursor ("<<"), read like an array.
bool ParseDict(Cursor& c, int depth, Builder& b, PdfValue& out) {
    c.pos += 2;
    const size_t base = b.entries.size();
    bool ok = false;
    const auto ends = [&] { return c.Peek() == '>' && c.Peek(1) == '>'; };
    for (;;) {
        if (b.entries.size() >= kMaxStacked) return b.arena.GiveUp();
        SkipSpace(c);
        if (ends()) {
            c.pos += 2;
            ok = true;
            break;
        }
        PdfDictEntry entry;
        if (c.Peek() != '/' || !ReadName(c, b, entry.key)) break;
        SkipSpace(c);
        if (ends()) continue;  // a key without a value
        if (!ParseValue(c, depth + 1, b, entry.value)) break;
        b.entries.push_back(entry);
    }
    return Finish(b.entries, base, ok, b, PdfValue::Type::Dict, out);
}

} // namespace

bool ParseValue(Cursor& c, int depth, Builder& b, PdfValue& out) {
    const unsigned char ch = c.Peek();
    const bool dictionary = ch == '<' && c.Peek(1) == '<';
    if (dictionary || ch == '[') {
        return depth < kMaxDepth && (dictionary ? ParseDict(c, depth, b, out) : ParseArray(c, depth, b, out));
    }
    if (ch == '/' || ch == '(' || ch == '<') {
        std::string_view text;
        const bool read = ch == '/' ? ReadName(c, b, text)
                          : ch == '(' ? ReadLiteralString(c, b, text)
                                      : ReadHexString(c, b, text);
        if (!read) return false;
        out = PdfValue();
        out.type = ch == '/' ? PdfValue::Type::Name : PdfValue::Type::String;
        out.count = static_cast<uint32_t>(text.size());
        out.data = text.data();
        return true;
    }
    const std::string_view token = ReadToken(c);  // empty at a stray delimiter and at the end
    if (token == "null") {
        out = PdfValue();
        return true;
    }
    if (token == "true" || token == "false") {
        out = PdfValue();
        out.type = PdfValue::Type::Bool;
        out.boolean = token == "true";
        return true;
    }
    if (!ParseNumber(token, out)) return false;
    if (out.type == PdfValue::Type::Int && AllDigits(token) && out.integer <= UINT32_MAX) ReadReference(c, out);
    return true;
}

} // namespace Syntax
} // namespace RayoPdf
