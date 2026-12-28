// SPDX-License-Identifier: Apache-2.0

#pragma once

// DOCX output (docs/development/native_docx.md): the same parse the PDF renderers draw, written as
// WordprocessingML in named styles, with lists, notes, links, pictures and a table of contents,
// without any PDF layout. BuildDocx and BuildBookDocx (rayomd/tiny_pdf.h) zip what these give.

#include "rayomd/tiny_pdf.h"
#include "export_shared.h"

#include <memory>
#include <vector>

namespace TinyPdf::Internal {

class ReferenceTrace;

// Every part of the DOCX in package order ([Content_Types].xml first), uncompressed: BuildDocx
// zips them (ZipPackage); the tests and the fuzz target read them.
BuildResult BuildDocxEntries(const std::string& markdown, const PdfOptions& options, std::vector<PackageEntry>& entries);
BuildResult BuildBookDocxEntries(const Book& book, const PdfOptions& options, std::vector<PackageEntry>& entries);

// A top-level block of the Markdown, or a footnote's definition, and its markup in a DOCX's body. What a caption belongs to is
// one block with it, and so are the parts of a paragraph that formulas with labels cut in pieces.
struct DocxBlock {
    size_t source = 0;      // its lines: bytes [source, sourceEnd) of the Markdown
    size_t sourceEnd = 0;
    size_t begin = 0;       // its markup: bytes [begin, end) of word/document.xml, a note's of its part
    size_t end = 0;
};
struct DocxSource {
    std::vector<DocxBlock> body;     // in document order; markup in none of them was generated
    std::vector<DocxBlock> notes;    // of word/endnotes.xml or word/footnotes.xml
    std::shared_ptr<const ReferenceTrace> references;   // with the document's names (reference_trace.h); null when it has none
};

// BuildDocxEntries for a viewer in which the document is edited where it is shown (rayomd-gui): the
// same parts, with where their text comes from in the Markdown, for its eyes only, never for a file.
// In the body and the notes, offsets count from the `source` of the DocxBlock around them:
//   <w:p s="B" e="E">     the paragraph's content is the Markdown's [B, E), without its markers
//   <w:t s="B">           its text is copied from B on, byte for byte
//   <w:t s="B" e="E">     (w:tab, w:br alike) one thing written as [B, E): an escape, a character
//                         reference, the line end between two lines of a paragraph
//   <w:src s="B" e="E"/>  the formula, picture or note reference that follows is written as [B, E), or the text in place of
//                         a missing picture that is a block or has no words
// A reference, "@fig:x" or a group "[@fig:a; @fig:b]", is one thing, however many w:t it has: all name it. A caption's
// content is its words, wherever they are written; the "Figure 1: " before them is text without a place.
// Text without them has no place in the Markdown of its own (generated, from an embedded note, or
// from HTML blocks). Only the engine library has it (docx_source.h).
//
// `session` keeps what the build made for the next build of the same document (an editor's preview):
// a top-level block whose lines, and what the ones before it left behind, are as they were takes its
// markup from it instead of being written again. The parts are byte for byte those made without one.
// One thread at a time; for the document's entry `held`, which it shares.
class DocxSession {
public:
    DocxSession();
    ~DocxSession();
    DocxSession(const DocxSession&) = delete;
    DocxSession& operator=(const DocxSession&) = delete;

    struct Kept;                  // docx_body.h
    std::unique_ptr<Kept> kept;   // null before the first build
};
BuildResult BuildDocxEntriesWithSource(const std::string& markdown, const PdfOptions& options,
    std::vector<PackageEntry>& entries, DocxSource& source, DocxSession* session = nullptr);

} // namespace TinyPdf::Internal
