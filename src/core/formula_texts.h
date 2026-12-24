// SPDX-License-Identifier: Apache-2.0

#pragma once

// What a tagged PDF says of its formulas (docs/development/native_tagged_pdf.md): each TeX's words, as the /Alt of
// its Formula elements, and its MathML, a file that they name. Built at -Os.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace TinyPdf::Internal {

struct MathParseResult;

class FormulaTexts {
public:
    // One TeX's, the same object for each of its formulas while this lives.
    struct Text {
        // " /Alt (...)" in the entries, [alt, altEnd).
        uint32_t alt = 0;
        uint32_t altEnd = 0;
        // Its MathML in `mathml`, [begin, end), empty past the budget; and its file, from the first formula that is shown.
        uint32_t begin = 0;
        uint32_t end = 0;
        int file = -1;
        // The words where /Alt is not them as they are, and where in them the number of an equation begins.
        std::string words;
        size_t number = 0;
    };

    // The /Alt go to the end of `entries`, which others write to as well.
    explicit FormulaTexts(std::string& entries) : entries_(entries) {}
    // In words (spoken_math.h), or for another language than English as a line of text (math_plain.h).
    void SetEnglish(bool english) { english_ = english; }

    // What is said of `tex`, whose parse is `parsed`. A formula with a command the parser does not know has its TeX as
    // its /Alt and no MathML.
    Text& Of(std::string_view tex, bool display, const MathParseResult& parsed);
    // What the /Alt of `text` says.
    std::u16string Said(const Text& text) const;

    // The file of `text`, which a formula that is shown names; -1 for none.
    int FileOf(Text& text);
    size_t FileCount() const { return files_.size(); }
    std::string_view MathMl(size_t file) const {
        return std::string_view(mathml_).substr(files_[file].first, files_[file].second - files_[file].first);
    }
    // The files' specifications as objects: file n's is object first + 2n, and its stream the one after it.
    void WriteSpecifications(int first);
    std::string_view Specification(size_t file) const {
        const size_t begin = file == 0 ? 0 : specificationEnds_[file - 1];
        return std::string_view(specifications_).substr(begin, specificationEnds_[file] - begin);
    }

private:
    std::string& entries_;
    std::unordered_map<std::string, Text> texts_;   // by TeX, and whether it is displayed
    std::string key_;                               // kept from formula to formula, as `words_`
    std::string words_;
    std::string mathml_;
    std::vector<std::pair<uint32_t, uint32_t>> files_;   // their ranges of `mathml_`
    std::string specifications_;
    std::vector<size_t> specificationEnds_;
    bool english_ = true;
};

} // namespace TinyPdf::Internal
