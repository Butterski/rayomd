// SPDX-License-Identifier: Apache-2.0

// A one-page document built through rayomd::engine as a PDF, an EPUB and a DOCX, as another front
// end builds it.

#include "rayomd/tiny_pdf.h"

#include <cstdio>
#include <string>

int main() {
    TinyPdf::PdfOptions options;
    std::string pdf;
    const TinyPdf::BuildResult result = TinyPdf::BuildPdf("# Engine consumer\n\nHello.\n", options, pdf);
    if (!result.Ok() || result.pages != 1 || pdf.compare(0, 5, "%PDF-") != 0) {
        std::printf("engine consumer: failed\n");
        return 1;
    }
    std::string epub;
    const TinyPdf::BuildResult book = TinyPdf::BuildEpub("# Engine consumer\n\nHello.\n", options, epub);
    if (!book.Ok() || book.pages != 1 || epub.compare(0, 4, "PK\x03\x04") != 0) {
        std::printf("engine consumer: EPUB failed\n");
        return 1;
    }
    std::string docx;
    const TinyPdf::BuildResult word = TinyPdf::BuildDocx("# Engine consumer\n\nHello.\n", options, docx);
    if (!word.Ok() || docx.compare(0, 4, "PK\x03\x04") != 0) {
        std::printf("engine consumer: DOCX failed\n");
        return 1;
    }
    std::printf("engine consumer: ok, %zu bytes of PDF, %zu of EPUB, %zu of DOCX\n", pdf.size(), epub.size(), docx.size());
    return 0;
}
