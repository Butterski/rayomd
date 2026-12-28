// SPDX-License-Identifier: Apache-2.0

#include "formula_texts.h"

#include "math_parser.h"
#include "math_plain.h"
#include "mathml.h"
#include "spoken_math.h"
#include "text_string.h"
#include "xml_text.h"
#include "../common/text_utils.h"

#include <algorithm>

namespace TinyPdf::Internal {
namespace {

// The MathML of a document's formulas; those past it have their words alone.
constexpr size_t kMaxMathMlBytes = 64u << 20;

// What an /Alt entry is besides a literal string's text.
constexpr std::string_view kAltBefore = " /Alt (";
constexpr std::string_view kAltAfter = ")";

// Words as an /Alt, cut at a blank past its limit; what they end with from `number` on is kept.
std::u16string Cut(std::string_view words, size_t number) {
    if (words.size() <= kMaxTextUnits) return Utf16(words, kMaxTextUnits * 2);   // no more units than bytes
    std::u16string text = Utf16(words.substr(0, number), kMaxTextUnits * 2);
    std::u16string tag = Utf16(words.substr(number));
    if (text.size() + tag.size() > kMaxTextUnits) {
        if (tag.size() > kMaxTextUnits / 2) tag.clear();
        text.resize(First(text, kMaxTextUnits - tag.size()).size());
        if (const size_t blank = text.rfind(u' '); blank != std::u16string::npos) text.resize(blank);
    }
    return text + tag;
}

} // namespace

FormulaTexts::Text& FormulaTexts::Of(std::string_view tex, bool display, const MathParseResult& parsed) {
    key_.assign(tex);
    key_ += display ? '\1' : '\0';
    const auto [found, added] = texts_.try_emplace(key_);
    Text& text = found->second;
    if (!added) return text;

    words_.clear();
    const bool source = HasUnknownCommand(parsed);
    size_t number = 0;
    if (!source && !english_) AppendPlainMath(words_, tex, parsed, number);
    if (source || (english_ && !AppendSpokenMath(words_, parsed, number))) {
        words_ = tex;   // its lines on one: a text string has no line ends (AppendUnit)
        std::replace_if(words_.begin(), words_.end(), [](char c) { return c == '\n' || c == '\r' || c == '\t'; }, ' ');
        number = parsed.tag != 0 ? std::min(words_.rfind("\\tag"), words_.size()) : words_.size();
    }
    text.alt = static_cast<uint32_t>(entries_.size());
    if (words_.size() <= kMaxTextUnits && RayoMd::Text::IsPlainLiteral(words_)) {
        entries_ += kAltBefore;
        entries_ += words_;
        entries_ += kAltAfter;
    } else {
        text.words = words_;
        text.number = number;
        entries_ += " /Alt ";
        AppendTextString(entries_, Cut(words_, number));
    }
    text.altEnd = static_cast<uint32_t>(entries_.size());

    text.begin = text.end = static_cast<uint32_t>(mathml_.size());
    if (!source && mathml_.size() < kMaxMathMlBytes && AppendPlainMathMl(mathml_, parsed, display)) {
        text.end = static_cast<uint32_t>(mathml_.size());
    }
    return text;
}

std::u16string FormulaTexts::Said(const Text& text) const {
    if (!text.words.empty()) return Cut(text.words, text.number);
    const size_t begin = text.alt + kAltBefore.size();
    return Utf16(std::string_view(entries_).substr(begin, text.altEnd - kAltAfter.size() - begin));
}

int FormulaTexts::FileOf(Text& text) {
    if (text.file < 0 && text.begin != text.end) {
        text.file = static_cast<int>(files_.size());
        files_.emplace_back(text.begin, text.end);
    }
    return text.file;
}

void FormulaTexts::WriteSpecifications(int first) {
    specificationEnds_.reserve(files_.size());
    XmlTail out(specifications_);
    for (size_t file = 0; file < files_.size(); file++) {
        const uint64_t stream = static_cast<uint64_t>(first) + file * 2 + 1;
        out.Lit("<< /Type /Filespec /F (formula.mml) /UF (formula.mml) /Desc (MathML) /AFRelationship /Supplement /EF << /F ");
        out.Unsigned(stream);
        out.Lit(" 0 R /UF ");
        out.Unsigned(stream);
        out.Lit(" 0 R >> >>");
        specificationEnds_.push_back(out.Size());
    }
}

} // namespace TinyPdf::Internal
