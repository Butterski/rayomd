// SPDX-License-Identifier: Apache-2.0

// Needs <cstdlib>, <iostream>, <map>, <string>, <vector>, libdeflate.h, ../src/core/docx.h, epub.h, odt.h, pptx.h, packed_parts.h,
// ../src/common/crc32.h, epub_tests (ReadZip, DotPng, TempFolder).
// The pieces of packages deflated ahead (src/core/packed_parts.inc). Documents of every kind that chooses other parts are
// written in each format over the options, once as text and once as a package: every piece a writer calls known has the same
// text wherever it comes, the table's data are that text's, the package's parts are those of the entries, and the entries
// zipped are the package.
// `rayomd-core-tests --packed-parts FILE` writes the texts for scripts/generate_packed_parts.py.
// Included inside the anonymous namespace of tests/core_tests.cpp.

namespace packed_parts_tests {

using TinyPdf::Internal::KnownPart;
using TinyPdf::Internal::KnownSpan;
using TinyPdf::Internal::PackageEntry;
using TinyPdf::Internal::PackedPart;
constexpr size_t kParts = static_cast<size_t>(KnownPart::Count);

// A piece as the writers wrote it first.
struct Text {
    bool found = false;
    std::string text;
    bool last = false;                                         // it ends its entry
    uint8_t after = TinyPdf::Internal::kAfterAny;              // the piece right before it
};

struct Texts {
    Text parts[kParts];

