// SPDX-License-Identifier: Apache-2.0

#include "export_shared.h"

#include "file_identifier.h"
#include "helper_pool.h"
#include "math_plain.h"
#include "packed_parts.h"
#include "part_deflate.h"
#include "rayomd_pdf_source.h"
#include "xml_check.h"
#include "../common/crc32.h"
#include "../common/exact_math.h"
#include "../common/string_growth.h"
#include "../common/text_utils.h"
#include "../common/thread_object.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>

namespace TinyPdf::Internal {

// ---- colours ----------------------------------------------------------------------------------
void AppendColor(std::string& out, uint32_t rgb) {
    char text[7] = { '#' };
    for (int digit = 0; digit < 6; digit++) text[1 + digit] = "0123456789abcdef"[rgb >> (20 - 4 * digit) & 15];
    out.append(text, sizeof(text));
}

void AppendHexColor(std::string& out, uint32_t rgb) {
    XmlTail(out).Hex(rgb);
}

namespace {

bool IsHexDigit(char c) {
    return (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'f');
}

uint32_t HexValue(const char* digits, size_t count) {
    uint32_t value = 0;
    for (size_t k = 0; k < count; k++) {
        const char c = digits[k];
        value = value * 16 + static_cast<uint32_t>(c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10);
    }
    return value;
}

} // namespace

std::string GreySvgColors(const std::string& svg) {
    std::string out;
    out.reserve(svg.size());
    bool inTag = false;
    char quote = 0;
    for (size_t at = 0; at < svg.size(); at++) {
        const char c = svg[at];
        if (quote != 0 && c == '#') {
            size_t digits = 0;
            while (at + 1 + digits < svg.size() && digits < 7 && IsHexDigit(svg[at + 1 + digits])) digits++;
            if (digits == 6 || digits == 3) {
                uint32_t rgb = HexValue(svg.data() + at + 1, digits);
                if (digits == 3) {
                    rgb = ((rgb >> 8) & 15) * 0x110000 + ((rgb >> 4) & 15) * 0x1100 + (rgb & 15) * 0x11;
                }
                AppendColor(out, Grey(rgb));
                at += digits;
                continue;
            }
        }
        out += c;
        if (!inTag) {
            if (c == '<') inTag = true;
        } else if (quote != 0) {
            if (c == quote) quote = 0;
        } else if (c == '"' || c == '\'') {
            quote = c;
        } else if (c == '>') {
            inTag = false;
        }
    }
    return out;
}

// ---- text -------------------------------------------------------------------------------------
std::string HeadingText(const Block& block) {
    return block.hasMath ? PlainText(block.text) : block.text;
}

bool HasText(std::string_view text) {
    std::string written;
    AppendXmlText(written, text);
    return written.find_first_not_of(" \t\r\n") != std::string::npos;
}

bool FirstHeading(const std::vector<Block>& blocks, std::string& out) {
    for (const Block& block : blocks) {
        if (block.type == BlockType::Heading && !block.text.empty()) {
            out = HeadingText(block);
            if (!out.empty()) return true;
        }
        if (FirstHeading(block.children, out)) return true;
    }
    return false;
}

size_t NoteMarkNumber(std::string_view segment) {
    if (segment.size() < 2 || segment.size() > 10 || segment[0] != kNoteMark) return 0;
    size_t number = 0;
    for (size_t at = 1; at < segment.size(); at++) {
        if (segment[at] < '0' || segment[at] > '9') return 0;
        number = number * 10 + static_cast<size_t>(segment[at] - '0');
    }
    return number;
}

uint32_t FormulaColor(uint32_t rgb) {
    return (rgb >> 16) < 0x20 && (rgb >> 8 & 255) < 0x20 && (rgb & 255) < 0x20 ? 0 : rgb;
}

double NumberRoom(const std::vector<Block>& blocks, size_t begin, size_t end, const PdfOptions& options, double size) {
    long long widest = 1;
    for (size_t at = begin; at < end; at++) {
        const long long number = blocks[at].number;
        widest = std::max(widest, number < 0 ? -10 * number : number);   // a sign for a digit
    }
    int digits = 0;
    for (; widest != 0; widest /= 10) digits++;
    // Arial's digits, half as wide its full stop and its blank; in a theme's font, which may have wider ones, some more.
    return size * (options.theme.fontPath.empty() ? 0.556 : 0.64) * (digits + 1);
}

size_t TextBreak(std::string_view text, size_t from, bool blank) {
    const char* const p = text.data();
    const size_t size = text.size();
    const auto breaks = [](char c) { return c == '\t' || c == '\n' || c == '\r'; };
    if (from >= size || breaks(p[from]) || (blank && p[from] == ' ')) return from;
    size_t at = from + 1;
#if RAYOMD_TEXT_SSE2
    // The bytes of `v` that break the text, `before` the bytes one before them.
    const auto broken = [](__m128i v, __m128i before) RAYOMD_HOT_LAMBDA {
        const __m128i space = _mm_set1_epi8(' ');
        const __m128i blanks = _mm_and_si128(_mm_cmpeq_epi8(v, space), _mm_cmpeq_epi8(before, space));
        const __m128i controls = _mm_or_si128(_mm_cmpeq_epi8(v, _mm_set1_epi8('\t')), _mm_cmpeq_epi8(v, _mm_set1_epi8('\n')));
        return static_cast<unsigned>(_mm_movemask_epi8(_mm_or_si128(_mm_or_si128(controls, _mm_cmpeq_epi8(v, _mm_set1_epi8('\r'))), blanks)));
    };
    if (size - from > 16) {
        while (at < size) {   // the last sixteen once more for what is left
            const size_t start = at + 16 <= size ? at : size - 16;
            const unsigned hits = broken(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p + start)),
                                         _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + start - 1))) >> (at - start);
            if (hits != 0) return at + RayoMd::Text::Detail::LowestBit(hits);
            at = start + 16;
        }
        return size;
    }
    if (size - from > 8) {
        while (at < size) {
            const size_t start = at + 8 <= size ? at : size - 8;
            const unsigned hits = (broken(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(p + start)),
                                          _mm_loadl_epi64(reinterpret_cast<const __m128i*>(p + start - 1))) & 255) >> (at - start);
            if (hits != 0) return at + RayoMd::Text::Detail::LowestBit(hits);
            at = start + 8;
        }
        return size;
    }
#endif
    while (at < size && !breaks(p[at]) && !(p[at] == ' ' && p[at - 1] == ' ')) at++;
    return at;
}

