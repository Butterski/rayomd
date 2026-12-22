// SPDX-License-Identifier: Apache-2.0

#include "math_text.h"

#include "math_parser.h"

namespace TinyPdf::Internal {
namespace {

// MathDelimiter as text; kDelimNone empty.
constexpr const char* kDelimiterText[kDelimCount] = {
    "", "(", ")", "[", "]", "{", "}", "|", "\xE2\x80\x96", "\xE2\x9F\xA8", "\xE2\x9F\xA9", "\xE2\x8C\x8A",
    "\xE2\x8C\x8B", "\xE2\x8C\x88", "\xE2\x8C\x89", "/", "\\", "\xE2\x86\x91", "\xE2\x86\x93", "\xE2\x86\x95",
    "\xE2\x87\x91", "\xE2\x87\x93", "\xE2\x87\x95"};

constexpr const char* kAccentText[kAccentCount] = {
    "\xCC\x82", "\xCC\x8C", "\xCC\x83", "\xCC\x81", "\xCC\x80", "\xCC\x87", "\xCC\x88",
    "\xCC\x86", "\xCC\x85", "\xCC\x8A", "\xE2\x83\x97", "\xE2\x83\x9B", "\xCC\x82", "\xCC\x83"};

} // namespace

const char* DelimiterText(unsigned delimiter) {
    return delimiter < kDelimCount ? kDelimiterText[delimiter] : "";
}

const char* AccentText(unsigned accent) {
    return kAccentText[accent < kAccentCount ? accent : 0];
}

uint32_t NegatedRelation(uint32_t cp) {
    static constexpr uint32_t kPairs[][2] = {
        {'<', 0x226E}, {'=', 0x2260}, {'>', 0x226F}, {0x2203, 0x2204}, {0x2208, 0x2209}, {0x220B, 0x220C},
        {0x2223, 0x2224}, {0x2225, 0x2226}, {0x223C, 0x2241}, {0x2243, 0x2244}, {0x2245, 0x2247},
        {0x2248, 0x2249}, {0x2261, 0x2262}, {0x2264, 0x2270}, {0x2265, 0x2271}, {0x2272, 0x2274},
        {0x2273, 0x2275}, {0x227A, 0x2280}, {0x227B, 0x2281}, {0x2282, 0x2284}, {0x2283, 0x2285},
        {0x2286, 0x2288}, {0x2287, 0x2289}, {0x22A2, 0x22AC}, {0x22A8, 0x22AD}};
    for (const auto& pair : kPairs)
        if (pair[0] == cp) return pair[1];
    return 0;
}

} // namespace TinyPdf::Internal
