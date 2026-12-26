// SPDX-License-Identifier: Apache-2.0

#pragma once

// Where the text of a DOCX's body comes from in its Markdown (docx.h's BuildDocxEntriesWithSource),
// for a viewer that lets its user edit the document where it is shown: rayomd-gui. The body's writer
// (docx_body.cpp) tells which block it writes; the text of each paragraph, a Block's, is then found
// again in the lines the block came from: every line of a block's text is a line of the Markdown
// without the markers in front of it, so the longest end of a line that the text goes on with is it.
// A text that CrossReference wrote is looked for as it was typed (reference_trace.h).
// What the lines do not have byte for byte (HTML blocks, embedded notes, generated text) has no
// source and is not marked. Compiled in the engine library and the core tests only
// (RAYOMD_VIEWER); the command lines carry none of it. Built at -Os.

#include "rayomd/tiny_pdf.h"
#include "inline_trace.h"
#include "markdown_parser.h"
#include "reference_trace.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace TinyPdf::Internal::Docx {

class SourceText {
public:
    // `markdown` is the document, as its user has it; under Obsidian's dialect the blocks were parsed
    // from the text its syntax was turned into, which is made again here (within the build's
    // DialectScope and EmbedScope).
    SourceText(const std::string& markdown, const Footnotes& notes);
    SourceText(const SourceText&) = delete;
    SourceText& operator=(const SourceText&) = delete;

    // ---- where the writer is --------------------------------------------------------------------
    // A top-level block (Block::sourceLine) begins: false for one without lines of its own. From here
    // on texts are looked for in its lines, in order. A caption has those of its paragraph and of `next`,
    // the block after it, whose caption it then is.
    bool EnterBlock(const Block& block, const Block* next);
    // Whether a top-level block's lines are among those of the last one entered: its caption, what it is
    // the caption of, or the next part of a paragraph that formulas with labels cut in pieces.
    bool GoesOn(const Block& block) const;
    // The Markdown's bytes that are the lines of the blocks from `first` to `last`; false without any.
    bool LinesOf(const Block& first, const Block& last, size_t& begin, size_t& end) const;
    // Note `number` begins: its definition's lines.
    bool EnterNote(size_t number);
    // The Markdown's bytes [Begin(), End()) are the block's or note's lines; offsets written into the
    // DOCX count from Begin().
    size_t Begin() const { return base_; }
    size_t End() const { return baseEnd_; }

    // ---- the paragraph about to be written ------------------------------------------------------
    // Each finds the paragraph's content and leaves its range for TakeRange, and what its text comes
    // from for ForEachPiece.
    void Text(std::string_view text);                    // a paragraph's or an item's Block text
    void Title(std::string_view text);                   // a callout's
    void Heading(const Block& block);
    void Table(const Block& block);                      // before its cells
    void Cell(size_t row, size_t column, std::string_view text, bool visible);   // `visible`: Block::hasMath
    void Code(std::string_view text);                    // before its lines
    void CodeLine(std::string_view line);                // a part of Code's text
    // A formula, picture, diagram or rule: its lines, or what `written`, the block's text, was typed as.
    void Whole(BlockType type, std::string_view written = {});
    // The range the last of those found, once; false when it found none.
    bool TakeRange(size_t& begin, size_t& end);

    // ---- its runs -------------------------------------------------------------------------------
    // ParseInlineRuns(part, runs), `part` a part of Text's (or Cell's) text.
    void Parse(std::string_view part, InlineRuns& runs);
    // A stretch of a text the writer writes: `piece` with `from` and `size` in the Markdown, or null for
    // one that has no source.
    struct Piece {
        size_t from = 0;
        size_t size = 0;
        bool copied = false;
    };
    // fn(stretch, piece) for `text`, a view of the runs' text, the Block's or Code's, in order.
    template <typename Fn>
    void ForEachPiece(std::string_view text, const Fn& fn) const {
        const Traced* traced = Holds(runs_, text) ? &runs_ : Holds(block_, text) ? &block_ : nullptr;
        size_t at = 0;
        if (traced != nullptr) {
            const size_t offset = static_cast<size_t>(text.data() - traced->data);
            for (size_t index = First(*traced, offset); index < traced->pieces.size() && at < text.size(); index++) {
                const InlinePiece& piece = traced->pieces[index];
                if (piece.at >= offset + text.size()) break;
                const size_t begin = piece.at > offset ? piece.at - offset : 0;
                const size_t end = std::min(text.size(), static_cast<size_t>(piece.at) + piece.length - offset);
                if (begin > at) fn(text.substr(at, begin - at), static_cast<const Piece*>(nullptr));
                Piece part;
                part.copied = piece.copied;
                part.from = piece.from + (piece.copied ? offset + begin - piece.at : 0);
                part.size = piece.copied ? end - begin : piece.size;
                fn(text.substr(begin, end - begin), &part);
                at = end;
            }
        }
        if (at < text.size()) fn(text.substr(at), static_cast<const Piece*>(nullptr));
    }

private:
    // A text and what its bytes come from, in the Markdown's offsets, in order.
    struct Traced {
        const char* data = nullptr;
        size_t size = 0;
        std::vector<InlinePiece> pieces;
        void Clear() { data = nullptr; size = 0; pieces.clear(); }
    };
    static bool Holds(const Traced& traced, std::string_view text) {
        return traced.data != nullptr && text.data() >= traced.data && text.data() + text.size() <= traced.data + traced.size;
    }
    static size_t First(const Traced& traced, size_t offset);

