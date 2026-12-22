// SPDX-License-Identifier: Apache-2.0

// A one-page document built through rayomd::engine in every format, as another front end builds it.

#include "rayomd/tiny_pdf.h"

#include <cstddef>
#include <cstdio>
#include <string>
#include <string_view>

namespace {

class FirstPage final : public TinyPdf::PngPages {
public:
    bool Page(size_t index, size_t, const std::string& page) override {
        if (index == 0) png = page;
        return true;
    }
    std::string png;
};

bool Check(const char* format, const TinyPdf::BuildResult& result, const std::string& bytes, std::string_view start) {
    const bool ok = result.Ok() && bytes.compare(0, start.size(), start) == 0;
    std::printf("engine consumer: %s %s, %zu bytes\n", format, ok ? "ok" : "failed", bytes.size());
    return ok;
}

} // namespace

int main() {
    const std::string markdown = "# Engine consumer\n\nHello.\n";
    const TinyPdf::PdfOptions options;
    constexpr std::string_view zip("PK\x03\x04", 4);
    std::string out;
    bool ok = Check("PDF", TinyPdf::BuildPdf(markdown, options, out), out, "%PDF-");
    ok = Check("EPUB", TinyPdf::BuildEpub(markdown, options, out), out, zip) && ok;
    ok = Check("DOCX", TinyPdf::BuildDocx(markdown, options, out), out, zip) && ok;
    ok = Check("PPTX", TinyPdf::BuildPptx(markdown, options, out), out, zip) && ok;
    ok = Check("ODT", TinyPdf::BuildOdt(markdown, options, out), out, zip) && ok;
    ok = Check("HTML", TinyPdf::BuildHtml(markdown, options, out), out, "<!DOCTYPE html>") && ok;
    FirstPage pages;
    ok = Check("PNG", TinyPdf::BuildPng(markdown, options, pages), pages.png, "\x89PNG") && ok;
    return ok ? 0 : 1;
}