std::string_view FlowingText(std::string_view text, bool& blank, std::string& scratch) {
    if (blank) {
        while (!text.empty() && (text[0] == ' ' || text[0] == '\t' || text[0] == '\r')) text.remove_prefix(1);
    }
    if (text.empty()) return text;
    if (TextBreak(text, 0, false) == text.size()) {
        blank = text.back() == ' ';
        return text;
    }
    scratch.clear();
    blank = false;
    for (size_t at = 0; at < text.size();) {
        const size_t stop = TextBreak(text, at, blank);
        if (stop > at) {
            scratch.append(text.data() + at, stop - at);
            blank = text[stop - 1] == ' ';
            at = stop;
            continue;
        }
        if (text[at] == '\n') scratch += '\n';
        else if (!blank) scratch += ' ';
        blank = true;
        at++;
    }
    return scratch;
}

std::string_view CodeText(const Block& block, std::string& scratch) {
    std::string_view text(block.text);
    if (text.size() >= 3 && std::memcmp(text.data(), "\xEF\xBB\xBF", 3) == 0) text.remove_prefix(3);
    size_t crlf = text.find("\r\n");
    if (crlf != std::string_view::npos) {
        scratch.clear();
        size_t from = 0;
        do {
            scratch.append(text.data() + from, crlf - from);
            from = crlf + 1;
            crlf = text.find("\r\n", from);
        } while (crlf != std::string_view::npos);
        scratch.append(text.data() + from, text.size() - from);
        text = scratch;
    }
    if (!text.empty() && text.back() == '\n') text.remove_suffix(1);
    return text;
}

std::string_view NoteBody(const Block& note, size_t number) {
    char buffer[20];
    const std::string_view digits = Decimal(buffer, number);
    const size_t prefix = digits.size() * 2 + 8;   // "[" N ".](#^r" N ")"
    std::string_view text = note.text;
    if (text.size() < prefix || text[0] != '[' || text.compare(1, digits.size(), digits) != 0 ||
        text.compare(1 + digits.size(), 6, ".](#^r") != 0 || text.compare(7 + digits.size(), digits.size(), digits) != 0 ||
        text[prefix - 1] != ')') {
        return text;
    }
    text.remove_prefix(prefix);
    if (!text.empty() && text[0] == ' ') text.remove_prefix(1);
    return text;
}

