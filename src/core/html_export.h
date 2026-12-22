// SPDX-License-Identifier: Apache-2.0

#pragma once

// HTML output (docs/development/native_html.md): the parse every format takes, written by the
// EPUB's body writer (epub_xhtml.h) as one self-contained page, of a document or of a book, or as a
// folder of linked pages, one a file of a book. BuildHtml, BuildBookHtml and BuildBookSite
// (rayomd/tiny_pdf.h) are the interface; the tests read what follows.

#include "rayomd/tiny_pdf.h"

#include <string>
#include <vector>

namespace TinyPdf::Internal {

struct ParsedFile;

// The file names of a site's pages, one for each of `files` (a book's, their paths normalized in
// `paths` by ParsedFile::bookIndex): the path in the book's `directory` without its extension, '-'
// between folders and for what a file name may not hold, then ".html"; a path outside the folder
// gives its last name. No two are the same in any letter case, and none is "index.html": a
// repeated one is numbered ("index-1.html").
std::vector<std::string> SitePageNames(const std::vector<ParsedFile>& files, const std::vector<std::string>& paths,
    const std::string& directory);

} // namespace TinyPdf::Internal
