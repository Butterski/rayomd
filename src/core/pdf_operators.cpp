// SPDX-License-Identifier: Apache-2.0

#include "pdf_operators.h"

#include "../common/text_utils.h"
#include "pdf_read/syntax.h"

#include <algorithm>
#include <cstring>

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
#include <emmintrin.h>
#define RAYOMD_OPERATORS_SSE2 1
#endif
// AVX2 compiled for one function, the CPU asked once: the build stays baseline x86-64.
#if RAYOMD_OPERATORS_SSE2 && (defined(__GNUC__) || defined(__clang__))
#include "../common/cpu_features.h"

#include <immintrin.h>
#define RAYOMD_OPERATORS_AVX2 1
#endif

namespace TinyPdf::Internal {

namespace {

using RayoPdf::Budget;

// Units of the budget: a byte of operators, and one the pass stops at. The stops are charged some at a time.
constexpr uint64_t kScannedByte = 1;
constexpr uint64_t kStop = 8;
constexpr uint32_t kStopsCharged = 512;

constexpr size_t kBlock = 64;    // bytes of which the stops are found at once

// A set of bytes, as a table and for two shuffles by the nibbles of 16 bytes: each high nibble that occurs has a bit of its
// own, so low[b & 15] & high[b >> 4] tells of a byte below 0x80 just what `has` does.
struct ByteSet {
    bool has[256] = {};
    uint8_t low[16] = {};
    uint8_t high[16] = {};

    explicit constexpr ByteSet(std::string_view bytes) {
        uint8_t bit = 1;
        for (const char ch : bytes) {
            const unsigned byte = static_cast<unsigned char>(ch);
            has[byte] = true;
            if (high[byte >> 4] == 0) {
                high[byte >> 4] = bit;
                bit = static_cast<uint8_t>(bit << 1);
            }
            low[byte & 15] = static_cast<uint8_t>(low[byte & 15] | high[byte >> 4]);
        }
    }
};
// What begins a string, a comment, an array or a dictionary, ends one of these, or begins one of the operators. A letter
// inside of a name is known by what stands before it. For PDF/A names and more operators count.
constexpr ByteSet kBalanceStops("(<>[]%qQBEI");
constexpr ByteSet kArchiveStops("(<>[]%qQBEI/kKP");
constexpr ByteSet kNumberBytes("+-.0123456789");

// A bit for each of the kBlock bytes from `block` on that is a stop.
using FindStops = uint64_t (*)(const char* block, const ByteSet& stops);
// The next parenthesis or backslash in text[at, size), or `size`.
using FindInString = size_t (*)(const char* text, size_t at, size_t size);

uint64_t FindStopsScalar(const char* block, const ByteSet& stops) {
    uint64_t found = 0;
    for (size_t i = 0; i < kBlock; i++) found |= uint64_t(stops.has[static_cast<unsigned char>(block[i])]) << i;
    return found;
}

size_t FindInStringScalar(const char* text, size_t at, size_t size) {
    while (at < size && text[at] != '(' && text[at] != ')' && text[at] != '\\') at++;
    return at;
}

#if RAYOMD_OPERATORS_SSE2
uint64_t FindStopsSse2(const char* block, const ByteSet& stops) {
    const bool archive = &stops == &kArchiveStops;
    const auto is = [](__m128i bytes, char ch) { return _mm_cmpeq_epi8(bytes, _mm_set1_epi8(ch)); };
    uint64_t found = 0;
    for (size_t at = 0; at < kBlock; at += 16) {
        const __m128i bytes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(block + at));
        const __m128i small = _mm_or_si128(bytes, _mm_set1_epi8(0x20));    // a letter
        __m128i hit = _mm_or_si128(is(small, 'q'), is(_mm_or_si128(bytes, _mm_set1_epi8(2)), '>'));    // and '<'
        hit = _mm_or_si128(hit, _mm_or_si128(is(bytes, '['), is(bytes, ']')));
        hit = _mm_or_si128(hit, _mm_or_si128(is(bytes, '('), is(bytes, '%')));
        hit = _mm_or_si128(hit, _mm_or_si128(is(bytes, 'B'), _mm_or_si128(is(bytes, 'E'), is(bytes, 'I'))));
        if (archive) hit = _mm_or_si128(hit, _mm_or_si128(is(small, 'k'), _mm_or_si128(is(bytes, '/'), is(bytes, 'P'))));
        found |= uint64_t(static_cast<unsigned>(_mm_movemask_epi8(hit))) << at;
    }
    return found;
}

size_t FindInStringSse2(const char* text, size_t at, size_t size) {
    for (; at + 16 <= size; at += 16) {
        const __m128i bytes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(text + at));
        const __m128i hit = _mm_or_si128(_mm_cmpeq_epi8(bytes, _mm_set1_epi8('\\')),
            _mm_cmpeq_epi8(_mm_or_si128(bytes, _mm_set1_epi8(1)), _mm_set1_epi8(')')));
        const unsigned found = static_cast<unsigned>(_mm_movemask_epi8(hit));
        if (found != 0) return at + RayoMd::Text::Detail::LowestBit(found);
    }
    return FindInStringScalar(text, at, size);
}
#endif

