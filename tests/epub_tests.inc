// SPDX-License-Identifier: Apache-2.0

// Needs <atomic>, <filesystem>, <set>, <cstdint>, <cstring>, <iostream>, <string>, <vector>, libdeflate.h,
// src/common/crc32.h, src/core/zip_writer.h, src/core/xml_check.h, src/core/epub.h, src/common/file_io.h;
// <chrono>; hardening_tests::Crc32.
// EPUB output: the CRC-32, the ZIP writer, the XML well-formedness check (core check 139), and
// the writer's chapters, links, notes, media, metadata and limits (core check 140).
// Included inside the anonymous namespace of tests/core_tests.cpp.

namespace epub_tests {

using TinyPdf::Internal::XmlWellFormed;
using TinyPdf::Internal::ZipPacked;
using TinyPdf::Internal::ZipWriter;

bool Fail(const char* what) {
    std::cerr << "EPUB: " << what << std::endl;
    return false;
}

uint32_t Le16(const std::string& s, size_t at) {
    return (uint32_t)(uint8_t)s[at] | (uint32_t)(uint8_t)s[at + 1] << 8;
}

uint32_t Le32(const std::string& s, size_t at) {
    return Le16(s, at) | Le16(s, at + 2) << 16;
}

struct ZipEntry {
    std::string name;
    std::string data;
    uint32_t method = 0;
    uint32_t extra = 0;
    size_t offset = 0;
};

// Reads a ZIP as a reader finds it: the end record (last, no comment), the central directory, each
// local header agreeing with its record, the data inflated (libdeflate) and its CRC checked.
bool ReadZip(const std::string& zip, std::vector<ZipEntry>& entries) {
    entries.clear();
    if (zip.size() < 22) return false;
    const size_t end = zip.size() - 22;
    if (Le32(zip, end) != 0x06054B50 || Le16(zip, end + 20) != 0) return false;
    const uint32_t count = Le16(zip, end + 10);
    const size_t directorySize = Le32(zip, end + 12);
    size_t at = Le32(zip, end + 16);
    if (at + directorySize != end || Le16(zip, end + 8) != count) return false;
    for (uint32_t k = 0; k < count; k++) {
        if (at + 46 > end || Le32(zip, at) != 0x02014B50) return false;
        ZipEntry entry;
        entry.method = Le16(zip, at + 10);
        const uint32_t crc = Le32(zip, at + 16);
        const size_t packed = Le32(zip, at + 20);
        const size_t size = Le32(zip, at + 24);
        const size_t nameBytes = Le16(zip, at + 28);
        if (Le16(zip, at + 30) != 0 || Le16(zip, at + 32) != 0) return false;
        entry.offset = Le32(zip, at + 42);
        entry.name = zip.substr(at + 46, nameBytes);
        at += 46 + nameBytes;
        const size_t local = entry.offset;
        if (local + 30 > zip.size() || Le32(zip, local) != 0x04034B50 || Le16(zip, local + 8) != entry.method ||
            Le32(zip, local + 14) != crc || Le32(zip, local + 18) != packed || Le32(zip, local + 22) != size ||
            Le16(zip, local + 26) != nameBytes || zip.compare(local + 30, nameBytes, entry.name) != 0)
            return false;
        entry.extra = Le16(zip, local + 28);
        const size_t data = local + 30 + nameBytes + entry.extra;
        if (data + packed > zip.size()) return false;
        if (entry.method == 0) {
            if (packed != size) return false;
            entry.data = zip.substr(data, size);
        } else if (entry.method == 8) {
            entry.data.assign(size, '\0');
            libdeflate_decompressor* const d = libdeflate_alloc_decompressor();
            size_t consumed = 0;
            size_t written = 0;
            const bool ok = d && libdeflate_deflate_decompress_ex(d, zip.data() + data, packed, &entry.data[0], size,
                &consumed, &written) == LIBDEFLATE_SUCCESS && consumed == packed && written == size;
            libdeflate_free_decompressor(d);
            if (!ok) return false;
        } else {
            return false;
        }
        if (hardening_tests::Crc32(reinterpret_cast<const uint8_t*>(entry.data.data()), entry.data.size()) != crc)
            return false;
        entries.push_back(std::move(entry));
    }
    return at == end;
}

bool CheckCrc32() {
    uint32_t state = 12345;
    std::vector<uint8_t> bytes(4096);
    for (auto& b : bytes) {
        state = state * 1103515245u + 12345u;
        b = (uint8_t)(state >> 16);
    }
    // Every start within 16 bytes, so the folding's unaligned loads and its tail are covered, and
    // slice-by-8 alone, which the folding hands its last bytes to.
    for (size_t offset = 0; offset < 16; offset++) {
        for (size_t size = 0; offset + size <= bytes.size(); size += size < 300 ? 1 : 61) {
            const uint8_t* data = bytes.data() + offset;
            const uint32_t expected = hardening_tests::Crc32(data, size);
            if (RayoMd::Crc32(data, size) != expected || RayoMd::Crc32Portable(data, size) != expected)
                return Fail("CRC-32");
            // Continued over two pieces.
            const size_t part = size / 3;
            if (RayoMd::Crc32(data + part, size - part, RayoMd::Crc32(data, part)) != expected)
                return Fail("CRC-32 in pieces");
        }
    }
    return RayoMd::Crc32(reinterpret_cast<const uint8_t*>("123456789"), 9) == 0xCBF43926u || Fail("CRC-32 check value");
}

bool CheckZipWriter() {
    std::string text;
    for (int k = 0; k < 2000; k++) text += "<p>Repeated paragraph " + std::to_string(k % 7) + "</p>\n";
    std::string noise(70000, '\0');
    uint32_t state = 7;
    for (char& c : noise) {
        state = state * 1103515245u + 12345u;
        c = (char)(state >> 16);
    }
    std::string zip = "left over";
    ZipWriter writer(zip);
    if (!zip.empty()) return Fail("ZipWriter keeps old bytes");
    if (!writer.AddStored("mimetype", "application/epub+zip") || !writer.AddDeflated("OEBPS/a.xhtml", text) ||
        !writer.AddDeflated("OEBPS/noise.bin", noise) || !writer.AddDeflated("OEBPS/empty.css", "") ||
        !writer.AddStored("OEBPS/img/i0.png", noise.substr(0, 100)))
        return Fail("ZipWriter refused an entry");
    writer.Finish();
    std::vector<ZipEntry> entries;
    if (!ReadZip(zip, entries) || entries.size() != 5 || writer.Entries() != 5) return Fail("ZIP does not read back");
    if (entries[0].name != "mimetype" || entries[0].method != 0 || entries[0].extra != 0 ||
        entries[0].data != "application/epub+zip" || zip.compare(30, 8, "mimetype") != 0)
        return Fail("mimetype entry");
    if (entries[1].method != 8 || entries[1].data != text) return Fail("deflated entry");
    if (entries[2].method != 0 || entries[2].data != noise) return Fail("incompressible entry stays stored");
    if (entries[3].method != 0 || !entries[3].data.empty()) return Fail("empty entry");
    if (entries[4].data != noise.substr(0, 100)) return Fail("stored entry");
    // Dated 1980-01-01 00:00.
    if (Le16(zip, 10) != 0 || Le16(zip, 12) != 0x21) return Fail("entry date");
    // The same entries give the same bytes, also packed once and added (deflated, stored as
    // incompressible, empty).
    ZipPacked packed[3];
    if (!ZipWriter::Pack(text, packed[0]) || !ZipWriter::Pack(noise, packed[1]) || !ZipWriter::Pack("", packed[2]))
        return Fail("ZipWriter::Pack");
    std::string again;
    ZipWriter second(again);
    second.AddStored("mimetype", "application/epub+zip");
    second.AddPacked("OEBPS/a.xhtml", packed[0]);
    second.AddPacked("OEBPS/noise.bin", packed[1]);
    second.AddPacked("OEBPS/empty.css", packed[2]);
    second.AddStored("OEBPS/img/i0.png", noise.substr(0, 100));
    second.Finish();
    return again == zip || Fail("ZIP bytes differ between equal builds");
}

bool CheckXmlWellFormed() {
    const char* good[] = {
        "<a/>",
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE html>\n<html><body>x &amp; &#233; &#xE9;</body></html>",
        "<a b='1' c=\"&lt;\"><!-- c --><?pi x?><![CDATA[ <&]] ]]>text]</a>\n<!-- after -->",
        "\xEF\xBB\xBF<r>\xC5\xBC\xF0\x9F\x98\x80</r>",
        "<svg xmlns=\"http://www.w3.org/2000/svg\"><g></g></svg>",
        // Namespaces declared where used, xml: always bound, SVG 1.1's DOCTYPE.
        "<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:xlink=\"http://www.w3.org/1999/xlink\"><use xlink:href=\"#r\"/></svg>",
        "<a xml:lang=\"pl\"><b xmlns=\"\"/></a>",
        "<?xml version=\"1.0\" encoding=\"utf-8\" standalone=\"no\"?><!DOCTYPE svg PUBLIC \"-//W3C//DTD SVG 1.1//EN\" "
        "\"http://www.w3.org/Graphics/SVG/1.1/DTD/svg11.dtd\"><svg xmlns=\"http://www.w3.org/2000/svg\"/>",
        "<p:a xmlns:p=\"u\"><p:b p:c=\"1\" c=\"2\"/></p:a>",
        "<\xC5\xBC\xC3\xB3\xC5\x82w a\xC2\xB7" "b=\"1\"/>",
    };
    for (const char* xml : good)
        if (!XmlWellFormed(xml)) return Fail((std::string("well-formed XML refused: ") + xml).c_str());
    const char* bad[] = {
        "",
        "text",
        "<a>",
        "<a></b>",
        "<a><b></a></b>",
        "<a x='1' x='2'/>",
        "<a>&nbsp;</a>",
        "<a>]]></a>",
        "<a>\xC3</a>",
        "<a>\xC0\x80</a>",
        "<a>\xED\xA0\x80</a>",
        "<a>\x01</a>",
        "<a>\xEF\xBF\xBE</a>",
        "<!DOCTYPE a [<!ENTITY x \"y\">]><a/>",
        "<a/><b/>",
        "<a b=1/>",
        "<a b='<'/>",
        "<a b='1'c='2'/>",
        "<a><!-- -- --></a>",
        "<a>&#0;</a>",
        "<a>&#x110000;</a>",
        "<a>&</a>",
        "<?xml version='1.0'?><?xml version='1.0'?><a/>",
        // Namespaces: a prefix no element in scope declares, one undeclared, colons out of place,
        // one attribute twice by namespace and local name.
        "<svg xmlns=\"http://www.w3.org/2000/svg\"><use xlink:href=\"#r\"/></svg>",
        "<r><a xmlns:p=\"u\"/><p:b/></r>",
        "<r><a xmlns:p=\"u\"><b/></a><p:c/></r>",
        "<a xmlns:p=\"\"/>",
        "<:a/>",
        "<a:/>",
        "<a:b:c xmlns:a=\"u\"/>",
        "<a xmlns:p=\"u\" xmlns:q=\"u\" p:x=\"1\" q:x=\"2\"/>",
        "<a xmlns:xmlns=\"u\"/>",
        "<a xmlns:xml=\"u\"/>",
        // The declaration: XML 1.0 in UTF-8 only; a DOCTYPE with a name, no other identifier.
        "<?xml foo?><a/>",
        "<?xml version=\"1.1\"?><a/>",
        "<?xml version=\"1.0\" encoding=\"UTF-16\"?><a/>",
        "<?xml version=\"1.0\" encoding=\"ISO-8859-1\"?><a/>",
        "<!DOCTYPE ><a/>",
        "<!DOCTYPE a SYSTEM \"a.dtd\"><a/>",
        "<!DOCTYPE svg PUBLIC \"-//W3C//DTD SVG 1.0//EN\" \"http://www.w3.org/TR/2001/REC-SVG-20010904/DTD/svg10.dtd\"><svg/>",
        // A no-break space is no name character.
        "<a\xC2\xA0" "b/>",
    };
    for (const char* xml : bad)
        if (XmlWellFormed(xml)) return Fail((std::string("malformed XML accepted: ") + xml).c_str());
    bool svg = true;
    if (!XmlWellFormed("<?xml version=\"1.0\"?><svg xmlns=\"http://www.w3.org/2000/svg\" width=\"1\"/>", &svg) || !svg)
        return Fail("SVG root not seen");
    if (!XmlWellFormed("<s:svg xmlns:s=\"http://www.w3.org/2000/svg\"/>", &svg) || !svg) return Fail("prefixed SVG root");
    if (!XmlWellFormed("<svg/>", &svg) || svg) return Fail("SVG without namespace taken as SVG");
    if (!XmlWellFormed("<html xmlns=\"http://www.w3.org/2000/svg\"/>", &svg) || svg) return Fail("non-svg root");
    // Depth 256 is the limit.
    std::string deep;
    for (int k = 0; k < 256; k++) deep += "<d>";
    for (int k = 0; k < 256; k++) deep += "</d>";
    if (!XmlWellFormed(deep)) return Fail("256 levels refused");
    if (XmlWellFormed("<d>" + deep + "</d>")) return Fail("257 levels accepted");
    // 64 attributes, not 65.
    std::string many = "<a";
    for (int k = 0; k < 64; k++) many += " a" + std::to_string(k) + "='1'";
    if (!XmlWellFormed(many + "/>")) return Fail("64 attributes refused");
    if (XmlWellFormed(many + " z='1'/>")) return Fail("65 attributes accepted");
    return true;
}

// Text as XML character data: random strings of pieces whose escaping does not depend on their
// neighbours (no piece starts with a continuation byte), long plain runs among them so the
// 16-byte scan meets every kind of byte at every place of a step.
bool CheckXmlText() {
    struct Piece {
        const char* text;
        const char* escaped;
        const char* attribute;   // where it differs
    };
    const Piece pieces[] = {
        { "a", "a", nullptr },
        { "Plain words, more than sixteen bytes.", "Plain words, more than sixteen bytes.", nullptr },
        { "&", "&amp;", nullptr }, { "<", "&lt;", nullptr }, { ">", "&gt;", nullptr },
        { "\"", "\"", "&quot;" }, { "'", "'", nullptr },
        { "\t", "\t", nullptr }, { "\n", "\n", nullptr }, { "\r", "\r", nullptr },
        { "\x01", "", nullptr }, { "\x1F", "", nullptr }, { "\x7F", "", nullptr },
        { "\xC3\xA9", "\xC3\xA9", nullptr }, { "\xC2\xA0", "\xC2\xA0", nullptr },
        { "\xC2\x85", "", nullptr },                                   // a C1 control
        { "\xEF\xBF\xBE", "", nullptr },                               // U+FFFE
        { "\xEF\xBF\xBD", "\xEF\xBF\xBD", nullptr },
        { "\xF0\x9F\x98\x80", "\xF0\x9F\x98\x80", nullptr },
        { "\xFF", "\xEF\xBF\xBD", nullptr },
        { "\xE2\x82", "\xEF\xBF\xBD\xEF\xBF\xBD", nullptr },           // cut short
        { "\xED\xA0\x80", "\xEF\xBF\xBD\xEF\xBF\xBD\xEF\xBF\xBD", nullptr },   // a surrogate
    };
    uint32_t state = 99;
    for (int round = 0; round < 3000; round++) {
        state = state * 1103515245u + 12345u;
        const unsigned count = (state >> 16) % 80;
        std::string text, escaped, attribute;
        for (unsigned k = 0; k < count; k++) {
            state = state * 1103515245u + 12345u;
            const Piece& piece = pieces[(state >> 16) % (sizeof(pieces) / sizeof(pieces[0]))];
            text += piece.text;
            escaped += piece.escaped;
            attribute += piece.attribute ? piece.attribute : piece.escaped;
        }
        std::string out = "kept";
        TinyPdf::Internal::Epub::AppendXmlText(out, text);
        if (out != "kept" + escaped) return Fail("XML text");
        out.clear();
        TinyPdf::Internal::Epub::AppendXmlText(out, text, true);
        if (out != attribute) return Fail("XML attribute");
    }
    return true;
}

bool CheckEpubPieces() {
    return CheckCrc32() && CheckZipWriter() && CheckXmlWellFormed() && CheckXmlText();
}

// ---- the writer ---------------------------------------------------------------------------------
namespace fs = std::filesystem;
using TinyPdf::Internal::EpubEntry;

const std::string* Find(const std::vector<EpubEntry>& entries, std::string_view name) {
    for (const EpubEntry& entry : entries)
        if (entry.name == name) return &entry.data;
    return nullptr;
}

size_t Occurrences(std::string_view text, std::string_view needle) {
    size_t count = 0;
    for (size_t at = text.find(needle); at != std::string_view::npos; at = text.find(needle, at + needle.size())) count++;
    return count;
}

bool EndsWith(std::string_view text, std::string_view end) {
    return text.size() >= end.size() && text.compare(text.size() - end.size(), end.size(), end) == 0;
}

// What every EPUB must be: mimetype first, every XML entry well formed, every manifest item
// there, no target token left, ids unique in each chapter, and every link into the publication
// at an id its chapter has.
bool CheckEntries(const std::vector<EpubEntry>& entries, const char* what) {
    const auto fail = [what](const std::string& why) { return Fail((std::string(what) + ": " + why).c_str()); };
    if (entries.empty() || entries[0].name != "mimetype" || entries[0].data != "application/epub+zip" || entries[0].deflate)
        return fail("mimetype is not first and stored");
    for (const EpubEntry& entry : entries) {
        const bool xml = EndsWith(entry.name, ".xhtml") || EndsWith(entry.name, ".opf") || EndsWith(entry.name, ".ncx") ||
            EndsWith(entry.name, ".svg") || EndsWith(entry.name, ".xml");
        if (xml && !XmlWellFormed(entry.data)) return fail("not well-formed: " + entry.name);
        if (xml && entry.data.find('\x01') != std::string::npos) return fail("a target token left in " + entry.name);
        if (!EndsWith(entry.name, ".xhtml")) continue;
        std::set<std::string> ids;
        for (size_t at = entry.data.find(" id=\""); at != std::string::npos; at = entry.data.find(" id=\"", at + 1)) {
            const size_t end = entry.data.find('"', at + 5);
            if (!ids.insert(entry.data.substr(at + 5, end - at - 5)).second) return fail("an id twice in " + entry.name);
        }
    }
    const std::string* opf = Find(entries, "OEBPS/content.opf");
    if (opf == nullptr) return fail("no package document");
    for (size_t at = opf->find(" href=\""); at != std::string::npos; at = opf->find(" href=\"", at + 1)) {
        const size_t end = opf->find('"', at + 7);
        if (Find(entries, "OEBPS/" + opf->substr(at + 7, end - at - 7)) == nullptr) return fail("a manifest item is missing");
    }
    for (const EpubEntry& entry : entries) {
        if (!EndsWith(entry.name, ".xhtml")) continue;
        for (size_t at = entry.data.find("href=\"c"); at != std::string::npos; at = entry.data.find("href=\"c", at + 1)) {
            const size_t end = entry.data.find('"', at + 6);
            const std::string href = entry.data.substr(at + 6, end - at - 6);
            const size_t hash = href.find('#');
            const std::string* target = Find(entries, "OEBPS/" + href.substr(0, hash));
            if (target == nullptr) return fail("a link to a missing chapter: " + href);
            if (hash != std::string::npos && target->find(" id=\"" + href.substr(hash + 1) + "\"") == std::string::npos)
                return fail("a link to a missing id: " + href);
        }
    }
    return true;
}

TinyPdf::BuildResult Entries(const std::string& markdown, std::vector<EpubEntry>& entries,
                             const TinyPdf::PdfOptions& options = TinyPdf::PdfOptions()) {
    return TinyPdf::Internal::BuildEpubEntries(markdown, options, entries);
}

size_t Chapters(const std::vector<EpubEntry>& entries) {
    size_t count = 0;
    for (const EpubEntry& entry : entries) {
        if (entry.name.compare(0, 7, "OEBPS/c") == 0 && EndsWith(entry.name, ".xhtml") && entry.name != "OEBPS/cover.xhtml")
            count++;
    }
    return count;
}

// A 1x1 PNG.
std::string DotPng() {
    static const unsigned char kPng[] = { 0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44,
        0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4, 0x89, 0x00, 0x00,
        0x00, 0x0A, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0x00, 0x01, 0x00, 0x00, 0x05, 0x00, 0x01, 0x0D, 0x0A, 0x2D, 0xB4,
        0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82 };
    return std::string(reinterpret_cast<const char*>(kPng), sizeof(kPng));
}

// A new folder under the system's temporary one.
fs::path TempFolder() {
    static int made = 0;
    const fs::path folder = fs::temp_directory_path() /
        ("rayomd-epub-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
         std::to_string(made++));
    fs::create_directories(folder);
    return folder;
}

bool CheckEpubWriter() {
    std::vector<EpubEntry> entries;
    // A link to a heading by GitHub's anchor goes to its generated id.
    if (!Entries("# A\n\n[x](#a)\n", entries).Ok() || !CheckEntries(entries, "heading link")) return false;
    if (Find(entries, "OEBPS/c0001.xhtml")->find("<h1 id=\"h0\">A</h1>") == std::string::npos ||
        Find(entries, "OEBPS/c0001.xhtml")->find("href=\"c0001.xhtml#h0\"") == std::string::npos)
        return Fail("a #slug link goes to the heading's id");
    // A repeated heading's anchor is numbered as GitHub numbers it.
    if (!Entries("## Same\n\n## Same\n\n[y](#same-1) [z](#nowhere)\n", entries).Ok() || !CheckEntries(entries, "repeats"))
        return false;
    const std::string& repeats = *Find(entries, "OEBPS/c0001.xhtml");
    if (repeats.find("href=\"c0001.xhtml#h1\"") == std::string::npos || repeats.find("nowhere") != std::string::npos ||
        repeats.find(">z<") != std::string::npos || repeats.find(" z") == std::string::npos)
        return Fail("a repeated heading's anchor, and a link to nothing keeps its text");
    // Page breaks make chapters; a break with nothing before it makes none; 10,000 at most.
    TinyPdf::BuildResult result = Entries("\\pagebreak\n\nOne\n\n\\pagebreak\n\nTwo\n\n\\newpage\n", entries);
    if (!result.Ok() || result.pages != 2 || Chapters(entries) != 2 || !CheckEntries(entries, "page breaks"))
        return Fail("page breaks split chapters");
    std::string many;
    for (int k = 0; k <= 10001; k++) many += "x\n\n\\pagebreak\n\n";
    result = Entries(many, entries);
    if (!result.Ok() || result.pages != 10000 || Chapters(entries) != 10000 || Find(entries, "OEBPS/c10000.xhtml") == nullptr)
        return Fail("10,000 chapters at most");
    // A note goes at the end of the chapter of its first reference; a note's own reference with it.
    result = Entries("Intro.\n\n\\pagebreak\n\nText[^a].\n\n[^a]: Note A[^b].\n[^b]: Note B.\n", entries);
    if (!result.Ok() || !CheckEntries(entries, "notes")) return false;
    const std::string& second = *Find(entries, "OEBPS/c0002.xhtml");
    if (second.find("<aside epub:type=\"footnote\" role=\"doc-footnote\" id=\"n1\">") == std::string::npos ||
        second.find("id=\"n2\"") == std::string::npos || second.find("epub:type=\"noteref\"") == std::string::npos ||
        second.find("id=\"r1\"") == std::string::npos || second.find("href=\"c0002.xhtml#r1\"") == std::string::npos ||
        Find(entries, "OEBPS/c0001.xhtml")->find("aside") != std::string::npos)
        return Fail("notes at the end of the chapter of their first reference");
    // Formulas: an SVG each, shared by the same TeX.
    if (!Entries("$x^2$ and $x^2$ and $\\frac{a}{b}$\n\n$$\\sum_i i$$\n", entries).Ok() || !CheckEntries(entries, "math"))
        return false;
    const std::string& math = *Find(entries, "OEBPS/c0001.xhtml");
    if (Find(entries, "OEBPS/math/m0.svg") == nullptr || Occurrences(math, "src=\"math/m0.svg\"") != 2 ||
        Find(entries, "OEBPS/math/m2.svg") == nullptr || math.find("alt=\"x^2\"") == std::string::npos ||
        math.find("<p class=\"math\"><img class=\"mi\"") == std::string::npos)
        return Fail("formulas as shared SVG files");
    // A formula with characters the formula fonts lack shows its source.
    if (!Entries("$\\text{caf\xC3\xA9}$\n", entries).Ok() ||
        Find(entries, "OEBPS/c0001.xhtml")->find("<code>$\\text{caf\xC3\xA9}$</code>") == std::string::npos)
        return Fail("a formula the fonts cannot show is its source");
    // Mermaid: a diagram file; --no-diagrams: code.
    if (!Entries("```mermaid\ngraph TD; A-->B\n```\n", entries).Ok() || !CheckEntries(entries, "diagram") ||
        Find(entries, "OEBPS/img/d0.svg") == nullptr ||
        Find(entries, "OEBPS/c0001.xhtml")->find("<figure class=\"diagram\"><img src=\"img/d0.svg\"") == std::string::npos)
        return Fail("a Mermaid diagram as an SVG file");
    TinyPdf::PdfOptions plain;
    plain.diagrams = false;
    if (!Entries("```mermaid\ngraph TD; A-->B\n```\n", entries, plain).Ok() || Find(entries, "OEBPS/img/d0.svg") != nullptr ||
        Find(entries, "OEBPS/c0001.xhtml")->find("<pre class=\"code\"><code>graph TD; A--&gt;B</code></pre>") == std::string::npos)
        return Fail("--no-diagrams: the diagram's source as code");
    // Highlighted code: one span a run of one colour; tabs stay.
    if (!Entries("```python\ndef f():\n\treturn \"s\"\n```\n", entries).Ok() || !CheckEntries(entries, "code") ||
        Find(entries, "OEBPS/c0001.xhtml")->find("<span class=\"t4\">def</span>") == std::string::npos ||
        Find(entries, "OEBPS/c0001.xhtml")->find("\t<span class=\"t4\">return</span>") == std::string::npos)
        return Fail("highlighted code");
    // Local images are stored as they are; a missing one shows its alt text and counts.
    const fs::path folder = TempFolder();
    const std::string png = DotPng();
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / "dot.png").string()), png);
    TinyPdf::PdfOptions local;
    local.sourcePath = (folder / "doc.md").string();
    result = Entries("![A dot](dot.png)\n\n![again](dot.png)\n\n![gone](missing.png)\n", entries, local);
    const std::string* stored = Find(entries, "OEBPS/img/i0.png");
    const bool imagesOk = result.Ok() && CheckEntries(entries, "images") && stored != nullptr && *stored == png &&
        Find(entries, "OEBPS/img/i1.png") == nullptr && result.failedImages == 1 &&
        Find(entries, "OEBPS/c0001.xhtml")->find("<img src=\"img/i0.png\" alt=\"A dot\"/>") != std::string::npos &&
        Find(entries, "OEBPS/c0001.xhtml")->find("<p>gone</p>") != std::string::npos;
    // A book of three files: each begins a chapter, links between them resolve.
    TinyPdf::Book book;
    book.directory = folder.string();
    book.chapters.push_back({ "# One\n\nSee [two](b.md#second) and [three](c.md).\n", (folder / "a.md").string(), "", 0, false });
    book.chapters.push_back({ "# Two\n\n## Second\n\n[back](a.md)\n", (folder / "b.md").string(), "", 0, false });
    book.chapters.push_back({ "# Three\n\n![dot](dot.png)\n", (folder / "c.md").string(), "", 0, false });
    std::vector<EpubEntry> bookEntries;
    const TinyPdf::BuildResult bookResult = TinyPdf::Internal::BuildBookEpubEntries(book, TinyPdf::PdfOptions(), bookEntries);
    std::error_code ignored;
    fs::remove_all(folder, ignored);
    if (!imagesOk) return Fail("local images stored as they are, a missing one counted");
    if (!bookResult.Ok() || bookResult.pages != 3 || !CheckEntries(bookEntries, "book") ||
        Find(bookEntries, "OEBPS/c0001.xhtml")->find("href=\"c0002.xhtml#h2\"") == std::string::npos ||
        Find(bookEntries, "OEBPS/c0001.xhtml")->find("href=\"c0003.xhtml\"") == std::string::npos ||
        Find(bookEntries, "OEBPS/c0002.xhtml")->find("href=\"c0001.xhtml\"") == std::string::npos ||
        Find(bookEntries, "OEBPS/img/i0.png") == nullptr)
        return Fail("a book's files and the links between them");
    // Text XML cannot hold: a byte that is no UTF-8 becomes U+FFFD, controls go.
    if (!Entries("Bad \xC3 byte \x01\x02\x03\x07 here \xEF\xBF\xBE.\n", entries).Ok() || !CheckEntries(entries, "bytes") ||
        Find(entries, "OEBPS/c0001.xhtml")->find("Bad \xEF\xBF\xBD byte  here .") == std::string::npos)
        return Fail("bytes XML cannot hold");
    // Cancelled: no entries.
    std::atomic<bool> cancel{ true };
    TinyPdf::PdfOptions cancelled;
    cancelled.cancel = &cancel;
    std::string bytes = "old";
    if (TinyPdf::BuildEpub("# A\n", cancelled, bytes).error != TinyPdf::BuildError::Cancelled || !bytes.empty())
        return Fail("a cancelled build gives no EPUB");
    // The same input gives the same bytes; another text another identifier.
    const std::string document = "---\ntitle: T\nauthor: A; B\nlang: pl\ndate: 2024-02-29\n---\n# H\n\nText $a$.\n";
    std::string first, again, other;
    if (!TinyPdf::BuildEpub(document, TinyPdf::PdfOptions(), first).Ok() ||
        !TinyPdf::BuildEpub(document, TinyPdf::PdfOptions(), again).Ok() || first != again ||
        !TinyPdf::BuildEpub(document + "More.\n", TinyPdf::PdfOptions(), other).Ok())
        return Fail("BuildEpub");
    std::vector<ZipEntry> zipped, otherZipped;
    if (!ReadZip(first, zipped) || !ReadZip(other, otherZipped) || zipped[0].name != "mimetype" || zipped[0].method != 0)
        return Fail("BuildEpub's ZIP");
    const auto identifier = [](const std::vector<ZipEntry>& zip) {
        for (const ZipEntry& entry : zip) {
            if (entry.name != "OEBPS/content.opf") continue;
            const size_t at = entry.data.find("urn:uuid:");
            return entry.data.substr(at, 45);
        }
        return std::string();
    };
    const std::string id = identifier(zipped);
    if (id.size() != 45 || id[23] != '5' || id == identifier(otherZipped)) return Fail("dc:identifier");
    std::string opfText;
    for (const ZipEntry& entry : zipped)
        if (entry.name == "OEBPS/content.opf") opfText = entry.data;
    if (opfText.find("<dc:creator>A</dc:creator>\n<dc:creator>B</dc:creator>") == std::string::npos ||
        opfText.find("<dc:language>pl</dc:language>") == std::string::npos ||
        opfText.find("<meta property=\"dcterms:modified\">2024-02-29T00:00:00Z</meta>") == std::string::npos ||
        opfText.find("<dc:title>T</dc:title>") == std::string::npos)
        return Fail("the package's metadata from the front matter");
    // An empty document.
    if (!Entries("", entries).Ok() || !CheckEntries(entries, "empty") ||
        Find(entries, "OEBPS/c0001.xhtml")->find("<p>Empty document</p>") == std::string::npos)
        return Fail("an empty document");
    return true;
}