    using Typed = ReferenceTrace::Typed;

    std::string_view Line(size_t line) const;            // of the parsed text, without its line end
    size_t LineAt(size_t offset) const;
    void Starts(std::string_view line, std::vector<uint32_t>& starts) const;
    size_t MatchLine(std::string_view text, size_t at, size_t line, size_t start, std::vector<InlinePiece>& pieces) const;
    bool MatchText(std::string_view text, size_t line, std::vector<InlinePiece>& pieces, size_t& last);
    bool MatchVisible(std::string_view raw, std::vector<InlinePiece>& rawPieces, std::string_view visible, bool special,
        std::vector<InlinePiece>& pieces);
    size_t FindLine(BlockType type) const;
    void SetBlock(std::string_view text, std::vector<InlinePiece>& pieces);
    const std::vector<Typed>* TypedAs(std::string_view text) const { return references_ != nullptr ? references_->Find(text) : nullptr; }
    static const Typed* CaptionOf(const std::vector<Typed>* typed);
    template <typename Matches>
    bool MatchTyped(std::string_view text, const Matches& matches);
    bool StandsBefore(std::string_view text, const Typed& typed);
    bool FindPart(std::string_view text, const Typed& typed);
    bool FindListing(std::string_view text, const Typed& typed);
    void SetTyped(std::string_view text, const Typed& typed);
    void ToOriginal(std::vector<InlinePiece>& pieces) const;
    size_t Original(size_t offset, bool end) const;
    void MapLine(size_t line, std::vector<InlinePiece>& pieces) const;
    void SetRange(size_t begin, size_t end);

    const std::string& original_;
    std::string rewritten_;                 // Obsidian's syntax turned into RayoMD's; empty when nothing was
    std::string_view text_;                 // what the blocks were parsed from: original_ or rewritten_
    const Footnotes& notes_;
    std::vector<uint32_t> lines_;           // where each line of text_ starts, then its size
    std::vector<uint32_t> originalLines_;   // those of original_, when it is not text_
    std::vector<uint32_t> noteLines_;       // the line of note N's definition at [N - 1]; kNoSourceLine without
    bool noteLinesFound_ = false;

    const ReferenceTrace* references_;      // null in a document without names

    size_t base_ = 0;
    size_t baseEnd_ = 0;
    size_t first_ = 0;                      // the first line of the block
    size_t cursor_ = 0;                     // the first one no text has taken yet
    size_t caption_ = 0;                    // the first one no caption has: they stand before or behind what they belong to
    size_t end_ = 0;                        // the line after its last
    const Typed* part_ = nullptr;           // the last part found of a paragraph in pieces, and where that begins
    size_t partLine_ = 0;
    size_t budget_ = 0;                     // lines the block's texts may still look at
    size_t tableLine_ = kNoLine;            // the header of the table whose cells come
    bool ranged_ = false;
    size_t rangeBegin_ = 0;
    size_t rangeEnd_ = 0;
    Traced block_;
    Traced runs_;
    std::string blockText_;                 // the text of a cell or heading that block_ views
    // Kept from text to text for their room.
    std::vector<InlinePiece> pieces_, typed_, trace_, rawPieces_;
    std::vector<uint32_t> starts_;
    std::string raw_;
    InlineRuns scratch_;

    static constexpr size_t kNoLine = static_cast<size_t>(-1);
};

} // namespace TinyPdf::Internal::Docx