#if RAYOMD_OPERATORS_AVX2
__attribute__((target("avx2"))) uint64_t FindStopsAvx2(const char* block, const ByteSet& stops) {
    const __m256i low = _mm256_broadcastsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(stops.low)));
    const __m256i high = _mm256_broadcastsi128_si256(_mm_loadu_si128(reinterpret_cast<const __m128i*>(stops.high)));
    const __m256i nibble = _mm256_set1_epi8(15);
    uint64_t others = 0;
    for (size_t at = 0; at < kBlock; at += 32) {
        const __m256i bytes = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(block + at));
        const __m256i hit = _mm256_and_si256(_mm256_shuffle_epi8(low, bytes),    // 0 for a byte from 0x80 on
            _mm256_shuffle_epi8(high, _mm256_and_si256(_mm256_srli_epi16(bytes, 4), nibble)));
        const __m256i none = _mm256_cmpeq_epi8(hit, _mm256_setzero_si256());
        others |= uint64_t(static_cast<uint32_t>(_mm256_movemask_epi8(none))) << at;
    }
    return ~others;
}
#endif

// A word of up to four bytes as a number; 0 for a longer one.
constexpr uint32_t Word(std::string_view word) {
    uint32_t value = 0;
    if (word.size() > sizeof(value)) return 0;
    for (size_t i = word.size(); i-- > 0;) value = value << 8 | static_cast<unsigned char>(word[i]);
    return value;
}

bool IsRegular(char ch) { return RayoPdf::Syntax::IsRegular(static_cast<unsigned char>(ch)); }
bool IsWhite(char ch) { return RayoPdf::Syntax::IsWhite(static_cast<unsigned char>(ch)); }

// A name without its '/', its #xx escapes decoded in `storage`.
std::string_view DecodedName(std::string_view name, std::string& storage) {
    const auto digit = [&](size_t at) { return RayoPdf::Syntax::kHexValues.of[static_cast<unsigned char>(name[at])]; };
    if (name.find('#') == std::string_view::npos) return name;
    for (size_t i = 0; i < name.size(); i++) {
        if (name[i] == '#' && i + 2 < name.size() && digit(i + 1) >= 0 && digit(i + 2) >= 0) {
            storage += static_cast<char>(digit(i + 1) << 4 | digit(i + 2));
            i += 2;
        } else {
            storage += name[i];
        }
    }
    return storage;
}

class OperatorPass {
public:
    OperatorPass(std::string& text, PdfPageRule asked, Budget& limits, ScanForm form)
        : content(text), rule(asked), budget(limits), stops(asked == PdfPageRule::Any ? kBalanceStops : kArchiveStops) {
#if RAYOMD_OPERATORS_SSE2
        if (form != ScanForm::Scalar) {
            findStops = FindStopsSse2;
            findInString = FindInStringSse2;
        }
#endif
#if RAYOMD_OPERATORS_AVX2
        if (form == ScanForm::Avx2) findStops = FindStopsAvx2;
#endif
        static_cast<void>(form);
    }

    ScannedOperators Run();

private:
    // What an operator opens or closes.
    enum Pair { State, Text, Section, Marked, kPairs };
    static constexpr std::string_view kClosing[kPairs] = { "Q", "ET", "EX", "EMC" };
    static constexpr size_t kNone = std::string::npos;

