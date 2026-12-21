// SPDX-License-Identifier: Apache-2.0

#include "xml_text.h"

#include "../common/text_utils.h"

#include <algorithm>
#include <charconv>

#if defined(__SSE2__) && (defined(__GNUC__) || defined(__clang__))
#include <emmintrin.h>
#define RAYOMD_XML_TEXT_SSE2 1
#endif

namespace TinyPdf::Internal {
namespace {

#if RAYOMD_XML_TEXT_SSE2
// How many bytes from `p` AppendXmlText may copy as they are, 16 a step: printable ASCII but
// & < > (and " in an attribute). It stops at the step holding another byte, at that byte, or
// before the last bytes that make no full step.
size_t PlainAsciiRun(const unsigned char* p, size_t size, bool attribute) {
    const __m128i space = _mm_set1_epi8(0x20);
    const __m128i del = _mm_set1_epi8(0x7F);
    const __m128i amp = _mm_set1_epi8('&');
    const __m128i lt = _mm_set1_epi8('<');
    const __m128i gt = _mm_set1_epi8('>');
    const __m128i quote = _mm_set1_epi8(attribute ? '"' : '&');
    size_t at = 0;
    for (; at + 16 <= size; at += 16) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + at));
        // Signed: bytes from 0x80 are below the space too.
        const __m128i other = _mm_or_si128(_mm_cmplt_epi8(v, space), _mm_cmpeq_epi8(v, del));
        const __m128i markup = _mm_or_si128(_mm_or_si128(_mm_cmpeq_epi8(v, amp), _mm_cmpeq_epi8(v, quote)),
                                            _mm_or_si128(_mm_cmpeq_epi8(v, lt), _mm_cmpeq_epi8(v, gt)));
        const unsigned mask = static_cast<unsigned>(_mm_movemask_epi8(_mm_or_si128(other, markup)));
        if (mask != 0) return at + static_cast<size_t>(__builtin_ctz(mask));
    }
    return at;
}
#endif

// `text` escaped (AppendXmlText) into `sink`, a string (StringSink) or an XmlTail: runs of bytes
// kept as they are copied whole, an entity or U+FFFD between them.
template <class Sink>
void EscapeXmlText(Sink& sink, std::string_view text, bool attribute) {
    const auto* p = reinterpret_cast<const unsigned char*>(text.data());
    const size_t size = text.size();
    size_t copied = 0;
    size_t at = 0;
    while (at < size) {
#if RAYOMD_XML_TEXT_SSE2
        if (size - at >= 16) {
            at += PlainAsciiRun(p + at, size - at, attribute);
            if (at == size) break;
        }
#endif
        const unsigned char c = p[at];
        if (c >= 0x20 && c < 0x7F) {
            if (c == '&' || c == '<' || c == '>' || (attribute && c == '"')) {
                static constexpr char kEntities[][7] = { "&amp;", "&lt;", "&gt;", "&quot;" };
                static constexpr uint8_t kEntityBytes[] = { 5, 4, 4, 6 };
                const int entity = c == '&' ? 0 : c == '<' ? 1 : c == '>' ? 2 : 3;
                sink.Bytes(text.data() + copied, at - copied);
                sink.Bytes(kEntities[entity], kEntityBytes[entity]);
                copied = ++at;
            } else {
                at++;
            }
            continue;
        }
        if (c == '\t' || c == '\n' || c == '\r') {
            at++;
            continue;
        }
        if (c < 0x80) {   // other controls, DEL
            sink.Bytes(text.data() + copied, at - copied);
            copied = ++at;
            continue;
        }
        uint32_t codePoint = 0;
        size_t length = 0;
        if (!RayoMd::Text::DecodeUtf8(text, at, codePoint, length)) length = 0;
        if (length != 0 && codePoint > 0x9F && codePoint != 0xFFFE && codePoint != 0xFFFF) {
            at += length;
            continue;
        }
        sink.Bytes(text.data() + copied, at - copied);
        if (length == 0) {
            sink.Bytes("\xEF\xBF\xBD", 3);
            at++;
        } else {
            at += length;   // a C1 control or a noncharacter XML forbids
        }
        copied = at;
    }
    sink.Bytes(text.data() + copied, size - copied);
}

// AppendXmlText's sink: std::string's append, as the EPUB's writing of a chapter wants (an XmlTail
// there cost its builds up to 0.9 % more instructions).
struct StringSink {
    std::string& out;
    void Bytes(const char* bytes, size_t size) { out.append(bytes, size); }
};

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

void XmlTail::Unsigned(uint64_t value) {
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
    Bytes(at, static_cast<size_t>(buffer + sizeof(buffer) - at));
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

void XmlTail::Text(std::string_view text, bool attribute) {
    EscapeXmlText(*this, text, attribute);
}

void AppendXmlText(std::string& out, std::string_view text, bool attribute) {
    StringSink sink{ out };
    EscapeXmlText(sink, text, attribute);
}

void AppendUnsigned(std::string& out, uint64_t value, int width) {
    char buffer[24];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    const int length = static_cast<int>(result.ptr - buffer);
    for (int pad = length; pad < width; pad++) out += '0';
    out.append(buffer, static_cast<size_t>(length));
}

} // namespace TinyPdf::Internal
