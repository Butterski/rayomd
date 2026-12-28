// SPDX-License-Identifier: Apache-2.0

#pragma once

// Where the text of inline Markdown comes from: the parse of ParseInlineRuns with the bytes of its
// input that each byte of the text it gives stands for. A viewer that edits a document where it
// shows it (docx_source.h) turns a change of the text into one of the Markdown with them.
// inline_trace.cpp compiles inline_markdown.cpp a second time with these notes in it, in the engine
// library and the core tests only (RAYOMD_VIEWER), as session_parse.cpp does with
// markdown_parser.cpp: the parser that every build runs has none of them.

#include "inline_markdown.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace TinyPdf::Internal {

// text[at, at + length) stands for input[from, from + size). `copied`: byte for byte (a line feed
// in a code span as a space); else one thing that is changed or deleted whole, such as an escape,
// a character reference, a formula, a footnote reference or an image's alt text.
struct InlinePiece {
    uint32_t at = 0;
    uint32_t length = 0;
    uint32_t from = 0;
    uint32_t size = 0;
    bool copied = false;
};

// The text of a picture without words, for its place: one of no bytes would have none.
constexpr char kNoWords = '\x0E';
// Leaves these marks out of a text that shows no pictures.
void DropWordless(InlineRuns& shown, std::vector<InlinePiece>& pieces);

// ParseInlineRuns(input, out) for text whose status symbols and images are kept (KeepSymbolsScope,
// KeepPicturesScope), footnote references read by `notes` (FootnoteLabels) when there are any. `pieces` cover out.text in its
// order without a gap; input between them is markup.
void TraceInlineRuns(std::string_view input, InlineRuns& out, std::vector<InlinePiece>& pieces,
    const std::unordered_map<std::string, int>* notes = nullptr);

// `inner`, pieces that come from a text (its bytes counted from `shift` on), whose own bytes come from where `outer` says: adds
// to `out` the pieces `inner` makes of that. What outer lacks (a destination the parser put in) stays without a source.
void ComposePieces(const std::vector<InlinePiece>& inner, size_t shift, const std::vector<InlinePiece>& outer,
    std::vector<InlinePiece>& out);

// The notes one parse takes, at the places inline_markdown.cpp names with RAYOMD_TRACE.
class InlineTrace {
public:
    InlineTrace(std::string_view input, const std::string& text);
    ~InlineTrace();   // keeps the pieces for Nested or TraceInlineRuns
    InlineTrace(const InlineTrace&) = delete;
    InlineTrace& operator=(const InlineTrace&) = delete;
    static InlineTrace& Current();

    // The parse goes on at input[from]: what it appended since the last step stands for the input it
    // passed, unless Copied, Thing or Nested said which bytes of it.
    void Step(size_t from);
    // The text's last `length` bytes are input[from, from + length).
    void Copied(size_t from, size_t length);
    // The text from `at` on stands for input[from, from + size).
    void Thing(size_t from, size_t size, size_t at);
    // The text just appended is that of the parse that ended last, of `label`, a part of the input.
    void Nested(std::string_view label);

private:
    void Add(InlinePiece piece);

    std::string_view input_;
    const std::string& text_;
    InlineTrace* outer_;
    size_t at_ = 0;
    size_t from_ = 0;
    bool noted_ = false;   // the step's text is noted already
    std::vector<InlinePiece> pieces_;
};

} // namespace TinyPdf::Internal
