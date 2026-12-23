// SPDX-License-Identifier: Apache-2.0

#pragma once

// PPTX output: a deck (deck.h) as an Office Open XML PresentationML package, a slide each, its text
// editable, its shapes where the slide's layout as PDF has them (LayOutDeck, slides.h). Contract:
// docs/development/native_pptx.md. Built at -Os.

#include "rayomd/tiny_pdf.h"
#include "export_shared.h"

#include <string>
#include <vector>

namespace TinyPdf::Internal {

// BuildPptx's package before the ZIP, for the tests and the fuzz target; its slides packed as they come with `ahead`.
BuildResult BuildPptxEntries(const std::string& markdown, const PdfOptions& options, std::vector<PackageEntry>& entries,
    PackAhead* ahead = nullptr, EntriesFor use = EntriesFor::Reading);

} // namespace TinyPdf::Internal