    // Notes the known pieces of `entries`; false where one differs from what it was.
    bool Take(const std::vector<PackageEntry>& entries) {
        for (const PackageEntry& entry : entries) {
            for (size_t index = 0; index < entry.known.size(); index++) {
                const KnownSpan& span = entry.known[index];
                Text& known = parts[static_cast<size_t>(span.part)];
                const std::string text = entry.data.substr(span.at, span.end - span.at);
                const bool last = span.end == entry.data.size();
                if (!known.found) {
                    known = { true, text, last, TinyPdf::Internal::kAfterAny };
                    if (index != 0 && entry.known[index - 1].end == span.at) known.after = static_cast<uint8_t>(entry.known[index - 1].part);
                } else if (known.text != text || known.last != last) {
                    std::cerr << entry.name << ": known piece " << static_cast<int>(span.part) << " is not the same everywhere" << std::endl;
                    return false;
                }
            }
        }
        return true;
    }
};

std::vector<std::string> Documents() {
    const std::string front = "---\ntitle: A title\nauthor: One; Two\nsubject: What\nkeywords: a, b\ndate: 2024-05-06\n---\n";
    return {
        // The usual ones first: what stands before a piece here is what its data may copy from.
        "- item\n", "Text[^1].\n\n[^1]: Note.\n", "- item\n- item[^1]\n\n[^1]: Note.\n", "$x$ text.\n", "$x$ text[^1].\n\n[^1]: Note.\n", "",
        "# Title\n\nText with `code`.\n\n---\n\n# Next\n\n<!-- a note -->\n",
        "# Table\n\n| a | b |\n|---|---|\n| 1 | 2 |\n\n1. one\n\ntext\n\n4. four\n",
        "# A\n\n## B\n\n[TOC]\n\n[link](https://example.org/) and [this](#b)\n\n\\pagebreak\n\n# C[^n]\n\n[^n]: A [link](https://example.org/).\n",
        "![dot](dot.png)\n\n- item[^1]\n\n[^1]: Note.\n", "![dot](dot.png) text\n",
        "$$\\frac{a}{b}$$\n\n```mermaid\ngraph TD; A-->B\n```\n",
        "---\nlang: pl\n---\n# Tytu\xC5\x82\n\n- tekst[^1]\n\n[^1]: Przypis.\n",
        "---\nlang: und\n---\n\ntext\n",
        front + "# Text\n\n> quote\n\n```c\nint a;\n```\n",
        "---\nmarp: true\n---\n<!-- _class: invert -->\n# One\n\n---\n\n# Two\n\n---\n\ntext\n\n<!-- a note -->\n",
        "---\nmarp: true\nsize: 4:3\ntheme: gaia\nclass: gaia\nlang: en\npaginate: true\n---\n# One\n\n<!-- a note -->\n\n---\n\ntext\n",
        "---\nmarp: true\ntheme: uncover\n---\n# One\n\n---\n\ntext\n",
        "---\ntheme: seriph\ncanvasWidth: 1200\nlayout: cover\n---\n# One\n\n---\nlayout: two-cols\n---\n\ntext\n\n::right::\n\nmore\n",
    };
}

// The default options first, then every one that reaches what is written besides the text, alone or with others.
std::vector<TinyPdf::PdfOptions> Options(const std::string& folder) {
    std::vector<TinyPdf::PdfOptions> all;
    const auto add = [&](const auto& set) {
        TinyPdf::PdfOptions options;
        options.sourcePath = folder + "/doc.md";
        set(options);
        all.push_back(options);
    };
    using Options = TinyPdf::PdfOptions;
    add([](Options&) {});
    add([](Options& o) { o.style = TinyPdf::PdfStyle::Modern; });
    add([](Options& o) { o.style = TinyPdf::PdfStyle::Tech; });
    add([](Options& o) { o.margin = TinyPdf::PdfMargin::Wide(); });
    add([](Options& o) { o.margin = TinyPdf::PdfMargin::CustomPoints(30); });
    add([](Options& o) { o.pageSize = TinyPdf::PdfPageSize::Letter(); });
    add([](Options& o) { o.pageSize = { 842.0, 595.0, false }; });
    add([](Options& o) { o.pageNumbers = true; });
    add([](Options& o) { o.blackText = true; });
    add([](Options& o) { o.toc = true; });
    add([](Options& o) { o.toc = true; o.tocDepth = 1; o.numberHeadings = 2; o.pageBreakBeforeLevel = 2; });
    add([](Options& o) { o.footnotes = TinyPdf::FootnotePlacement::Page; });
    add([](Options& o) { o.highlightCode = false; o.diagrams = false; });
    add([](Options& o) { o.slides = TinyPdf::SlideSyntax::Slidev; });
    add([](Options& o) { o.dialect = TinyPdf::MarkdownDialect::Obsidian; });
    for (int32_t TinyPdf::PdfTheme::* color : { &TinyPdf::PdfTheme::headingColor, &TinyPdf::PdfTheme::linkColor, &TinyPdf::PdfTheme::accentColor }) {
        add([color](Options& o) { o.theme.*color = 0x336699; });
    }
    using Palette = TinyPdf::PdfTheme::Palette;
    for (int32_t Palette::* color : { &Palette::fg, &Palette::muted, &Palette::line, &Palette::surface, &Palette::surfaceAlt, &Palette::border,
             &Palette::note, &Palette::accent, &Palette::critical }) {
        add([color](Options& o) { o.theme.palette.*color = 0x336699; });
    }
    for (std::string TinyPdf::PdfTheme::* field : { &TinyPdf::PdfTheme::headerLeft, &TinyPdf::PdfTheme::headerCenter, &TinyPdf::PdfTheme::headerRight,
             &TinyPdf::PdfTheme::footerLeft, &TinyPdf::PdfTheme::footerCenter, &TinyPdf::PdfTheme::footerRight }) {
        add([field](Options& o) { o.theme.*field = "{title} {page} of {pages}"; });
    }
    add([](Options& o) { o.theme.cover = true; });
    add([&](Options& o) { o.theme.logoPath = folder + "/dot.png"; o.theme.headerLeft = "{logo}"; });
    const std::string font = std::string(RAYOMD_TEST_SOURCE_DIR) + "/tests/fuzz/seeds/font/tiny.ttf";
    add([&](Options& o) { o.theme.fontPath = font; });
    add([&](Options& o) { o.theme.fontPath = font; o.embedFonts = true; });
    return all;
}

struct Format {
    const char* name;
    TinyPdf::BuildResult (*entries)(const std::string&, const TinyPdf::PdfOptions&, std::vector<PackageEntry>&);
    TinyPdf::BuildResult (*package)(const std::string&, const TinyPdf::PdfOptions&, std::string&);
};
const Format kFormats[] = {
    { "DOCX", TinyPdf::Internal::BuildDocxEntries, TinyPdf::BuildDocx },
    { "ODT", TinyPdf::Internal::BuildOdtEntries, TinyPdf::BuildOdt },
    { "EPUB", [](const std::string& markdown, const TinyPdf::PdfOptions& options, std::vector<PackageEntry>& entries) {
        return TinyPdf::Internal::BuildEpubEntries(markdown, options, entries); }, TinyPdf::BuildEpub },
    { "PPTX", [](const std::string& markdown, const TinyPdf::PdfOptions& options, std::vector<PackageEntry>& entries) {
        return TinyPdf::Internal::BuildPptxEntries(markdown, options, entries); }, TinyPdf::BuildPptx },
};

// Every document in every format under every option: its known pieces into `texts`, and, with `packages`, its package
// held to its entries.
bool WriteAll(Texts& texts, bool packages) {
    namespace fs = std::filesystem;
    const fs::path folder = epub_tests::TempFolder();
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / "dot.png").string()), epub_tests::DotPng());
    const std::vector<std::string> documents = Documents();
    bool ok = true;
    int set = 0;
    for (const TinyPdf::PdfOptions& options : Options(folder.string())) {
        for (size_t index = 0; index < documents.size() && ok; index++) {
            for (const Format& format : kFormats) {
                const auto failed = [&](const std::string& what) {
                    std::cerr << format.name << " of document " << index << ", options " << set << ": " << what << std::endl;
                    ok = false;
                };
                std::vector<PackageEntry> entries;
                if (!format.entries(documents[index], options, entries).Ok()) failed("not built");
                else if (!texts.Take(entries)) failed("see above");
                if (!ok) break;
                if (!packages) continue;
                std::string bytes;
                std::vector<epub_tests::ZipEntry> files;
                if (!format.package(documents[index], options, bytes).Ok() || !epub_tests::ReadZip(bytes, files) || files.size() != entries.size()) {
                    failed("the package does not read back");
                    break;
                }
                for (size_t at = 0; at < files.size() && ok; at++) {
                    if (files[at].name != entries[at].name || files[at].data != entries[at].Bytes()) failed(files[at].name + " is not what its writer writes");
                }
                std::string zipped;
                RayoMd::File::Pieces whole(zipped);
                if (!TinyPdf::Internal::ZipPackage(TinyPdf::BuildResult(), entries, whole, nullptr).Ok() || zipped != bytes) failed("the entries give another package");
            }
        }
        set++;
    }
    std::error_code ignored;
    fs::remove_all(folder, ignored);
    return ok;
}