// The findings of the correctness and security review (run C1), each as the input that showed it.
bool CheckEpubReview() {
    std::vector<EpubEntry> entries;
    // Brackets after a URL's authority are percent-encoded (an IPv6 host keeps its own); a target
    // whose port or host no URL parser takes stays text.
    if (!Entries("[r](https://x.org/app/[id]/p?f[n]=1) [six](http://[::1]:8080/a) [p](http://localhost:PORT/) "
                 "[b](http://localhost:{port}/x)\n", entries).Ok() || !CheckEntries(entries, "URLs"))
        return false;
    const std::string& urls = *Find(entries, "OEBPS/c0001.xhtml");
    if (urls.find("href=\"https://x.org/app/%5Bid%5D/p?f%5Bn%5D=1\"") == std::string::npos ||
        urls.find("href=\"http://[::1]:8080/a\"") == std::string::npos || Occurrences(urls, "<a ") != 2)
        return Fail("URLs: brackets encoded, unusable authorities left as text");
    // Metadata that writes as nothing: a title falls back, empty creators and subjects go, a
    // language tag that is none becomes "und".
    if (!Entries("---\ntitle: \" \"\nauthor: \"\x05; B\"\nkeywords: \"\x06, k\"\nlang: x\n---\n\nText\n", entries).Ok() ||
        !CheckEntries(entries, "metadata"))
        return false;
    const std::string& opf = *Find(entries, "OEBPS/content.opf");
    if (opf.find("<dc:title>Untitled</dc:title>") == std::string::npos || Occurrences(opf, "<dc:creator>") != 1 ||
        Occurrences(opf, "<dc:subject>") != 1 || opf.find("<dc:language>und</dc:language>") == std::string::npos)
        return Fail("metadata that writes as nothing");
    // A note reference in a callout's title is a note reference.
    TinyPdf::PdfOptions obsidian;
    obsidian.dialect = TinyPdf::MarkdownDialect::Obsidian;
    if (!Entries("> [!note] Title [^1] end\n> body\n\n[^1]: n\n", entries, obsidian).Ok() ||
        !CheckEntries(entries, "callout") ||
        Find(entries, "OEBPS/c0001.xhtml")->find("<p class=\"alert-title\">Title <sup><a epub:type=\"noteref\"") ==
            std::string::npos ||
        Find(entries, "OEBPS/c0001.xhtml")->find("href=\"c0001.xhtml#r1\"") == std::string::npos)
        return Fail("a note reference in a callout's title");
    // The same diagram twice is one file.
    if (!Entries("```mermaid\ngraph TD; A-->B\n```\n\n```mermaid\ngraph TD; A-->B\n```\n", entries).Ok() ||
        !CheckEntries(entries, "diagrams") || Find(entries, "OEBPS/img/d1.svg") != nullptr ||
        Occurrences(*Find(entries, "OEBPS/c0001.xhtml"), "src=\"img/d0.svg\"") != 2)
        return Fail("one diagram file a source");
    // 66,000 times the same diagram: one file, not past the ZIP's 65,000 entries.
    std::string diagrams;
    for (int k = 0; k < 66000; k++) diagrams += "```mermaid\ngraph TD; A-->B\n```\n\n";
    if (!Entries(diagrams, entries).Ok() || entries.size() != 8) return Fail("66,000 diagrams of one source");
    // A build holds 50,000 media files at most.
    const TinyPdf::PdfOptions defaults;
    const TinyPdf::Internal::Epub::Colors colors = TinyPdf::Internal::Epub::MakeColors(defaults);
    TinyPdf::Internal::Epub::Builder builder(defaults, colors);
    for (size_t k = 0; k < TinyPdf::Internal::Epub::kMaxMediaFiles; k++)
        if (!builder.AddMedia({ "img/x" + std::to_string(k), "x", "image/png", true })) return Fail("media files refused early");
    if (builder.AddMedia({ "img/last", "x", "image/png", true }) || builder.media.size() != 50000 ||
        builder.writtenBytes != 50000)
        return Fail("50,000 media files at most");
    // A book: the same relative image in two folders is two images; --toc gives the table a page.
    const fs::path folder = TempFolder();
    const std::string red = DotPng(), blue = DotPng() + "blue";
    fs::create_directories(folder / "a");
    fs::create_directories(folder / "b");
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / "a" / "pic.png").string()), red);
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / "b" / "pic.png").string()), blue);
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / "b" / "only_b.png").string()), blue + "!");
    TinyPdf::Book book;
    book.directory = folder.string();
    book.chapters.push_back({ "# One\n\n![red](pic.png)\n\n![not here](only_b.png)\n", (folder / "a" / "one.md").string(),
                              "", 0, false });
    book.chapters.push_back({ "# Two\n\n## Sub\n\n![blue](pic.png)\n\n![here](only_b.png)\n",
                              (folder / "b" / "two.md").string(), "", 0, false });
    TinyPdf::PdfOptions toc;
    toc.toc = true;
    const TinyPdf::BuildResult bookResult = TinyPdf::Internal::BuildBookEpubEntries(book, toc, entries);
    std::error_code ignored;
    fs::remove_all(folder, ignored);
    if (!bookResult.Ok() || !CheckEntries(entries, "book of folders") || bookResult.failedImages != 1) return Fail("book");
    const std::string* first = Find(entries, "OEBPS/img/i0.png");
    const std::string* second = Find(entries, "OEBPS/img/i1.png");
    const std::string* third = Find(entries, "OEBPS/img/i2.png");
    if (first == nullptr || *first != red || second == nullptr || *second != blue || third == nullptr ||
        Find(entries, "OEBPS/c0002.xhtml")->find("src=\"img/i1.png\"") == std::string::npos)
        return Fail("a book's images resolve from each file's folder");
    const std::string* contents = Find(entries, "OEBPS/contents.xhtml");
    if (contents == nullptr || contents->find("href=\"c0002.xhtml#h") == std::string::npos ||
        Find(entries, "OEBPS/content.opf")->find("<itemref idref=\"contents\"/>\n<itemref idref=\"c0001\"/>") ==
            std::string::npos ||
        Find(entries, "OEBPS/c0001.xhtml")->find("class=\"toc\"") != std::string::npos)
        return Fail("a book's --toc on a page of its own");
    return true;
}

bool CheckEpub() {
    return CheckEpubWriter() && CheckEpubReview();
}

} // namespace epub_tests
