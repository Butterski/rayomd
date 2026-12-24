// SPDX-License-Identifier: Apache-2.0
// From RayoPDF (Apache-2.0, same authors), src/pdf/document.h at commit 90736c6, cut to what pdf_page.cpp needs.
// A fix to either belongs in both.
// The PDF object layer (ISO 32000-1 sections 7.5-7.7): cross-reference tables and
// streams, object streams, hybrid files and /Prev chains (cycle-checked), a single-pass repair
// scan when the cross-reference data is unusable, decoded streams, and the page tree with
// inherited attributes.
//
// Objects are parsed on first use and live in the document's arena as long as it does; every
// value and string view returned stays valid until the Document goes. A Document is used by one
// thread at a time (const member functions fill caches).
//
// Hostile input: what a file can have done again and again is charged to one budget (budget.h), and the values, tables and
// object streams kept are to its memory. Besides, value nesting is at most 64, reference chains 32, /Prev chains and the
// page tree are cycle-checked, a page tree is at most 64 levels deep, and a decoded stream at most `limit` bytes. Every
// limit fails closed.
#pragma once

#include "budget.h"
#include "filters.h"
#include "value.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace RayoPdf {

// A rectangle in default user space, normalized so that x0 <= x1 and y0 <= y1.
struct PdfRect {
    double x0 = 0;
    double y0 = 0;
    double x1 = 0;
    double y1 = 0;

    double Width() const { return x1 - x0; }
    double Height() const { return y1 - y0; }
};

enum class OpenStatus : uint8_t {
    Ok,
    NotPdf,            // no "%PDF-" header in the first 1024 bytes and no object found by scanning
    Corrupt,           // no catalog with a readable page tree, even after repair
    Encrypted,         // with or without a password
    TooLarge,          // past a limit (more than kMaxObjects objects, or the budget)
};

class Document {
public:
    static constexpr uint32_t kMaxObjects = 8u << 20;
    static constexpr size_t kDefaultStreamLimit = size_t(64) << 20;

    // Reads `bytes`, a whole PDF file that the caller keeps alive and unchanged while the
    // Document lives. `out` is set only for OpenStatus::Ok.
    // `budget` lives as long as the Document. Everything below charges it; once it is spent, objects not read yet are
    // null, so that nothing learnt from then on holds.
    static OpenStatus Open(std::string_view bytes, Budget& budget, std::unique_ptr<Document>& out);
    ~Document();
    Document(const Document&) = delete;
    Document& operator=(const Document&) = delete;

    std::string_view Bytes() const;
    // The catalog (/Root), resolved.
    const PdfValue& Catalog() const;

    // Object `num` (any generation), parsed on first use; null when free, missing or unreadable.
    const PdfValue& Object(uint32_t num) const;
    // `value`, or the object a reference names (followed through up to 32 references); null for a
    // missing object or a generation that does not match.
    const PdfValue& Resolve(const PdfValue& value) const;
    // Entry `key` of the dictionary or stream `dict` as it stands, unresolved; nullptr when absent.
    const PdfValue* Entry(const PdfValue& dict, std::string_view key) const;
    // Entry `key` of the dictionary or stream `dict` (itself resolved first), resolved; null when
    // absent.
    const PdfValue& Get(const PdfValue& dict, std::string_view key) const;
    // A number, resolved; false for anything else or a non-finite value.
    bool Number(const PdfValue& value, double& out) const;
    // An array of four numbers, resolved and normalized; false for anything else.
    bool Rect(const PdfValue& value, PdfRect& out) const;

    // The data of `stream` (resolved) run through every filter of /Filter with its
    // /DecodeParms, at most `limit` bytes, into `out` (replaced). Decoding stops before the first
    // image filter (Unsupported, `out` holding the data that filter would read).
    StreamStatus StreamData(const PdfValue& stream, std::string& out, size_t limit = kDefaultStreamLimit) const;
    int PageCount() const;
    // Page `index` (0-based) as the page tree orders the leaves; null for an index out of range.
    const PdfValue& PageDict(int index) const;
    // Inherited attributes. CropBox defaults to the MediaBox (itself US Letter by default) and is
    // clipped to it; Rotate is normalized to 0, 90, 180 or 270; Resources is null when the page
    // has none.
    PdfRect CropBox(int index) const;
    int Rotate(int index) const;
    const PdfValue& Resources(int index) const;
    // The page's content: its /Contents stream, or the streams of a /Contents array joined with
    // a newline, decoded. The worst status of its streams.
    StreamStatus PageContent(int index, std::string& out) const;

private:
    struct Impl;
    explicit Document(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

} // namespace RayoPdf