    bool Next();
    void Cut(size_t end) {
        content.resize(end);
        result.changed = true;
    }
    void PassString();
    void PassComment() { at = std::min(content.find_first_of("\r\n", at), content.size()); }
    void OpenBracket();
    void CloseBracket();
    void PassName();
    void PassWord();
    void PassImage();
    void Open(Pair pair, size_t start);
    void Close(Pair pair, size_t start);
    void Blank(size_t start) {
        std::memset(&content[start], ' ', at - start);
        result.changed = true;
    }
    void CloseAll();
    bool InOperands() const { return image != kNone || !brackets.empty(); }

    std::string& content;
    const PdfPageRule rule;
    Budget& budget;
    const ByteSet& stops;
    FindStops findStops = FindStopsScalar;
    FindInString findInString = FindInStringScalar;

    size_t at = 0;
    size_t block = kNone;    // where the bytes begin whose stops `found` has. The text changes only before `at` and at its end
    uint64_t found = 0;
    uint32_t stopped = 0;    // stops not charged yet
    size_t open[kPairs] = {};
    std::string brackets;    // what closes the arrays and dictionaries that are open, the innermost last
    size_t image = kNone;    // where a BI stands whose ID has not come
    ScannedOperators result;
};

// Moves `at` to the next stop; false at the end of the text or of the budget.
bool OperatorPass::Next() {
    while (at < content.size()) {
        const size_t from = at - at % kBlock;
        if (from != block) {
            block = from;
            if (content.size() - from >= kBlock) {
                found = findStops(content.data() + from, stops);
            } else {
                char last[kBlock] = {};
                std::memcpy(last, content.data() + from, content.size() - from);
                found = findStops(last, stops);
            }
        }
        const uint64_t left = found >> (at - from);
        if (left == 0) {
            at = from + kBlock;
            continue;
        }
        at += RayoMd::Text::Detail::LowestBit64(left);
        if (++stopped < kStopsCharged) return true;
        stopped = 0;
        return budget.Spend(kStop * kStopsCharged);
    }
    return false;
}

ScannedOperators OperatorPass::Run() {
    if (!budget.Spend(kScannedByte * content.size())) return result;
    while (!result.refused && Next()) {
        switch (content[at]) {
        case '(': PassString(); break;
        case '%': PassComment(); break;
        case '<':
        case '[': OpenBracket(); break;
        case '>':
        case ']': CloseBracket(); break;
        case '/': PassName(); break;
        default: PassWord(); break;
        }
    }
    if (!result.refused && budget.Spend(kStop * stopped)) CloseAll();
    return result;
}

// A string that does not end is cut.
void OperatorPass::PassString() {
    const size_t start = at++;
    for (int depth = 1; depth > 0; at++) {
        at = findInString(content.data(), at, content.size());
        if (at >= content.size()) return Cut(start);
        if (content[at] == '\\') at++;
        else depth += content[at] == '(' ? 1 : -1;
    }
}

void OperatorPass::OpenBracket() {
    if (content[at] == '[') {
        brackets += ']';
        at++;
    } else if (content.compare(at, 2, "<<") == 0) {
        brackets += '>';
        at += 2;
    } else {
        const size_t end = content.find('>', at);    // of a string in hexadecimal digits
        if (end == kNone) Cut(at);
        else at = end + 1;
    }
}

void OperatorPass::CloseBracket() {
    const char closed = content[at];
    const size_t size = closed == ']' || content.compare(at, 2, ">>") != 0 ? 1 : 2;
    const bool whole = closed == ']' || size == 2;
    if (whole && !brackets.empty() && brackets.back() == closed) brackets.pop_back();
    at += size;
}

// Only what the rule asks about: a name begins as one of those it refuses, or is written with escapes.
void OperatorPass::PassName() {
    const size_t start = ++at;
    bool escaped = false;
    for (; at < content.size() && IsRegular(content[at]); at++) escaped = escaped || content[at] == '#';
    if (at == start || (!escaped && std::memchr("ACDIJL", content[start], 6) == nullptr)) return;
    std::string storage;
    const std::string_view name = DecodedName(std::string_view(content).substr(start, at - start), storage);
    if (IsNameOutsideArchive(name) || (rule == PdfPageRule::ArchiveTagged && name == "Artifact")) result.refused = true;
    if (image == kNone || (name != "I" && name != "Interpolate")) return;
    // An interpolated image: the key's value.
    while (at < content.size() && (IsWhite(content[at]) || content[at] == '%')) {
        if (content[at] == '%') PassComment();
        else at++;
    }
    const size_t end = at + 4;
    if (content.compare(at, 4, "true") == 0 && (end >= content.size() || !IsRegular(content[end]))) result.refused = true;
}