// ---- links ------------------------------------------------------------------------------------
bool HasScheme(std::string_view url) {
    if (url.empty() || !((url[0] | 0x20) >= 'a' && (url[0] | 0x20) <= 'z')) return false;
    for (size_t at = 1; at < url.size(); at++) {
        const char c = url[at];
        if (c == ':') return true;
        const char lower = static_cast<char>(c | 0x20);
        if (!((lower >= 'a' && lower <= 'z') || (c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.')) return false;
    }
    return false;
}

namespace {

// Where a URL's authority ("https://host:port") ends: at its path, query or fragment; 0 for a URL
// without one ("mailto:", "urn:").
size_t AuthorityEnd(std::string_view url) {
    const size_t colon = url.find(':');
    if (colon == std::string_view::npos || url.compare(colon + 1, 2, "//") != 0) return 0;
    const size_t end = RayoMd::Text::FindAny(url, colon + 3, '/', '?', '#');
    return end == std::string_view::npos ? url.size() : end;
}

// Whether a URL's scheme is one the URL standard calls special, whose URLs need a host ("file:"
// aside, which no link keeps).
bool SpecialScheme(std::string_view url) {
    const std::string_view scheme = url.substr(0, url.find(':'));
    for (const std::string_view special : { "http", "https", "ftp", "ws", "wss" }) {
        if (scheme.size() != special.size()) continue;
        size_t at = 0;
        while (at < scheme.size() && (scheme[at] | 0x20) == special[at]) at++;
        if (at == scheme.size()) return true;
    }
    return false;
}

// What AppendExternalUrl does with a byte of a URL, and which bytes no host holds: one table look-up
// a byte, where a host's bytes each took a strchr and a URL's a dozen compares and a push_back.
enum UrlByte : uint8_t { kUrlKeep, kUrlEncode, kUrlPercent, kUrlHash, kUrlBracket, kUrlAmpersand };
struct UrlBytes {
    uint8_t kind[256] = {};
    bool notInHost[256] = {};
    constexpr UrlBytes() {
        for (unsigned c = 0; c < 256; c++) {
            const bool control = c <= 0x20 || c >= 0x7F;
            kind[c] = control || c == '"' || c == '<' || c == '>' || c == '\\' || c == '^' || c == '`' || c == '{' ||
                    c == '|' || c == '}'
                ? kUrlEncode
                : c == '%' ? kUrlPercent
                : c == '#' ? kUrlHash
                : c == '[' || c == ']' ? kUrlBracket
                : c == '&' ? kUrlAmpersand
                : kUrlKeep;
            notInHost[c] = c <= 0x20 || c == 0x7F || c == '<' || c == '>' || c == '[' || c == ']' || c == '\\' ||
                c == '^' || c == '|' || c == '"' || c == '`' || c == '{' || c == '}';
        }
    }
};
constexpr UrlBytes kUrlBytes;

// Whether `text` is an IPv6 address: eight groups of up to four hex digits, "::" once for one group of
// zeros or more, the last two perhaps as an IPv4 address.
bool Ipv6Address(std::string_view text) {
    int groups = 0;
    bool gap = false;
    size_t at = 0;
    if (text.substr(0, 2) == "::") {
        gap = true;
        at = 2;
    }
    while (at < text.size()) {
        const size_t start = at;
        while (at < text.size() && IsHexDigit(text[at])) at++;
        if (at < text.size() && text[at] == '.') {
            int bytes = 0;
            for (at = start;; at++) {
                const size_t digits = at;
                int value = 0;
                for (; at < text.size() && text[at] >= '0' && text[at] <= '9' && at - digits < 3; at++) value = value * 10 + (text[at] - '0');
                if (at == digits || value > 255 || (at - digits > 1 && text[digits] == '0')) return false;
                if (++bytes == 4) break;
                if (at == text.size() || text[at] != '.') return false;
            }
            if (at != text.size()) return false;
            groups += 2;
            break;
        }
        if (at == start || at - start > 4) return false;
        groups++;
        if (at == text.size()) break;
        if (text[at++] != ':') return false;
        if (at < text.size() && text[at] == ':') {
            if (gap) return false;
            gap = true;
            at++;
        } else if (at == text.size()) {
            return false;
        }
    }
    return gap ? groups < 8 : groups == 8;
}

// Whether a special URL's `host` is one: labels between single dots (one more dot may end it), and each
// '%' before two hex digits that stand for a byte a host may hold.
bool UsableHost(std::string_view host) {
    if (host.empty() || host[0] == '.') return false;
    for (size_t at = 0; at < host.size(); at++) {
        if (host[at] == '.' && at + 1 < host.size() && host[at + 1] == '.') return false;
        if (host[at] != '%') continue;
        if (host.size() - at < 3 || !IsHexDigit(host[at + 1]) || !IsHexDigit(host[at + 2])) return false;
        const auto digit = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
        const char byte = static_cast<char>(digit(host[at + 1]) * 16 + digit(host[at + 2]));
        if (kUrlBytes.notInHost[static_cast<unsigned char>(byte)] || std::strchr("%/?#:@", byte) != nullptr) return false;
    }
    return true;
}

} // namespace

bool UsableAuthority(std::string_view url) {
    const size_t end = AuthorityEnd(url);
    const size_t scheme = url.find(':');
    if (end == 0) return !SpecialScheme(url) && scheme + 1 < url.size();   // "http:x", "mailto:"
    const size_t start = scheme + 3;
    std::string_view authority = url.substr(start, end - start);
    const size_t user = authority.rfind('@');
    if (user != std::string_view::npos) {
        if (authority.find('@') != user) return false;
        authority.remove_prefix(user + 1);
    }
    std::string_view port;
    if (!authority.empty() && authority[0] == '[') {
        const size_t close = authority.find(']');
        if (close == std::string_view::npos || !Ipv6Address(authority.substr(1, close - 1))) return false;
        const std::string_view rest = authority.substr(close + 1);
        if (!rest.empty()) {
            if (rest[0] != ':') return false;
            port = rest.substr(1);
        }
    } else {
        const size_t colon = authority.find(':');
        if (colon != std::string_view::npos) port = authority.substr(colon + 1);
        const std::string_view host = authority.substr(0, colon);
        if (SpecialScheme(url) && !UsableHost(host)) return false;
        for (const char c : host)
            if (kUrlBytes.notInHost[static_cast<unsigned char>(c)]) return false;
    }
    unsigned number = 0;
    for (const char c : port) {
        if (c < '0' || c > '9') return false;
        number = number * 10 + static_cast<unsigned>(c - '0');
        if (number > 65535) return false;
    }
    return true;
}

void AppendExternalUrl(std::string& out, std::string_view url) {
    XmlTail w(out);
    AppendExternalUrl(w, url);
}

void AppendExternalUrl(XmlTail& w, std::string_view url) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    const size_t authorityEnd = AuthorityEnd(url);
    bool fragment = false;
    size_t kept = 0;   // where the bytes written as they are begin
    for (size_t at = 0; at < url.size(); at++) {
        const unsigned char c = static_cast<unsigned char>(url[at]);
        const uint8_t kind = kUrlBytes.kind[c];
        if (kind == kUrlKeep) continue;
        // Percent-encoded: what an attribute or a URL may not hold, a '%' not before two hex digits,
        // a '#' after the first and brackets past the authority; '&' as an entity.
        bool encode = kind == kUrlEncode;
        if (kind == kUrlPercent) {
            encode = !(at + 2 < url.size() && IsHexDigit(url[at + 1]) && IsHexDigit(url[at + 2]));
        } else if (kind == kUrlHash) {
            encode = fragment;
            fragment = true;
        } else if (kind == kUrlBracket) {
            encode = at >= authorityEnd;
        }
        if (!encode && kind != kUrlAmpersand) continue;
        w.Bytes(url.data() + kept, at - kept);
        if (encode) {
            const char escaped[3] = { '%', kHex[c >> 4], kHex[c & 15] };
            w.Bytes(escaped, 3);
        } else {
            w.Lit("&amp;");
        }
        kept = at + 1;
    }
    w.Bytes(url.data() + kept, url.size() - kept);
}

size_t ExternalUrlSize(std::string_view url) {
    std::string written;
    AppendExternalUrl(written, url);
    size_t size = written.size();
    for (const char c : url) size -= c == '&' ? 4 : 0;
    return size;
}

// ---- images -----------------------------------------------------------------------------------
const char* ImageType(std::string_view bytes, const char*& extension, bool& stored) {
    stored = true;
    const char* data = bytes.data();
    if (bytes.size() >= 8 && std::memcmp(data, "\x89PNG\r\n\x1a\n", 8) == 0) {
        extension = "png";
        return "image/png";
    }
    if (bytes.size() >= 3 && std::memcmp(data, "\xFF\xD8\xFF", 3) == 0) {
        extension = "jpg";
        return "image/jpeg";
    }
    if (bytes.size() >= 6 && (std::memcmp(data, "GIF87a", 6) == 0 || std::memcmp(data, "GIF89a", 6) == 0)) {
        extension = "gif";
        return "image/gif";
    }
    if (bytes.size() >= 12 && std::memcmp(data, "RIFF", 4) == 0 && std::memcmp(data + 8, "WEBP", 4) == 0) {
        extension = "webp";
        return "image/webp";
    }
    bool svg = false;
    if (XmlWellFormed(bytes, &svg) && svg) {
        extension = "svg";
        stored = false;
        return "image/svg+xml";
    }
    return nullptr;
}

std::string_view ImageFallbackText(const ImageSource& source, const std::string& alt) {
    if (!alt.empty()) return alt;
    if (!source.src.empty()) return source.src;
    return "image";
}

// ---- metadata ---------------------------------------------------------------------------------
namespace {

bool Digits(std::string_view text, size_t at, size_t count, int& value) {
    if (at + count > text.size()) return false;
    value = 0;
    for (size_t k = at; k < at + count; k++) {
        if (text[k] < '0' || text[k] > '9') return false;
        value = value * 10 + (text[k] - '0');
    }
    return true;
}

int DaysInMonth(int year, int month) {
    static constexpr int kDays[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    const bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return month == 2 && leap ? 29 : kDays[month - 1];
}

void AppendDateTime(std::string& out, int year, int month, int day, int hour, int minute, int second) {
    AppendUnsigned(out, static_cast<uint64_t>(year), 4);
    out += '-';
    AppendUnsigned(out, static_cast<uint64_t>(month), 2);
    out += '-';
    AppendUnsigned(out, static_cast<uint64_t>(day), 2);
    out += 'T';
    AppendUnsigned(out, static_cast<uint64_t>(hour), 2);
    out += ':';
    AppendUnsigned(out, static_cast<uint64_t>(minute), 2);
    out += ':';
    AppendUnsigned(out, static_cast<uint64_t>(second), 2);
    out += 'Z';
}

// The front matter's date when it reads as YYYY-MM-DD[THH:MM[:SS]][Z].
bool FrontMatterDate(std::string_view date, std::string& out) {
    int year, month, day, hour = 0, minute = 0, second = 0;
    if (!Digits(date, 0, 4, year) || date.size() < 10 || date[4] != '-' || !Digits(date, 5, 2, month) ||
        date[7] != '-' || !Digits(date, 8, 2, day)) {
        return false;
    }
    size_t at = 10;
    if (at < date.size() && date[at] == 'T') {
        if (!Digits(date, at + 1, 2, hour) || at + 3 >= date.size() || date[at + 3] != ':' ||
            !Digits(date, at + 4, 2, minute)) {
            return false;
        }
        at += 6;
        if (at < date.size() && date[at] == ':') {
            if (!Digits(date, at + 1, 2, second)) return false;
            at += 3;
        }
    }
    if (at < date.size() && date[at] == 'Z') at++;
    if (at != date.size() || year < 1 || month < 1 || month > 12 || day < 1 || day > DaysInMonth(year, month) ||
        hour > 23 || minute > 59 || second > 59) {
        return false;
    }
    AppendDateTime(out, year, month, day, hour, minute, second);
    return true;
}

// SOURCE_DATE_EPOCH, seconds from 1970 to the end of year 9999.
bool SourceDateEpoch(std::string& out) {
    const char* value = std::getenv("SOURCE_DATE_EPOCH");
    if (value == nullptr || *value == '\0') return false;
    uint64_t seconds = 0;
    for (const char* at = value; *at != '\0'; at++) {
        if (*at < '0' || *at > '9' || seconds > 253402300799ull) return false;
        seconds = seconds * 10 + static_cast<uint64_t>(*at - '0');
    }
    if (seconds > 253402300799ull) return false;
    // Howard Hinnant's civil_from_days.
    const long long days = static_cast<long long>(seconds / 86400);
    const long long rest = static_cast<long long>(seconds % 86400);
    const long long z = days + 719468;
    const long long era = z / 146097;
    const long long dayOfEra = z - era * 146097;
    const long long yearOfEra = (dayOfEra - dayOfEra / 1460 + dayOfEra / 36524 - dayOfEra / 146096) / 365;
    const long long dayOfYear = dayOfEra - (365 * yearOfEra + yearOfEra / 4 - yearOfEra / 100);
    const long long monthPart = (5 * dayOfYear + 2) / 153;
    const int day = static_cast<int>(dayOfYear - (153 * monthPart + 2) / 5 + 1);
    const int month = static_cast<int>(monthPart < 10 ? monthPart + 3 : monthPart - 9);
    const int year = static_cast<int>(yearOfEra + era * 400 + (month <= 2 ? 1 : 0));
    AppendDateTime(out, year, month, day, static_cast<int>(rest / 3600), static_cast<int>(rest / 60 % 60),
                   static_cast<int>(rest % 60));
    return true;
}

} // namespace

std::string PackageDate(const DocumentMetadata& front) {
    std::string date;
    if (FrontMatterDate(front.date, date) || SourceDateEpoch(date)) return date;
    return kNoDate;
}

namespace {

// Of 32 hex digits: `version` and the variant's bits set.
std::string Uuid(const char* digits, char version) {
    std::string id;
    id.reserve(36);
    for (int at = 0; at < 32; at++) {
        if (at == 8 || at == 12 || at == 16 || at == 20) id += '-';
        char c = digits[at];
        if (c >= 'A' && c <= 'F') c = static_cast<char>(c | 0x20);
        if (at == 12) c = version;
        if (at == 16) c = "89ab"[(c <= '9' ? c - '0' : c - 'a' + 10) & 3];
        id += c;
    }
    return id;
}

} // namespace

std::string NameBasedUuid(std::string_view source) {
    return Uuid(RayoMd::PdfSource::Sha256Hex(source).data(), '5');
}

std::string ContentUuid(std::string_view source) {
    char digits[32];
    FileIdentifier(source, digits);
    return Uuid(digits, '8');
}

// ---- the ZIP ----------------------------------------------------------------------------------
namespace {

// What came last, `head`, put before the `packed` data of what follows it; a head and an entry of the size that
// is streamed are always smaller deflated.
void PackHead(const std::string& head, RayoMd::Flate::PartScratch& scratch, ZipPacked& packed) {
    std::string bytes;
    ResizeForOverwrite(bytes, RayoMd::Flate::PartBound(head.size()) + 5 + packed.bytes.size());
    const size_t size = RayoMd::Flate::DeflateBefore(head, reinterpret_cast<uint8_t*>(&bytes[0]), scratch);
    std::memcpy(&bytes[size], packed.bytes.data(), packed.bytes.size());
    ResizeForOverwrite(bytes, size + packed.bytes.size());
    packed.bytes.swap(bytes);
    packed.crc = RayoMd::Crc32Combine(RayoMd::Crc32(reinterpret_cast<const uint8_t*>(head.data()), head.size()), packed.crc, packed.size);
    packed.size += static_cast<uint32_t>(head.size());
    packed.method = 8;
}

// EntryStream on the building thread: the builder's buffer is the encoder's input too.
class EntryStreamHere final : public EntryStream {
public:
    EntryStreamHere(const std::atomic<bool>* cancel, bool whole)
        : cancel_(cancel), keeps_(whole), scratch_(ZipWriter::ThreadScratch()), deflate_(scratch_) {}

    size_t Offer(std::string& written) override {
        if (written.size() <= kKeepBytes) return kHereStep;
        const size_t available = written.size() - kKeepBytes;
        Sum(written, available);
        while (available >= needed_ && !CancelSet(cancel_)) needed_ = deflate_.Take(BytesOf(written), available);
        if (const size_t dropped = keeps_ ? 0 : deflate_.Drop()) {
            written.erase(0, dropped);
            needed_ -= dropped;
            summed_ -= dropped;
            size_ += dropped;
        }
        return written.size() + kHereStep;
    }

    void Complete(std::string& rest, std::string&& head) override {
        std::string input = std::move(rest);
        rest.clear();
        size_ += input.size();
        Sum(input, input.size());
        while (input.size() >= needed_ && !CancelSet(cancel_)) needed_ = deflate_.Take(BytesOf(input), input.size());
        if (CancelSet(cancel_)) return;
        deflate_.Finish(BytesOf(input), input.size());
        deflate_.Release(packed_.bytes);
        packed_.method = 8;
        packed_.crc = crc_;
        packed_.size = static_cast<uint32_t>(size_);
        if (!head.empty()) PackHead(head, scratch_, packed_);
        size_ += head.size();
        if (keeps_) whole_ = std::move(head) + input;
        done_ = true;
    }

    size_t Size() const override { return size_; }
    const std::string& Whole() override { return whole_; }
    bool Packed(ZipPacked& packed) override {
        if (!done_ || CancelSet(cancel_)) return false;
        packed = std::move(packed_);
        return true;
    }

private:
    static const uint8_t* BytesOf(const std::string& bytes) { return reinterpret_cast<const uint8_t*>(bytes.data()); }
    void Sum(const std::string& bytes, size_t to) {
        crc_ = RayoMd::Crc32(BytesOf(bytes) + summed_, to - summed_, crc_);
        summed_ = to;
    }

    const std::atomic<bool>* const cancel_;
    const bool keeps_;
    RayoMd::Flate::PartScratch& scratch_;
    RayoMd::Flate::PartStream deflate_;
    size_t needed_ = 0;   // of the builder's buffer, by the next block
    size_t summed_ = 0;   // of it, in crc_
    size_t size_ = 0;     // of the entry, let go or complete
    uint32_t crc_ = 0;
    std::string whole_;
    ZipPacked packed_;
    bool done_ = false;
};

// EntryStream on the process's helpers. The builder hands over its buffer (Offer swaps it out,
// keeping a few bytes it may read back), so it copies nothing; the helper puts the pieces
// together in `input_`, compresses each block once its bytes are there, keeps the CRC of what
// came, and packs the entry once it is complete.
class EntryStreamJob final : public EntryStream, public HelperJob {
public:
    EntryStreamJob(size_t expectedBytes, const std::atomic<bool>* cancel, bool whole)
        : cancel_(cancel), keeps_(whole), expected_(whole ? expectedBytes : kDropFrom + 3 * kOfferStep) {}
    ~EntryStreamJob() override {
        {
            std::lock_guard<std::mutex> lock(state_);
            abandoned_ = true;
        }
        stop_.store(true, std::memory_order_relaxed);
        moved_.notify_all();
        LeaveHelpers(*this);
        live--;
    }

    size_t Offer(std::string& written) override {
        if (written.size() <= kKeepBytes) return kOfferStep;
        std::string next;
        next.reserve(2 * kOfferStep);
        next.append(written, written.size() - kKeepBytes, kKeepBytes);
        written.resize(written.size() - kKeepBytes);
        Queue(std::move(written), false);
        written = std::move(next);
        return written.size() + kOfferStep;
    }

    void Complete(std::string& rest, std::string&& head) override {
        size_ += head.size();
        head_ = std::move(head);
        Queue(std::move(rest), true);
    }

    size_t Size() const override { return size_; }

    const std::string& Whole() override {
        if (Claim()) {
            Pack();   // no helper took it: put together (and packed) here
            return input_;
        }
        std::unique_lock<std::mutex> lock(state_);
        moved_.wait(lock, [&] { return ended_; });
        return input_;
    }

    bool Packed(ZipPacked& packed) override {
        LeaveHelpers(*this);   // a helper that took the stream packs it first
        if (Claim()) Pack();   // none did: the whole entry here, as ZipWriter::Pack would
        if (!packedOk_ || CancelSet(cancel_)) return false;
        packed = std::move(packed_);
        return true;
    }

    void Work() override {
        if (Claim()) Pack();
    }

    static std::atomic<unsigned> live;   // streams of the process

private:
    void Queue(std::string&& piece, bool complete) {
        {
            std::lock_guard<std::mutex> lock(state_);
            size_ += piece.size();
            pieces_.push_back(std::move(piece));
            complete_ = complete;
        }
        moved_.notify_all();
        piece.clear();
    }
    // Whether this thread is the first to work on the stream.
    bool Claim() {
        std::lock_guard<std::mutex> lock(state_);
        if (claimed_) return false;
        claimed_ = true;
        return true;
    }
    // Puts the pieces together and compresses them, until the entry is packed, the build is
    // cancelled or the stream abandoned; then `ended_`.
    void Pack() {
        PackPieces();
        {
            std::lock_guard<std::mutex> lock(state_);
            ended_ = true;
        }
        moved_.notify_all();
    }
    void PackPieces();

    // Compressed bytes are forgotten once so many are together: each time what is left moves to the front.
    static constexpr size_t kDropFrom = size_t(256) << 10;

    const std::atomic<bool>* const cancel_;
    const bool keeps_;
    const size_t expected_;          // room the putting together takes at once
    std::mutex state_;
    std::condition_variable moved_;   // a piece came, Pack returned, or abandoned
    std::vector<std::string> pieces_;   // handed over, not yet in input_ (under state_)
    size_t size_ = 0;                // bytes handed over: the builder's thread's
    bool complete_ = false;
    bool ended_ = false;             // Pack returned
    bool abandoned_ = false;
    std::atomic<bool> stop_{ false };   // abandoned, for the compressing thread between blocks
    bool claimed_ = false;           // a thread runs Pack
    std::string input_;              // the entry put together, or its end: the claiming thread's alone
    std::string head_;               // what stands before it, there once complete_ is
    bool packedOk_ = false;
    ZipPacked packed_;
};

std::atomic<unsigned> EntryStreamJob::live{ 0 };

void EntryStreamJob::PackPieces() {
    RayoMd::Flate::PartScratch& scratch = ZipWriter::ThreadScratch();
    input_.reserve(expected_);   // untouched room costs nothing; each growth would copy it all
    RayoMd::Flate::PartStream deflate(scratch);
    std::vector<std::string> taken;
    size_t needed = 0;    // the bytes the next block needs
    size_t forgotten = 0;   // the entry's before input_
    uint32_t crc = 0;
    for (;;) {
        bool complete = false;
        {
            std::unique_lock<std::mutex> lock(state_);
            moved_.wait(lock, [&] { return abandoned_ || complete_ || !pieces_.empty(); });
            if (abandoned_) return;
            taken.swap(pieces_);
            complete = complete_;
        }
        for (std::string& piece : taken) {
            crc = RayoMd::Crc32(reinterpret_cast<const uint8_t*>(piece.data()), piece.size(), crc);
            input_ += piece;
            std::string().swap(piece);
            // A block at a time, so that a cancelled build or an abandoned stream stops it between
            // blocks; once complete, the last block or two at once.
            while (input_.size() >= needed) {
                if (CancelSet(cancel_) || stop_.load(std::memory_order_relaxed)) return;
                needed = deflate.Take(reinterpret_cast<const uint8_t*>(input_.data()), input_.size());
            }
            if (!keeps_ && input_.size() >= kDropFrom) {
                const size_t dropped = deflate.Drop();
                input_.erase(0, dropped);
                needed -= dropped;
                forgotten += dropped;
            }
        }
        taken.clear();
        if (complete) {
            deflate.Finish(reinterpret_cast<const uint8_t*>(input_.data()), input_.size());
            break;
        }
    }
    // Deflated, which makes markup smaller at any size (the entry is under kMaxOutputBytes, far below what the
    // encoder takes).
    packed_.crc = crc;
    packed_.size = static_cast<uint32_t>(forgotten + input_.size());
    packed_.method = 8;
    deflate.Release(packed_.bytes);
    if (!head_.empty()) {
        PackHead(head_, scratch, packed_);
        input_.insert(0, head_);   // for Whole
    }
    packedOk_ = true;
}

} // namespace

std::unique_ptr<EntryStream> EntryStream::Here(const std::atomic<bool>* cancel, bool whole) {
    return std::unique_ptr<EntryStream>(new EntryStreamHere(cancel, whole));
}

std::unique_ptr<EntryStream> EntryStream::Start(size_t expectedBytes, const std::atomic<bool>* cancel, bool whole) {
    // A helper for each stream, on a CPU besides the building threads', within the pool.
    if (++EntryStreamJob::live > std::min(RayoMd::Thread::SpareCpus(), kMaxHelpers)) {
        EntryStreamJob::live--;
        return nullptr;
    }
    std::unique_ptr<EntryStreamJob> job(new EntryStreamJob(expectedBytes, cancel, whole));
    RequestHelpers(*job, 1);
    return job;
}

const std::string& PackageEntry::StreamBytes() const {
    return stream->Whole();
}

namespace {

// The row of `part`, which stands at `at` of an entry's text and `ends` it or not; null when its data cannot stand there.
// `before`: the last piece whose data were taken, or null.
const PackedPart* UsablePacked(KnownPart part, const KnownSpan* before, size_t at, bool ends) {
    const PackedPart* const row = FindPacked(part);
    if (row == nullptr || (row->last != 0) != ends) return nullptr;
    if (row->after == kAfterAny) return row;
    return before != nullptr && static_cast<uint8_t>(before->part) == row->after && before->end == at ? row : nullptr;
}

} // namespace

PartWriter::PartWriter(std::string name, bool whole, bool shared) : entry_(std::move(name), std::string(), true, shared), whole_(whole) {
    entry_.known.reserve(4);
}

bool PartWriter::Omit(KnownPart part, bool ends) {
    if (whole_) return false;
    const size_t at = entry_.data.size();
    const PackedPart* const row = UsablePacked(part, entry_.known.empty() ? nullptr : &entry_.known.back(), at, ends);
    if (row == nullptr) return false;
    entry_.known.push_back({ part, false, static_cast<uint32_t>(at), static_cast<uint32_t>(at) });
    entry_.omitted += row->size;
    return true;
}

void PartWriter::Mark(KnownPart part, size_t at) {
    if (whole_) entry_.known.push_back({ part, false, static_cast<uint32_t>(at), static_cast<uint32_t>(entry_.data.size()) });
}

namespace {

// The entries the same in every package of the same options (PackageEntry::shared), but for those known ahead, are kept
// packed for the thread while their bytes stay the same, so that a batch or --serve deflates them once.
struct SharedEntry {
    std::string name;
    std::string data;
    ZipPacked packed;
    bool valid = false;
};

bool AddShared(ZipWriter& zip, const PackageEntry& entry) {
    RAYOMD_THREAD_OBJECT(std::vector<SharedEntry>, kept);
    auto slot = std::find_if(kept.begin(), kept.end(), [&](const SharedEntry& e) { return e.name == entry.name; });
    if (slot == kept.end()) slot = kept.insert(kept.end(), SharedEntry{ entry.name, {}, {}, false });
    if (!slot->valid || slot->data != entry.Bytes()) {
        slot->valid = ZipWriter::Pack(entry.Bytes(), slot->packed);
        if (!slot->valid) return false;
        slot->data = entry.Bytes();
    }
    return zip.AddPacked(entry.name, slot->packed);
}

// Texts between known pieces up to this size stand in a stored block, 5 bytes and themselves: to deflate them takes
// some 40 instructions a byte and saves a third.
constexpr size_t kStoredText = 160;

// The bytes PackKnown needs at most.
size_t KnownBound(size_t text, const std::vector<KnownSpan>& known) {
    size_t size = 16;
    for (const KnownSpan& span : known) {
        const PackedPart* const row = FindPacked(span.part);
        size += RayoMd::Flate::PartBound(0) + 16 + (row ? row->packed : 0);
    }
    return size + RayoMd::Flate::PartBound(text);
}

// `data`, an entry's text with its `known` pieces or without them, as one DEFLATE stream. False, and it is an entry as any
// other, when none of its pieces is in the table: then its text is whole.
bool PackKnown(std::string_view data, const std::vector<KnownSpan>& known, ZipPacked& entry) {
    std::string& out = entry.bytes;
    ResizeForOverwrite(out, KnownBound(data.size(), known));
    auto* const begin = reinterpret_cast<uint8_t*>(&out[0]);
    uint8_t* to = begin;
    uint32_t crc = 0;
    size_t omitted = 0;    // the bytes of pieces that `data` leaves out
    size_t done = 0;       // of `data`
    size_t window = 0;     // from there on matches may copy `data`
    bool open = false;     // the three bits of a stored block are there, its length comes next
    bool ended = false;
    const KnownSpan* before = nullptr;   // the last piece taken
    const auto text = [&](size_t end, bool last) {
        const std::string_view piece = data.substr(done, end - done);
        if (!piece.empty()) crc = RayoMd::Crc32(reinterpret_cast<const uint8_t*>(piece.data()), piece.size(), crc);
        if (piece.size() > kStoredText) {
            if (open) {
                std::memcpy(to, "\0\0\xFF\xFF", 4);
                to += 4;
            }
            open = false;
            to += RayoMd::Flate::DeflateAfter(data.substr(window, end - window), done - window, !last, to, ZipWriter::ThreadScratch());
            return;
        }
        if (piece.empty() && !open && !last) return;
        const bool closed = !open && last;   // the block is itself the last
        if (!open) *to++ = last ? 1 : 0;
        const auto size = static_cast<uint32_t>(piece.size());
        const uint8_t length[4] = { static_cast<uint8_t>(size), 0, static_cast<uint8_t>(~size), 0xFF };
        std::memcpy(to, length, 4);
        if (!piece.empty()) std::memcpy(to + 4, piece.data(), piece.size());
        to += 4 + piece.size();
        open = false;
        if (last && !closed) {   // an empty block in the fixed code
            *to++ = 3;
            *to++ = 0;
        }
    };
    for (size_t index = 0; index < known.size(); index++) {
        const KnownSpan& span = known[index];
        const bool left = span.at == span.end;
        const PackedPart* const row = left ? FindPacked(span.part)
                                           : UsablePacked(span.part, before, span.at, index + 1 == known.size() && span.end == data.size());
        if (row == nullptr) continue;   // in the text
        before = &span;
        text(span.at, false);
        const std::string_view packed = PackedBytes(*row);
        std::memcpy(to, packed.data(), packed.size());
        to += packed.size();
        crc = RayoMd::Crc32Append(crc, row->crc, row->shift);
        done = span.end;
        if (left) omitted += row->size;
        if (!span.copied) window = done;
        open = row->last == 0;
        ended = row->last != 0;
    }
    if (before == nullptr) return false;
    if (!ended) text(data.size(), true);
    ResizeForOverwrite(out, static_cast<size_t>(to - begin));
    entry.crc = crc;
    entry.size = static_cast<uint32_t>(data.size() + omitted);
    entry.method = 8;
    return true;
}

// Entries of up to a kilobyte of which a package has several alike, as the relationships of slides that show no
// picture: one is deflated, the others take its data.
constexpr size_t kSmallEntryBytes = 1024;

class SmallEntries {
public:
    // Adds the entry; false as ZipWriter's.
    bool Add(ZipWriter& zip, const std::string& name, const std::string& data) {
        for (const Known& known : known_) {
            if (known.data == data) return zip.AddPacked(name, known.packed);
        }
        if (known_.size() < kMost) known_.emplace_back();
        else next_ = (next_ + 1) % kMost;
        Known& known = known_.size() < kMost ? known_.back() : known_[next_];
        known.data = data;
        return ZipWriter::Pack(data, known.packed) && zip.AddPacked(name, known.packed);
    }

private:
    static constexpr size_t kMost = 8;
    struct Known {
        std::string data;
        ZipPacked packed;
    };
    std::vector<Known> known_;
    size_t next_ = 0;
};

// Entries deflated ahead of the ZIP, largest first, each on its own, by the building thread and
// the process's helpers (helper_pool.h), until the build is cancelled. ZipWriter::AddPacked then
// writes what AddDeflated would, in the entries' order: the package is the same with any number of
// helpers.
class PackJob final : public HelperJob {
public:
    PackJob(const std::vector<PackageEntry>& entries, std::vector<size_t>&& order, const std::atomic<bool>* cancel)
        : entries_(entries), order_(std::move(order)), cancel_(cancel), packed_(entries.size()), valid_(entries.size()) {}

    void Work() override {
        for (size_t at; !CancelSet(cancel_) && (at = next_.fetch_add(1, std::memory_order_relaxed)) < order_.size();) {
            const size_t index = order_[at];
            valid_[index] = ZipWriter::Pack(entries_[index].Bytes(), packed_[index], cancel_);
        }
    }
    // Entry `index` packed (once Work returned on the building thread and the helpers left).
    ZipPacked* Packed(size_t index) { return valid_[index] ? &packed_[index] : nullptr; }

private:
    const std::vector<PackageEntry>& entries_;
    const std::vector<size_t> order_;
    const std::atomic<bool>* const cancel_;
    std::vector<ZipPacked> packed_;
    std::vector<char> valid_;   // not vector<bool>: threads write neighbouring entries
    std::atomic<size_t> next_{ 0 };
};

// Below this much deflate input besides the largest entry, waking helpers costs more than they
// take over (a wake about 5 µs, a new helper's thread and tables some tens; 16 KiB about 90 µs to
// deflate).
constexpr size_t kSharedPackBytes = size_t(16) << 10;

// The helpers to ask for a package's entries: as many as the input besides the largest entry,
// which one thread deflates alone, keeps as busy as that one (README.md's EPUB: one, beside its
// chapter; a document of formulas: all), one for each CPU the process may run on that no other
// package being zipped holds, within its share of the pool.
unsigned PackHelpers(size_t entries, size_t sharedBytes, size_t largest, unsigned zips) {
    if (entries < 2 || sharedBytes < kSharedPackBytes) return 0;
    const size_t balanced = (sharedBytes + largest - 1) / largest;
    return (unsigned)std::min<size_t>({ RayoMd::Thread::SpareCpus(zips), kMaxHelpers / zips, entries - 1, balanced });
}

} // namespace

// The parts taken wait in `parts_`, in order. A helper is asked for once enough bytes wait for one, up to as many
// as there are CPUs besides the building threads; it packs what waits and leaves.
class PackAhead::Job final : public HelperJob {
public:
    explicit Job(const std::atomic<bool>* cancel) : cancel_(cancel) {
        const unsigned builds = ++building_;
        helpers_ = std::min(RayoMd::Thread::SpareCpus(builds), kMaxHelpers / builds);
    }
    ~Job() {
        {
            std::lock_guard<std::mutex> lock(state_);
            next_ = parts_.size();
        }
        LeaveHelpers(*this);
        building_--;
    }

    bool HasHelpers() const { return helpers_ != 0; }

    std::string Buffer() {
        std::lock_guard<std::mutex> lock(state_);
        if (free_.empty()) return std::string();
        std::string buffer = std::move(free_.back());
        free_.pop_back();
        return buffer;
    }

    AheadPart* Take(std::string&& bytes, std::vector<KnownSpan>&& known) {
        bool ask = false;
        AheadPart* part = nullptr;
        {
            std::lock_guard<std::mutex> lock(state_);
            part = &parts_.emplace_back();
            part->size = bytes.size();
            part->bytes = std::move(bytes);
            part->known = std::move(known);
            if (helpers_ == 0) {
                next_ = parts_.size();
            } else {
                waiting_ += part->size;
                ask = waiting_ >= step_ && asked_ < helpers_;
                if (ask) {
                    step_ = kSharedPackBytes;
                    waiting_ = 0;
                    asked_++;
                }
            }
        }
        if (helpers_ == 0) Pack(*part);
        else if (ask) RequestHelpers(*this, 1);
        return part;
    }

    void Work() override { PackWaiting(true); }

    bool Finish() {
        PackWaiting(false);
        LeaveHelpers(*this);
        return std::all_of(parts_.begin(), parts_.end(), [](const AheadPart& part) { return part.valid; });
    }

private:
    void PackWaiting(bool helper) {
        for (;;) {
            AheadPart* part = nullptr;
            {
                std::lock_guard<std::mutex> lock(state_);
                if (next_ < parts_.size() && !CancelSet(cancel_)) {
                    part = &parts_[next_++];
                } else {
                    if (helper) asked_--;   // what comes from here on asks anew
                    return;
                }
            }
            Pack(*part);
        }
    }
    void Pack(AheadPart& part) {
        RAYOMD_THREAD_OBJECT(ZipPacked, packed);   // its buffer has room for a whole part; the part gets what it needs
        if (part.known.empty() || !PackKnown(part.bytes, part.known, packed)) {
            if (!ZipWriter::Pack(part.bytes, packed, cancel_)) return;
        }
        part.packed = packed;
        part.valid = true;
        part.bytes.clear();
        std::lock_guard<std::mutex> lock(state_);
        if (free_.size() <= kMaxHelpers) free_.push_back(std::move(part.bytes));
        else std::string().swap(part.bytes);
    }

    static std::atomic<unsigned> building_;   // packages of the process being built with one

    const std::atomic<bool>* const cancel_;
    unsigned helpers_ = 0;           // asked for at once at most; 0: packed as they come
    std::mutex state_;
    std::deque<AheadPart> parts_;    // stay where they are
    size_t next_ = 0;                // the first that no thread has begun
    size_t waiting_ = 0;             // the bytes taken since a helper was asked for
    size_t step_ = 2 * kSharedPackBytes;   // and those to ask for one at; the first may be a thread to start
    unsigned asked_ = 0;             // helpers asked for that have not left
    std::vector<std::string> free_;
};

std::atomic<unsigned> PackAhead::Job::building_{ 0 };

PackAhead::PackAhead(const std::atomic<bool>* cancel) : job_(new Job(cancel)) {}
PackAhead::~PackAhead() = default;

bool PackAhead::HasHelpers() const {
    return job_->HasHelpers();
}

std::string PackAhead::Buffer() {
    return job_->Buffer();
}

void PackAhead::Take(PackageEntry& entry) {
    if (entry.data.size() > kSmallEntryBytes) entry.ahead = job_->Take(std::move(entry.data), std::move(entry.known));
}

bool PackAhead::Finish() {
    return job_->Finish();
}

BuildResult ZipPackage(BuildResult result, std::vector<PackageEntry>& entries, RayoMd::File::Pieces& output,
    const std::atomic<bool>* cancel, PackAhead* ahead) {
    if (!result.Ok()) return result;
    if (ahead != nullptr && !ahead->Finish()) return { BuildError::Cancelled };
    size_t total = 0;
    size_t room = ZipWriter::kEndBytes;
    std::vector<size_t> order;
    size_t packBytes = 0, largest = 0;
    bool anyStream = false;
    for (size_t index = 0; index < entries.size(); index++) {
        const PackageEntry& entry = entries[index];
        const size_t size = entry.Size();   // a streamed entry's without waiting for its helper
        total += size + entry.name.size() + 76;
        // What becomes a piece of the output takes no room in its own bytes.
        const bool deflated = entry.deflate && !entry.ahead && entry.known.empty();
        const size_t stored = entry.ahead ? entry.ahead->packed.bytes.size()
                              : !entry.known.empty() ? KnownBound(entry.Bytes().size(), entry.known) : size;
        const bool apart = (entry.stream || entry.ahead || !entry.deflate) && ZipWriter::IsApart(output, stored);
        room += ZipWriter::Bound(entry.name.size(), apart ? 0 : stored, deflated);
        anyStream = anyStream || entry.stream;
        if (entry.deflate && !entry.shared && entry.known.empty() && !entry.stream && !entry.ahead && size > kSmallEntryBytes) {
            order.push_back(index);
            packBytes += size;
            largest = std::max(largest, size);
        }
    }
    if (total > kMaxOutputBytes) return { BuildError::OutputTooLarge };
    static std::atomic<unsigned> zipping{ 0 };
    const unsigned zips = ++zipping;
    struct Leave {
        ~Leave() { zipping--; }
    } leave;
    std::unique_ptr<PackJob> job;
    // With a streamed entry the building thread packs the others itself before it waits for the
    // stream's helper, which finishes meanwhile; new helpers would cost more than they take over.
    const unsigned helpers = anyStream ? 0 : PackHelpers(order.size(), packBytes - largest, largest, zips);
    if (helpers != 0 || (anyStream && !order.empty())) {
        std::stable_sort(order.begin(), order.end(),
            [&](size_t a, size_t b) { return entries[a].Bytes().size() > entries[b].Bytes().size(); });
        job.reset(new PackJob(entries, std::move(order), cancel));
        if (helpers != 0) RequestHelpers(*job, helpers);
        job->Work();
        if (helpers != 0) LeaveHelpers(*job);
    }
    output.bytes.reserve(room);
    ZipWriter zip(output, cancel);
    const auto stopped = [&]() {
        if (!CancelSet(cancel)) return false;
        output.Clear();
        return true;
    };
    SmallEntries small;
    ZipPacked known;   // an entry of known pieces
    for (size_t index = 0; index < entries.size(); index++) {
        if (stopped()) return { BuildError::Cancelled };
        PackageEntry& entry = entries[index];
        ZipPacked streamed;
        ZipPacked* packed = entry.ahead ? &entry.ahead->packed : job ? job->Packed(index) : nullptr;
        if (entry.stream) {
            if (!entry.stream->Packed(streamed)) {
                output.Clear();
                return { BuildError::Cancelled };
            }
            packed = &streamed;
        }
        const bool added = packed         ? zip.Take(entry.name, std::move(*packed))
                           : !entry.known.empty() && PackKnown(entry.Bytes(), entry.known, known) ? zip.AddPacked(entry.name, known)
                           : entry.shared  ? AddShared(zip, entry)
                           : entry.deflate && entry.Size() <= kSmallEntryBytes ? small.Add(zip, entry.name, entry.Bytes())
                           : entry.deflate ? zip.AddDeflated(entry.name, entry.Bytes())
                           : entry.file    ? zip.Take(entry.name, std::move(entry.file))
                           : entry.held    ? zip.Take(entry.name, std::move(entry.held))
                                           : zip.Take(entry.name, std::move(entry.data));
        if (!added) {
            const bool cancelled = CancelSet(cancel);
            output.Clear();
            return { cancelled ? BuildError::Cancelled : BuildError::OutputTooLarge };
        }
        if (packed && !entry.stream && !entry.ahead) std::string().swap(packed->bytes);
        std::string().swap(entry.data);
        entry.held.reset();
        entry.stream.reset();
    }
    if (stopped()) return { BuildError::Cancelled };   // the last entry, often the main document, may run long
    zip.Finish();
    if (output.Size() > kMaxOutputBytes) {
        output.Clear();
        return { BuildError::OutputTooLarge };
    }
    return result;
}

} // namespace TinyPdf::Internal
