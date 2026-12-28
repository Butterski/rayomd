// SPDX-License-Identifier: Apache-2.0

#pragma once

// What the texts that CrossReference (crossref.h) wrote were typed as, for a viewer that lets its user edit the document
// where it is shown (docx_source.h): "see [fig. 1](#fig:x)" was "see @fig:x", the words of "Figure 1: words" stand in
// "![words](x.png){#fig:x}". And the names of a build, so that the viewer can tell what a paragraph it is about to change will
// show. Implemented in crossref.cpp, in the engine library and the core tests only (RAYOMD_VIEWER).

#include "inline_trace.h"
#include "markdown_parser.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace TinyPdf::Internal {

class ReferenceTrace {
public:
    ReferenceTrace();
    ~ReferenceTrace();
    ReferenceTrace(const ReferenceTrace&) = delete;
    ReferenceTrace& operator=(const ReferenceTrace&) = delete;

    // While it lives, a CrossReference on this thread notes what it does in `trace`.
    class Scope {
    public:
        explicit Scope(ReferenceTrace& trace);
        ~Scope();
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        ReferenceTrace* outer_;
    };
    static ReferenceTrace* Current();

    // The text of a block before CrossReference.
    struct Typed {
        // Text: with references. Part: a stretch of a paragraph that formulas with labels cut in pieces, or one of these
        // formulas. Caption: the words of a caption, in its figure or in a paragraph of its own. Listing: the words in
        // caption="..." of a fence.
        enum Kind : uint8_t { Text, Part, Caption, Listing };

        Kind kind = Text;
        std::string text;                    // as the parser had it; a Listing's name, a blank and the words
        size_t begin = 0, end = 0;           // what of it the block shows
        std::vector<InlinePiece> pieces;     // where in `text` the block's text comes from; what is generated has none
        uint32_t line = kNoSourceLine;       // of a top-level caption, where its paragraph or fence begins
        uint32_t lines = 0;
    };
    // Those of a block's text as it is now: none for one that was left as it was, several, at most kMaxTyped, where different
    // texts became the same.
    static constexpr size_t kMaxTyped = 4096;
    const std::vector<Typed>* Find(std::string_view written) const;

    // Whether the document named anything.
    bool Named() const { return kept_ != nullptr; }
    // `markdown`, the inline Markdown of a paragraph, with its references written as the build would have; `pieces`, if given,
    // cover the result in order: what is copied, and each reference or group as one thing. `plain`: `markdown` is what a
    // heading shows, and so is the result.
    std::string Write(std::string_view markdown, std::vector<InlinePiece>* pieces = nullptr, bool plain = false) const;

    // For crossref.cpp: the names of the build, and what it made of a block's text.
    struct Kept;
    void Note(std::string_view written, Typed&& typed);
    std::unique_ptr<const Kept> kept_;

private:
    std::unordered_map<std::string, std::vector<Typed>> typed_;
};

} // namespace TinyPdf::Internal