void OperatorPass::PassWord() {
    const size_t start = at;
    while (at < content.size() && IsRegular(content[at])) at++;
    // An operator begins a word, or follows its last number without a blank: "0 0 0 1k". The rest is a name's.
    size_t before = start;
    while (before > 0 && kNumberBytes.has[static_cast<unsigned char>(content[before - 1])]) before--;
    if (before > 0 && (IsRegular(content[before - 1]) || content[before - 1] == '/')) return;
    switch (Word(std::string_view(content).substr(start, at - start))) {
    case Word("q"): return Open(State, start);
    case Word("Q"): return Close(State, start);
    case Word("BT"): return Open(Text, start);
    case Word("ET"): return Close(Text, start);
    case Word("EX"): return Close(Section, start);
    case Word("BMC"):
    case Word("BDC"): return Open(Marked, start);
    case Word("EMC"): return Close(Marked, start);
    case Word("BX"):
        if (rule != PdfPageRule::Any) result.refused = true;
        return Open(Section, start);
    case Word("k"):    // stops for a rule only
    case Word("K"):
    case Word("PS"): result.refused = true; return;
    case Word("BI"):
        if (!InOperands()) image = start;
        return;
    case Word("ID"):
        if (image != kNone) PassImage();
        return;
    default: return;
    }
}

// The data of an inline image, up to an EI that stands alone or ends the content.
void OperatorPass::PassImage() {
    image = kNone;
    brackets.clear();
    size_t end = content.find("EI", at + 1);
    for (; end != kNone && end + 2 < content.size(); end = content.find("EI", end + 1)) {
        const char next = content[end + 2];
        if (IsWhite(content[end - 1]) && IsWhite(next)) break;
        // A viewer that knows how long the data is may see it end here, and operators in the rest.
        if (rule != PdfPageRule::Any && !IsRegular(next)) result.refused = true;
    }
    if (end == kNone) {
        content += "\nEI";
        result.changed = true;
        at = content.size();
    } else {
        at = end + 2;
    }
}

void OperatorPass::Open(Pair pair, size_t start) {
    if (InOperands()) Blank(start);
    else open[pair] = pair == Text ? 1 : open[pair] + 1;    // text does not nest
}

void OperatorPass::Close(Pair pair, size_t start) {
    if (InOperands() || open[pair] == 0) Blank(start);
    else open[pair]--;
}

void OperatorPass::CloseAll() {
    if (image != kNone) {
        Cut(image);
        brackets.clear();
    }
    std::string closing;
    for (size_t i = brackets.size(); i-- > 0;) closing += brackets[i] == ']' ? " ]" : " >>";
    for (const Pair pair : { Text, Marked, Section, State }) {
        for (size_t i = 0; i < open[pair]; i++) (closing += ' ') += kClosing[pair];
    }
    if (closing.empty()) return;
    content += '\n' + closing;    // on a line of its own, as a comment may stand before it
    result.changed = true;
}

} // namespace

bool IsNameOutsideArchive(std::string_view name) {
    for (const std::string_view outside : { "DeviceCMYK", "CMYK", "LZWDecode", "LZW", "JPXDecode", "Crypt" }) {
        if (name == outside) return true;
    }
    return false;
}

ScanForm BestScanForm() {
#if RAYOMD_OPERATORS_AVX2
    static const ScanForm best = RayoMd::Cpu::HasAvx2() ? ScanForm::Avx2 : ScanForm::Sse2;
    return best;
#elif RAYOMD_OPERATORS_SSE2
    return ScanForm::Sse2;
#else
    return ScanForm::Scalar;
#endif
}

ScannedOperators ScanOperators(std::string& content, PdfPageRule rule, Budget& budget, ScanForm form) {
    return OperatorPass(content, rule, budget, form).Run();
}

} // namespace TinyPdf::Internal
