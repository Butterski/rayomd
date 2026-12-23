// SPDX-License-Identifier: Apache-2.0

#include "xml_text.h"

#include "../common/text_utils.h"

#include <algorithm>

#if defined(__SSE2__) && (defined(__GNUC__) || defined(__clang__))
#include <emmintrin.h>
#define RAYOMD_XML_TEXT_SSE2 1
#endif

namespace TinyPdf::Internal {
namespace {

// What a step of XmlTail::Put stops at: with `Markdown` what may start inline Markdown too. `Break`
// stops at what Text does, and ends at a tab, LF or CR.
enum class Stops : uint8_t { Text, Attribute, Markdown, Break };

#if RAYOMD_XML_TEXT_SSE2
constexpr size_t kStep = sizeof(__m128i);

// `left` bytes, 1 to 15, then zeros: read as two words that overlap, never past the text.
inline __m128i LoadTail(const unsigned char* p, size_t left) {
    if (left >= 8) {
        uint64_t low, high;
        std::memcpy(&low, p, 8);
        std::memcpy(&high, p + left - 8, 8);
        return _mm_set_epi64x(static_cast<long long>(high >> 8 * (15 - left) >> 8), static_cast<long long>(low));
    }
    uint64_t bytes;
    if (left >= 4) {
        uint32_t low, high;
        std::memcpy(&low, p, 4);
        std::memcpy(&high, p + left - 4, 4);
        bytes = low | static_cast<uint64_t>(high) << 8 * (left - 4);
    } else {
        bytes = p[0] | static_cast<uint64_t>(p[left / 2]) << 8 * (left / 2) | static_cast<uint64_t>(p[left - 1]) << 8 * (left - 1);
    }
    return _mm_set_epi64x(0, static_cast<long long>(bytes));
}

// Copies the first kStep of `left` bytes at `p` to `to`, which has room for a whole step, and
// returns a bit for each that Put must look at: controls, DEL and bytes from 0x80, & < > and " in an
// attribute; for Markdown the ranges : to @, [ to ` and { to DEL, with ! $ & and *.
template <Stops kStops>
RAYOMD_HOT_INLINE unsigned Step(const unsigned char* p, size_t left, char* to) {
    const __m128i v = left >= kStep ? _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)) : LoadTail(p, left);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(to), v);
    const auto is = [&v](char c) { return _mm_cmpeq_epi8(v, _mm_set1_epi8(c)); };
    // The `count` characters from `first`: moved to the lowest a signed byte has.
    const auto range = [&v](int first, int count) {
        return _mm_cmplt_epi8(_mm_add_epi8(v, _mm_set1_epi8(static_cast<char>(0x80 - first))),
                              _mm_set1_epi8(static_cast<char>(-0x80 + count)));
    };
    __m128i stops = _mm_or_si128(_mm_cmplt_epi8(v, _mm_set1_epi8(0x20)), is('&'));   // signed: from 0x80 too
    if (kStops == Stops::Markdown) {
        stops = _mm_or_si128(_mm_or_si128(stops, _mm_cmpgt_epi8(v, _mm_set1_epi8('z'))),
                             _mm_or_si128(range(':', 7), range('[', 6)));
        stops = _mm_or_si128(_mm_or_si128(stops, is('!')), _mm_or_si128(is('$'), is('*')));
    } else {
        stops = _mm_or_si128(_mm_or_si128(stops, is(0x7F)), _mm_or_si128(is('<'), is('>')));
        if (kStops == Stops::Attribute) stops = _mm_or_si128(stops, is('"'));
    }
    const unsigned mask = static_cast<unsigned>(_mm_movemask_epi8(stops));
    return left >= kStep ? mask : mask & ((1u << left) - 1);
}
#else
constexpr size_t kStep = 16;

template <Stops kStops>
RAYOMD_HOT_INLINE unsigned Step(const unsigned char* p, size_t left, char* to) {
    unsigned mask = 0;
    for (size_t at = 0; at < std::min(left, kStep); at++) {
        const unsigned char c = p[at];
        to[at] = static_cast<char>(c);
        bool stop = c < 0x20 || c > 0x7E || c == '&' || c == '<' || c == '>';
        if (kStops == Stops::Attribute) stop = stop || c == '"';
        if (kStops == Stops::Markdown) stop = stop || std::strchr("!*_~`$[\\:@", c) != nullptr;
        mask |= static_cast<unsigned>(stop) << at;
    }
    return mask;
}
#endif