// The data of a piece after those it copies from, and their texts.
void Unfold(size_t part, const Texts& texts, std::string& packed, std::string& text) {
    const PackedPart* const row = TinyPdf::Internal::FindPacked(static_cast<KnownPart>(part));
    if (row->after != TinyPdf::Internal::kAfterAny) {
        Unfold(row->after, texts, packed, text);
        packed += std::string("\0\0\xFF\xFF", 4);
    }
    packed += TinyPdf::Internal::PackedBytes(*row);
    text += texts.parts[part].text;
}

bool Check() {
    Texts texts;
    if (!WriteAll(texts, true)) return false;
    for (size_t part = 0; part < kParts; part++) {
        const Text& known = texts.parts[part];
        const auto failed = [part](const char* what) {
            std::cerr << "known piece " << part << " " << what << "; run scripts/generate_packed_parts.py" << std::endl;
            return false;
        };
        if (!known.found) return failed("is in no document");
        const PackedPart* const row = TinyPdf::Internal::FindPacked(static_cast<KnownPart>(part));
        if (row == nullptr) return failed("is not in the table");
        const uint32_t crc = RayoMd::Crc32(reinterpret_cast<const uint8_t*>(known.text.data()), known.text.size());
        if (row->size != known.text.size() || row->crc != crc || (row->last != 0) != known.last ||
            RayoMd::Crc32Append(0x12345678, crc, row->shift) != RayoMd::Crc32Combine(0x12345678, crc, row->size))
            return failed("changed");
        std::string packed, text;
        Unfold(part, texts, packed, text);
        if (!known.last) packed += std::string("\0\0\xFF\xFF\x03\0", 6);
        std::string out(text.size() + 1, '\0');
        size_t size = 0;
        libdeflate_decompressor* const reader = libdeflate_alloc_decompressor();
        const bool read = libdeflate_deflate_decompress(reader, packed.data(), packed.size(), &out[0], out.size(), &size) == LIBDEFLATE_SUCCESS;
        libdeflate_free_decompressor(reader);
        out.resize(size);
        if (!read || out != text) return failed("does not inflate to its text");
    }
    return true;
}

// The pieces for scripts/generate_packed_parts.py: "last after size\n" and the text of each, in order.
int Write(const char* path) {
    Texts texts;
    if (!WriteAll(texts, false)) return 1;
    std::string out;
    for (const Text& known : texts.parts) {
        out += std::to_string(known.last) + ' ' + std::to_string(known.after) + ' ' + std::to_string(known.text.size()) + '\n' + known.text;
    }
    return RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8(path), out) ? 0 : 1;
}

} // namespace packed_parts_tests
