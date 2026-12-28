// SPDX-License-Identifier: Apache-2.0

#pragma once

// The one pass over the operators of a page that is copied (pdf_page.h): it keeps them from acting on what stands around the
// form they become, and tells whether PDF/A and PDF/UA allow them. Built at -O2: it reads every byte of every content stream.

#include "pdf_read/budget.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace TinyPdf::Internal {

// What the PDF being written promises (PdfOptions::pdfa, pdfua) and so asks of the pages it takes.
enum class PdfPageRule : uint8_t {
    Any,
    Archive,          // PDF/A
    ArchiveTagged,    // PDF/UA
};

// Colours an sRGB output intent does not explain, and filters that PDF/A forbids or binds to rules not checked here.
bool IsNameOutsideArchive(std::string_view name);

// How the pass finds the bytes it stops at: one by one, which is the reference, or 64 at once. All find the same (core
// check 168).
enum class ScanForm : uint8_t { Scalar, Sse2, Avx2 };
// The fastest this CPU has.
ScanForm BestScanForm();

struct ScannedOperators {
    bool changed = false;
    bool refused = false;    // by the rule; `content` is then as far as the pass came
};

// Closes what a content stream leaves open, and blanks what closes something it did not open: on a page viewers pass over
// that, but in a form it could act on the state around it. States, text, compatibility sections and marked content are held
// to this. No operator stands in an array, a dictionary or the head of an inline image, so one of theirs is blanked there,
// whatever a viewer would make of it.
// `rule` refuses colours in CMYK, PostScript, compatibility sections and interpolated inline images, and with tags artifacts,
// which may not stand inside of the figure the page becomes.
// Charges `budget` for every byte and every stop; once that is spent nothing here holds.
ScannedOperators ScanOperators(std::string& content, PdfPageRule rule, RayoPdf::Budget& budget, ScanForm form = BestScanForm());

} // namespace TinyPdf::Internal