inline size_t LowestBit(unsigned mask) {
    return RayoMd::Text::Detail::LowestBit(mask);
}

// The end of the run from `at`, a byte from 0x80, of complete UTF-8 sequences that XML keeps as
// they are: those DecodeUtf8 accepts (no overlong form, surrogate or code point past U+10FFFF) of
// code points above U+009F but U+FFFE and U+FFFF. `at` itself where the first is not one. A
// character a few compares, where DecodeUtf8 and a vector step for the ASCII after it took 60
// instructions a CJK character.
size_t KeptUtf8Run(const unsigned char* p, size_t at, size_t size) {
    while (at < size) {
        const unsigned lead = p[at];
        if (lead < 0xC2 || lead > 0xF4) break;   // ASCII, a continuation byte, an overlong or invalid lead
        if (lead < 0xE0) {
            if (size - at < 2) break;
            const unsigned c1 = p[at + 1];
            if ((c1 & 0xC0) != 0x80 || (lead == 0xC2 && c1 < 0xA0)) break;   // U+0080..U+009F: C1 controls
            at += 2;
        } else if (lead < 0xF0) {
            if (size - at < 3) break;
            const unsigned c1 = p[at + 1];
            const unsigned c2 = p[at + 2];
            if ((c1 & 0xC0) != 0x80 || (c2 & 0xC0) != 0x80 || (lead == 0xE0 && c1 < 0xA0) ||
                (lead == 0xED && c1 >= 0xA0) || (lead == 0xEF && c1 == 0xBF && c2 >= 0xBE)) {
                break;   // overlong, a surrogate, U+FFFE or U+FFFF
            }
            at += 3;
        } else {
            if (size - at < 4) break;
            const unsigned c1 = p[at + 1];
            if ((c1 & 0xC0) != 0x80 || (p[at + 2] & 0xC0) != 0x80 || (p[at + 3] & 0xC0) != 0x80 ||
                (lead == 0xF0 && c1 < 0x90) || (lead == 0xF4 && c1 >= 0x90)) {
                break;   // overlong, or past U+10FFFF
            }
            at += 4;
        }
    }
    return at;
}

} // namespace

XmlTail::~XmlTail() {
    const size_t size = static_cast<size_t>(cursor_ - out_.data());
#ifdef RAYOMD_STRING_SET_LENGTH
    SetStringLength(out_, size);
#else
    out_.resize(size);
#endif
}

void XmlTail::Grow(size_t size) {
    const size_t at = static_cast<size_t>(cursor_ - out_.data());
#ifdef RAYOMD_STRING_SET_LENGTH
    SetStringLength(out_, at);
    out_.reserve(at + size);   // twice the capacity at least: libstdc++'s _M_create
    end_ = out_.data() + out_.capacity();
#else
    out_.resize(at + std::max<size_t>(size, 256));
    end_ = out_.data() + out_.size();
#endif
    cursor_ = out_.data() + at;
}

void XmlTail::Unsigned(uint64_t value, int width) {
    char buffer[20];
    char* at = buffer + sizeof(buffer);
    for (; value > UINT32_MAX; value /= 10) *--at = static_cast<char>('0' + value % 10);
    // Below 2^32 a digit takes a multiply: (n * 0xCCCCCCCD) >> 35 is n / 10 for every 32-bit n.
    uint32_t small = static_cast<uint32_t>(value);
    do {
        const uint32_t tenth = static_cast<uint32_t>((uint64_t(small) * 0xCCCCCCCDu) >> 35);
        *--at = static_cast<char>('0' + (small - tenth * 10));
        small = tenth;
    } while (small != 0);
    const size_t digits = static_cast<size_t>(buffer + sizeof(buffer) - at);
    for (int pad = static_cast<int>(digits); pad < width; pad++) Byte('0');
    Bytes(at, digits);
}

void XmlTail::Int(int64_t value) {
    if (value < 0) Byte('-');
    Unsigned(value < 0 ? 0 - static_cast<uint64_t>(value) : static_cast<uint64_t>(value));
}

