// SPDX-License-Identifier: Apache-2.0

// Needs <iostream>, <string>, <vector>, libdeflate.h, ../src/core/docx.h, epub.h, odt.h, pptx.h, packed_parts.h, ../src/common/crc32.h.
// The parts of the default options deflated ahead (src/core/packed_parts.inc): each shared part of a small document
// is there and inflates to what its writer makes, so a changed one asks for the table again.
// The heads (PackageEntry::head) of a DOCX with a list and a note too: in blocks none of which is the last.
// Included inside the anonymous namespace of tests/core_tests.cpp.

namespace packed_parts_tests {

using TinyPdf::Internal::PackageEntry;

bool Inflates(std::string_view packed, const std::string& data) {
    std::string out(data.size(), '\0');
    size_t size = 0;
    libdeflate_decompressor* const reader = libdeflate_alloc_decompressor();
    const bool read = libdeflate_deflate_decompress(reader, packed.data(), packed.size(), &out[0], out.size(), &size) == LIBDEFLATE_SUCCESS;
    libdeflate_free_decompressor(reader);
    return read && size == data.size() && out == data;
}

bool Check() {
    using Build = TinyPdf::BuildResult (*)(const std::string&, const TinyPdf::PdfOptions&, std::vector<PackageEntry>&);
    const Build pptx = [](const std::string& markdown, const TinyPdf::PdfOptions& options, std::vector<PackageEntry>& entries) {
        return TinyPdf::Internal::BuildPptxEntries(markdown, options, entries);
    };
    const Build epub = [](const std::string& markdown, const TinyPdf::PdfOptions& options, std::vector<PackageEntry>& entries) {
        return TinyPdf::Internal::BuildEpubEntries(markdown, options, entries);
    };
    const struct {
        const char* format;
        Build build;
        size_t parts;   // at least so many ahead
    } formats[] = { { "EPUB", epub, 2 }, { "DOCX", TinyPdf::Internal::BuildDocxEntries, 2 },
                    { "ODT", TinyPdf::Internal::BuildOdtEntries, 3 }, { "PPTX", pptx, 12 } };
    for (const auto& format : formats) {
        std::vector<PackageEntry> entries;
        if (!format.build("# A\n\nText.\n\n---\n\n# B\n\n<!-- a note -->\n", TinyPdf::PdfOptions(), entries).Ok()) return false;
        size_t ahead = 0;
        for (const PackageEntry& entry : entries) {
            // Those two differ with the document and the version.
            if (!entry.shared || entry.name == "word/settings.xml" || entry.name == "docProps/app.xml") continue;
            const std::string& data = entry.Bytes();
            const std::string_view packed = TinyPdf::Internal::FindPackedPart(data, RayoMd::Crc32(reinterpret_cast<const uint8_t*>(data.data()), data.size()));
            if (packed.empty() || !Inflates(packed, data)) {
                std::cerr << format.format << ": " << entry.name << " changed; run scripts/generate_packed_parts.py" << std::endl;
                return false;
            }
            ahead++;
        }
        if (ahead < format.parts) {
            std::cerr << format.format << ": " << ahead << " parts deflated ahead" << std::endl;
            return false;
        }
    }
    std::vector<PackageEntry> listed;
    if (!TinyPdf::Internal::BuildDocxEntries("- item[^1]\n\n[^1]: Note.\n", TinyPdf::PdfOptions(), listed).Ok()) return false;
    size_t heads = 0;
    for (const PackageEntry& entry : listed) {
        if (entry.head == 0) continue;
        const std::string head = entry.Bytes().substr(0, entry.head);
        const std::string_view packed = TinyPdf::Internal::FindPackedPart(head, RayoMd::Crc32(reinterpret_cast<const uint8_t*>(head.data()), head.size()));
        const std::string closed = std::string(packed) + std::string("\x03\x00", 2);   // an empty last block
        if (packed.empty() || !Inflates(closed, head)) {
            std::cerr << entry.name << ": its head changed; run scripts/generate_packed_parts.py" << std::endl;
            return false;
        }
        heads++;
    }
    if (heads != 5) {
        std::cerr << heads << " heads deflated ahead" << std::endl;
        return false;
    }
    const std::string other(10820, 'x');
    return TinyPdf::Internal::FindPackedPart(other, RayoMd::Crc32(reinterpret_cast<const uint8_t*>(other.data()), other.size())).empty();
}

} // namespace packed_parts_tests