void XmlTail::Hex(uint32_t rgb) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    Room(6);
    for (int shift = 20; shift >= 0; shift -= 4) *cursor_++ = kHex[(rgb >> shift) & 15];
}

// `text` escaped, a step at a time: each is stored whole where the text goes on, and kept up to the
// first byte that is not written as it is. The bytes of `text` written: all, but for Markdown those
// before one that may start inline Markdown, and for Break those before a tab, LF or CR.
template <int kMode>
size_t XmlTail::Put(std::string_view text) {
    constexpr Stops kStops = static_cast<Stops>(kMode);
    const auto* p = reinterpret_cast<const unsigned char*>(text.data());
    const auto* const end = p + text.size();
    Room(text.size() + kStep);   // and again after what is longer than its source
    while (p != end) {
        const size_t left = static_cast<size_t>(end - p);
        unsigned mask = Step<kStops>(p, left, cursor_);
        for (;;) {
            if (mask == 0) {
                const size_t kept = std::min(left, kStep);
                cursor_ += kept;
                p += kept;
                break;
            }
            const size_t at = LowestBit(mask);
            const unsigned char c = p[at];
            size_t kept = at;   // what of the step is written as it is, up to here
            if (c >= 0x80) {
                kept = KeptUtf8Run(p, at, left);
            } else if (c == '\n' || c == '\t' || c == '\r') {
                if (kStops == Stops::Break) {
                    cursor_ += at;
                    return text.size() - left + at;
                }
                kept = at + 1;
            } else if (kStops == Stops::Markdown && c >= 0x20 && c != '>' && c != 0x7F) {
                const unsigned char next = left > at + 1 ? p[at + 1] : 0;
                const bool plain = c == '!' ? next != '[' : c == ':' ? next != '/'
                    : c == ';' || c == '=' || c == '?' || c == ']' || c == '^' || (c >= '{' && c <= '}');
                if (!plain) {
                    cursor_ += at;
                    return text.size() - left + at;
                }
                kept = at + 1;
            }
            if (kept != at) {
                if (kept < std::min(left, kStep)) {
                    mask &= ~0u << kept;
                    continue;
                }
                if (kept > kStep) std::memcpy(cursor_ + kStep, p + kStep, kept - kStep);
                cursor_ += kept;
                p += kept;
                break;
            }
            // Written otherwise or left out: an entity; a byte that starts no UTF-8 sequence as
            // U+FFFD; nothing for controls, DEL, U+FFFE and U+FFFF.
            cursor_ += at;
            p += at + 1;
            if (c == '&') Lit("&amp;");
            else if (c == '<') Lit("&lt;");
            else if (c == '>') Lit("&gt;");
            else if (c == '"') Lit("&quot;");
            else if (c >= 0x80) {
                uint32_t codePoint = 0;
                size_t length = 0;
                const std::string_view rest(reinterpret_cast<const char*>(p - 1), left - at);
                if (RayoMd::Text::DecodeUtf8(rest, 0, codePoint, length)) p += length - 1;
                else Lit("\xEF\xBF\xBD");
            }
            Room(static_cast<size_t>(end - p) + kStep);
            break;
        }
    }
    return text.size();
}

void XmlTail::Text(std::string_view text, bool attribute) {
    if (attribute) Put<static_cast<int>(Stops::Attribute)>(text);
    else Put<static_cast<int>(Stops::Text)>(text);
}

size_t XmlTail::TextToBreak(std::string_view text) {
    return Put<static_cast<int>(Stops::Break)>(text);
}

size_t XmlTail::PlainText(std::string_view text) {
    const size_t start = Size();
    size_t taken = Put<static_cast<int>(Stops::Markdown)>(text);
    if (taken == text.size()) return taken;
    // Back to the last space, in the text and in what it became: nothing else is written as one.
    while (taken > 0 && text[taken - 1] != ' ') taken--;
    if (taken == 0) {
        Cut(start);
        return 0;
    }
    while (cursor_[-1] != ' ') cursor_--;
    cursor_--;
    return taken - 1;
}

void AppendXmlText(std::string& out, std::string_view text, bool attribute) {
    XmlTail(out).Text(text, attribute);
}

void AppendUnsigned(std::string& out, uint64_t value, int width) {
    XmlTail tail(out);
    tail.Unsigned(value, width);
}

} // namespace TinyPdf::Internal
