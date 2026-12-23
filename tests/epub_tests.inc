// SPDX-License-Identifier: Apache-2.0

// Needs <atomic>, <filesystem>, <set>, <cstdint>, <cstring>, <iostream>, <string>, <vector>, libdeflate.h, ../src/core/packed_parts.h,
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
            if (RayoMd::Crc32Combine(RayoMd::Crc32(data, part), RayoMd::Crc32(data + part, size - part), size - part) != expected)
                return Fail("CRC-32 of two pieces combined");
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
    RayoMd::File::Pieces whole(zip);
    ZipWriter writer(whole);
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
    RayoMd::File::Pieces wholeAgain(again);
    ZipWriter second(wholeAgain);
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
        ("<?xml version=\"1.0\" encoding=\"utf-8\" standalone=\"no\"?><!DOCTYPE svg PUBLIC \"-//W3C//DTD SVG 1.1//EN\" "
         "\"http://www.w3.org/Graphics/SVG/1.1/DTD/svg11.dtd\"><svg xmlns=\"http://www.w3.org/2000/svg\"/>"),
        "<p:a xmlns:p=\"u\"><p:b p:c=\"1\" c=\"2\"/></p:a>",
        "<!DOCTYPE s:svg><s:svg xmlns:s=\"http://www.w3.org/2000/svg\"/>",
        // Non-ASCII in text, attribute values and comments; names are ASCII.
        "<a-1._b c.d-2=\"\xC5\xBC\xC3\xB3\xC5\x82w\"><!-- \xF0\x9F\x98\x80 -->\xE4\xB8\xAD</a-1._b>",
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
        // parts that are no NCName, one attribute twice by namespace and local name (also through
        // a reference or white space the parser normalizes), the reserved namespaces.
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
        "<svg xmlns:=\"http://www.w3.org/2000/svg\"/>",
        "<a xmlns:a=\"u\" a:1=\"x\"/>",
        "<a:1 xmlns:a=\"u\"/>",
        "<a xmlns:1a=\"u\"/>",
        "<a xmlns:-a=\"u\"/>",
        "<a xmlns:p=\"u\" xmlns:q=\"&#117;\" p:x=\"1\" q:x=\"2\"/>",
        "<a xmlns:p=\"u v\" xmlns:q=\"u\tv\" p:x=\"1\" q:x=\"2\"/>",
        "<a xmlns:p=\"http://www.w3.org/XML/1998/namespac&#101;\"/>",
        "<a xmlns=\"&#104;ttp://www.w3.org/2000/svg\"/>",
        "<!DOCTYPE a:b:c><a/>",
        "<!DOCTYPE :svg><svg/>",
        "<!DOCTYPE svg:><svg/>",
        // The declaration: XML 1.0 in UTF-8 only; a DOCTYPE with a name, no other identifier.
        "<?xml foo?><a/>",
        "<?xml version=\"1.1\"?><a/>",
        "<?xml version=\"1.0\" encoding=\"UTF-16\"?><a/>",
        "<?xml version=\"1.0\" encoding=\"ISO-8859-1\"?><a/>",
        "<!DOCTYPE ><a/>",
        "<!DOCTYPE a SYSTEM \"a.dtd\"><a/>",
        "<!DOCTYPE svg PUBLIC \"-//W3C//DTD SVG 1.0//EN\" \"http://www.w3.org/TR/2001/REC-SVG-20010904/DTD/svg10.dtd\"><svg/>",
        // Names are ASCII (letters, digits, '_', ':', '-', '.'): a no-break space, and letters of
        // other scripts, which parsers disagree on (expat refuses U+02B0 and U+1F600 in names).
        "<a\xC2\xA0\x62/>",
        "<\xC5\xBC\xC3\xB3\xC5\x82w/>",
        "<a b\xC2\xB7\x63=\"1\"/>",
        "<a b\xCA\xB0=\"1\"/>",
        "<a\xF0\x9F\x98\x80/>",
        "<a>&\xC5\xBC;</a>",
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
    // The 16-byte scans (PlainRun, FindAny) find what they look for at every place of a step: a
    // control byte in text or an attribute, '<' in an attribute value, "]]>" in text, references,
    // a quote of the other kind, and names that turn non-ASCII, each after 0 to 47 plain bytes.
    for (size_t pad = 0; pad < 48; pad++) {
        const std::string fill(pad, 'x');
        if (XmlWellFormed("<a>" + fill + "\x01</a>") || XmlWellFormed("<a b=\"" + fill + "\x01\"/>") ||
            XmlWellFormed("<a b=\"" + fill + "<\"/>") || XmlWellFormed("<a>" + fill + "]]></a>") ||
            XmlWellFormed("<a" + fill + "\xC2\xA0/>") || XmlWellFormed("<a>" + fill + "&nbsp;</a>") ||
            XmlWellFormed("<a" + fill + "\xC5\xBC c=\"1\"/>") ||
            !XmlWellFormed("<a b=\"" + fill + "&amp;\">" + fill + "&#233;" + fill + "</a>") ||
            !XmlWellFormed("<a b='" + fill + "\"'>" + fill + "]]" + fill + "\x7F\xC5\xBC</a>") ||
            !XmlWellFormed("<a" + fill + " c" + fill + "=\"1\"/>"))
            return Fail(("the XML scans after " + std::to_string(pad) + " plain bytes").c_str());
    }
    return true;
}

// The escaping a byte at a time, as AppendXmlText did before its runs of UTF-8: what the runs must
// give for any bytes.
std::string ReferenceXmlText(std::string_view text, bool attribute) {
    std::string out;
    for (size_t at = 0; at < text.size();) {
        const unsigned char c = static_cast<unsigned char>(text[at]);
        if ((c >= 0x20 && c < 0x7F) || c == '\t' || c == '\n' || c == '\r') {
            if (c == '&') out += "&amp;";
            else if (c == '<') out += "&lt;";
            else if (c == '>') out += "&gt;";
            else if (c == '"' && attribute) out += "&quot;";
            else out += static_cast<char>(c);
            at++;
            continue;
        }
        if (c < 0x80) {
            at++;
            continue;
        }
        uint32_t codePoint = 0;
        size_t length = 0;
        if (!RayoMd::Text::DecodeUtf8(text, at, codePoint, length)) {
            out += "\xEF\xBF\xBD";
            at++;
            continue;
        }
        if (codePoint > 0x9F && codePoint != 0xFFFE && codePoint != 0xFFFF) out.append(text.substr(at, length));
        at += length;
    }
    return out;
}

// Every lead byte from 0x80 with up to three bytes after it, each from the edges of the
// continuation range and outside it, alone and among CJK and ASCII text, through both sinks
// (a string, and an XmlTail); then random bytes biased to UTF-8.
bool CheckXmlTextUtf8() {
    const unsigned char after[] = { 'a', 0x7F, 0x80, 0x8F, 0x90, 0x9F, 0xA0, 0xBE, 0xBF, 0xC0, 0xE2 };
    constexpr size_t kAfter = sizeof(after);
    const auto check = [](const std::string& text) {
        for (const bool attribute : { false, true }) {
            std::string viaString = "x";
            TinyPdf::Internal::AppendXmlText(viaString, text, attribute);
            std::string viaTail = "x";
            {
                TinyPdf::Internal::XmlTail tail(viaTail);
                tail.Text(text, attribute);
            }
            const std::string expected = "x" + ReferenceXmlText(text, attribute);
            if (viaString != expected || viaTail != expected) return false;
        }
        return true;
    };
    // Each byte that is not copied at each place of texts of 1 to 40 bytes, a second one behind it: what a step
    // of 16 leaves is looked at in steps that overlap.
    for (size_t size = 1; size <= 40; size++) {
        for (size_t at = 0; at < size; at++) {
            for (const char special : { '&', '<', '>', '"', '\t', '\x02', '\x7F', '\xC3', '~', ' ' }) {
                std::string text(size, 'a');
                text[at] = special;
                if (!check(text)) return Fail("XML text: a short text against the byte-by-byte escaping");
                text[size - 1 - at / 2] = '&';
                if (!check(text)) return Fail("XML text: a short text against the byte-by-byte escaping");
            }
        }
    }
    const std::string cjk = "\xE6\x98\xA5\xE7\x9C\xA0\xE4\xB8\x8D\xE8\xA7\x89\xE6\x99\x93";   // 春眠不觉晓
    for (unsigned lead = 0x80; lead <= 0xFF; lead++) {
        // Sequences of 1 + `tail` bytes: every combination of `after` for the bytes after the lead.
        for (size_t tail = 0; tail <= 3; tail++) {
            size_t combinations = 1;
            for (size_t k = 0; k < tail; k++) combinations *= kAfter;
            for (size_t pick = 0; pick < combinations; pick++) {
                std::string sequence(1, static_cast<char>(lead));
                for (size_t k = 0, rest = pick; k < tail; k++, rest /= kAfter) sequence += static_cast<char>(after[rest % kAfter]);
                if (!check(sequence) || !check(cjk + sequence + cjk) || !check("ab" + sequence + "&<plain ASCII text>")) {
                    return Fail("XML text: a UTF-8 run against the byte-by-byte escaping");
                }
            }
        }
    }
    uint32_t state = 7;
    for (int round = 0; round < 4000; round++) {
        std::string text;
        state = state * 1103515245u + 12345u;
        const unsigned count = (state >> 16) % 200;
        for (unsigned k = 0; k < count; k++) {
            state = state * 1103515245u + 12345u;
            const unsigned pick = (state >> 16) % 8;
            if (pick < 3) text += cjk.substr(((state >> 20) % 5) * 3, 3);
            else if (pick == 3) text += "\xC3\xA9";
            else if (pick == 4) text += static_cast<char>(0x80 + ((state >> 8) % 0x80));
            else text += static_cast<char>(0x20 + ((state >> 9) % 0x60));
        }
        if (!check(text)) return Fail("XML text: random UTF-8 against the byte-by-byte escaping");
    }
    return true;
}

// XmlTail::PlainText and the parse of what it leaves against the parse of the whole text, a style and
// target in front of each run and runs of the same ones taken together; pieces of Markdown between words,
// so that it stops at each kind of syntax and everywhere in a step.
bool CheckXmlPlainText() {
    using namespace TinyPdf::Internal;
    static constexpr const char* kPieces[] = { "*", "**", "_", "~~", "`", "$", "\\", "\\(", "[", "](u v)", ")", "![", "<", ">",
        "<b>", "</b>", "<br>", "<!--", "-->", "&", "&amp;", "&#160;", ":", "://", "http://x.y/z", "a@b.cd", "@", "!", ";", "=",
        "]", "^", "{", "}", "\t", "\x01", "\x7F", "\xC2\x85", "\xC3\xA9", "\xE2\x9C\x85", "\xFF", " ", "  ", "x_y", "word", "a",
        "averylongwordofmorethansixteenbytes" };
    const KeepSymbolsScope symbols(true);
    InlineRuns runs;
    const auto append = [&](std::string& out, std::string& style, std::string_view text) {
        ParseInlineRuns(text, runs);
        for (const InlineRun& run : runs.runs) {
            std::string own{ static_cast<char>('0' + run.bold), static_cast<char>('0' + run.italic), static_cast<char>('0' + run.strike),
                static_cast<char>('0' + run.code), static_cast<char>('0' + run.lineBreak), static_cast<char>('0' + run.decor),
                static_cast<char>('0' + static_cast<int>(run.math)) };
            own += runs.Url(run);
            std::string escaped;
            AppendXmlText(escaped, runs.Text(run));
            if (escaped.empty()) continue;
            if (own != style) out += '|' + own + '|';
            style = own;
            out += escaped;
        }
    };
    uint32_t state = 11;
    size_t whole = 0;
    for (int round = 0; round < 20000; round++) {
        std::string text;
        state = state * 1103515245u + 12345u;
        const unsigned count = 1 + (state >> 16) % 14, words = 1 + (state >> 24) % 16;
        for (unsigned k = 0; k < count; k++) {
            state = state * 1103515245u + 12345u;
            constexpr unsigned kCount = sizeof(kPieces) / sizeof(kPieces[0]);
            text += kPieces[(state >> 28) < words ? kCount - 1 - (state >> 16) % 6 : (state >> 16) % kCount];
        }
        std::string expected, expectedStyle, style;
        append(expected, expectedStyle, text);
        std::string plain;
        size_t taken = 0;
        {
            XmlTail tail(plain);
            taken = tail.PlainText(text);
        }
        std::string got;
        if (!plain.empty()) {
            style = "0000000";
            got = "|0000000|" + plain;
        }
        if (taken < text.size()) append(got, style, std::string_view(text).substr(taken));
        else whole++;
        if (got != expected) return Fail("XML text: a plain beginning and the parse of the rest");
    }
    return whole > 1000 || Fail("XML text: plain texts taken whole");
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
        TinyPdf::Internal::AppendXmlText(out, text);
        if (out != "kept" + escaped) return Fail("XML text");
        out.clear();
        TinyPdf::Internal::AppendXmlText(out, text, true);
        if (out != attribute) return Fail("XML attribute");
    }
    return CheckXmlTextUtf8() && CheckXmlPlainText();
}

// The URL helpers a byte at a time, as they were before their tables: what AppendExternalUrl and
// UsableAuthority must give for any URL.
size_t ReferenceAuthorityEnd(std::string_view url) {
    const size_t colon = url.find(':');
    if (colon == std::string_view::npos || url.compare(colon + 1, 2, "//") != 0) return 0;
    const size_t end = url.find_first_of("/?#", colon + 3);
    return end == std::string_view::npos ? url.size() : end;
}

std::string ReferenceExternalUrl(std::string_view url) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    const auto hex = [](char c) { return (c >= '0' && c <= '9') || ((c | 0x20) >= 'a' && (c | 0x20) <= 'f'); };
    const size_t authorityEnd = ReferenceAuthorityEnd(url);
    std::string out;
    bool fragment = false;
    for (size_t at = 0; at < url.size(); at++) {
        const unsigned char c = static_cast<unsigned char>(url[at]);
        bool encode = c <= 0x20 || c >= 0x7F || c == '"' || c == '<' || c == '>' || c == '\\' || c == '^' ||
            c == '`' || c == '{' || c == '|' || c == '}' || ((c == '[' || c == ']') && at >= authorityEnd);
        if (c == '%' && !(at + 2 < url.size() && hex(url[at + 1]) && hex(url[at + 2]))) encode = true;
        if (c == '#') {
            encode = fragment;
            fragment = true;
        }
        if (encode) {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 15];
        } else if (c == '&') {
            out += "&amp;";
        } else {
            out += static_cast<char>(c);
        }
    }
    return out;
}

bool ReferenceHostBytes(std::string_view host) {
    for (const char c : host) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u <= 0x20 || u == 0x7F || std::strchr("<>[]\\^|\"`{}", c) != nullptr) return false;
    }
    return true;
}

// Random URLs of pieces that each rule meets (schemes with and without an authority, every byte
// class of a host, ports, percent signs before hex digits and not, several '#', brackets on both
// sides of the authority's end, '&', controls and bytes from 0x80): AppendExternalUrl against the
// reference, and UsableAuthority against it on hosts that differ only in one byte.
bool CheckExternalUrls() {
    const char* const pieces[] = { "https://", "http://", "mailto:", "urn:x", "ftp://", "x-y.z://", "//", "example.com",
        "a", "Z9", ":8080", ":80a", "@user", "/", "?q=1", "#", "#f", "%", "%4", "%41", "%zz", "%4g", "[", "]",
        "[::1]", "&", "&amp;", " ", "\t", "\"", "<", ">", "\\", "^", "`", "{", "|", "}", "\x7F", "\x01", "\xC3\xA9",
        "\xFF", "~", "'", "(", ")", "*", "+", ",", ";", "=" };
    uint32_t state = 11;
    for (int round = 0; round < 20000; round++) {
        std::string url;
        state = state * 1103515245u + 12345u;
        const unsigned count = 1 + (state >> 16) % 12;
        for (unsigned k = 0; k < count; k++) {
            state = state * 1103515245u + 12345u;
            url += pieces[(state >> 16) % (sizeof(pieces) / sizeof(pieces[0]))];
        }
        std::string written = "x";
        TinyPdf::Internal::AppendExternalUrl(written, url);
        if (written != "x" + ReferenceExternalUrl(url)) return Fail("AppendExternalUrl against the byte-at-a-time encoding");
    }
    for (unsigned byte = 0; byte < 256; byte++) {
        if (byte == ':' || byte == '/' || byte == '?' || byte == '#' || byte == '@') continue;   // they end or split the host
        const std::string host = std::string("ab") + static_cast<char>(byte) + "cd";
        if (TinyPdf::Internal::UsableAuthority("https://" + host + "/p") != ReferenceHostBytes(host)) {
            return Fail("UsableAuthority against the byte-at-a-time host check");
        }
    }
    // As epubcheck 5.4 judges them.
    for (const char* url : { "http://e.com%41/", "http://e.com:65535/", "http://e.com:/", "http://e.com./", "http://1.2.3/",
                             "http://[::ffff:1.2.3.4]/", "http://[1:2:3:4:5:6:7:8]:80/", "http://[::]/", "http://[1::]/",
                             "http://u:p@e.com/", "http://\xC3\xA9.com/", "http://a_b.com/", "foo://a%b/", "mailto:a@b.c", "urn:x" }) {
        if (!TinyPdf::Internal::UsableAuthority(url)) return Fail((std::string("a usable URL refused: ") + url).c_str());
    }
    for (const char* url : { "http://e.com%%", "http://e.com%2f/", "http://a%20b.com/", "http://a.b%zz/c", "http://e.com:65536/",
                             "http://e.com:4294967376/", "http://e..com/", "http://.com/", "http://a@b@e.com/", "http://[1]/",
                             "http://[::1:::]/", "http://[1:2:3:4:5:6:7:8:9]/", "http://[::1.2.3.256]/", "http://[1:]/",
                             "http://[12345::]/", "http:/x", "http:x", "HTTP:", "mailto:" }) {
        if (TinyPdf::Internal::UsableAuthority(url)) return Fail((std::string("no URL, but accepted: ") + url).c_str());
    }
    return true;
}

bool CheckEpubPieces() {
    return CheckCrc32() && CheckZipWriter() && CheckXmlWellFormed() && CheckXmlText() && CheckExternalUrls();
}

// ---- the writer ---------------------------------------------------------------------------------
namespace fs = std::filesystem;
using TinyPdf::Internal::PackageEntry;

const std::string* Find(const std::vector<PackageEntry>& entries, std::string_view name) {
    for (const PackageEntry& entry : entries)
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
bool CheckEntries(const std::vector<PackageEntry>& entries, const char* what) {
    const auto fail = [what](const std::string& why) { return Fail((std::string(what) + ": " + why).c_str()); };
    if (entries.empty() || entries[0].name != "mimetype" || entries[0].data != "application/epub+zip" || entries[0].deflate)
        return fail("mimetype is not first and stored");
    for (const PackageEntry& entry : entries) {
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
    for (const PackageEntry& entry : entries) {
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

TinyPdf::BuildResult Entries(const std::string& markdown, std::vector<PackageEntry>& entries,
                             const TinyPdf::PdfOptions& options = TinyPdf::PdfOptions()) {
    return TinyPdf::Internal::BuildEpubEntries(markdown, options, entries);
}

size_t Chapters(const std::vector<PackageEntry>& entries) {
    size_t count = 0;
    for (const PackageEntry& entry : entries) {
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
    std::vector<PackageEntry> entries;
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
    // The files of a book past them go on in the last one, and links to them lead there.
    TinyPdf::Book files;
    for (int k = 0; k < 10002; k++) {
        files.chapters.push_back({ k == 0 ? "[end](f10001.md#last)\n" : k == 10001 ? "# Last\n" : "x\n", "f" + std::to_string(k) + ".md", "", 0, false });
    }
    result = TinyPdf::Internal::BuildBookEpubEntries(files, TinyPdf::PdfOptions(), entries);
    if (!result.Ok() || result.pages != 10000 || Chapters(entries) != 10000 ||
        Find(entries, "OEBPS/c10000.xhtml")->find("<p>x</p>\n<p>x</p>\n<h1 id=\"h0\">Last</h1>\n</body>") == std::string::npos ||
        Find(entries, "OEBPS/c0001.xhtml")->find("href=\"c10000.xhtml#h0\"") == std::string::npos)
        return Fail("a book of more files than chapters");
    // A note goes at the end of the chapter of its first reference; a note's own reference with it.
    result = Entries("Intro.\n\n\\pagebreak\n\nText[^a].\n\n[^a]: Note A[^b].\n[^b]: Note B.\n", entries);
    if (!result.Ok() || !CheckEntries(entries, "notes")) return false;
    const std::string& second = *Find(entries, "OEBPS/c0002.xhtml");
    if (second.find("<aside epub:type=\"footnote\" role=\"doc-footnote\" id=\"n1\">") == std::string::npos ||
        second.find("id=\"n2\"") == std::string::npos || second.find("epub:type=\"noteref\"") == std::string::npos ||
        second.find("id=\"r1\"") == std::string::npos || second.find("href=\"c0002.xhtml#r1\"") == std::string::npos ||
        Find(entries, "OEBPS/c0001.xhtml")->find("aside") != std::string::npos)
        return Fail("notes at the end of the chapter of their first reference");
    // Formulas: an <svg> element each in the text's colour, which its chapter's manifest item tells, and only that.
    if (!Entries("$x^2$ and $x^2$ and $\\frac{a}{b}$\n\n$$\\sum_i i$$\n\n\\pagebreak\n\nNone\n", entries).Ok() || !CheckEntries(entries, "math"))
        return false;
    const std::string& math = *Find(entries, "OEBPS/c0001.xhtml");
    if (Occurrences(math, "<svg class=\"mi\" role=\"img\" aria-label=\"") != 4 || Occurrences(math, "aria-label=\"x^2\"") != 2 ||
        Occurrences(math, "fill=\"currentColor\"") != 4 || math.find("<use") != std::string::npos ||
        math.find("<p class=\"math\"><svg class=\"mi\"") == std::string::npos || Find(entries, "OEBPS/math/m0.svg") != nullptr)
        return Fail("formulas as <svg> elements complete in themselves");
    const std::string& svgItems = *Find(entries, "OEBPS/content.opf");
    if (svgItems.find("href=\"c0001.xhtml\" media-type=\"application/xhtml+xml\" properties=\"svg\"/>") == std::string::npos ||
        svgItems.find("href=\"c0002.xhtml\" media-type=\"application/xhtml+xml\"/>") == std::string::npos)
        return Fail("properties=\"svg\" where a chapter has one");
    // Characters the formula fonts lack are text of the page's font in the formula, as wide as it was laid out.
    if (!Entries("$\\text{caf\xC3\xA9<&} + x$\n", entries).Ok() || !CheckEntries(entries, "letters in a formula"))
        return Fail("letters the formula fonts lack");
    const std::string& letters = *Find(entries, "OEBPS/c0001.xhtml");
    const size_t text = letters.find("<text transform=\"matrix(1 0 0 -1 ");
    if (text == std::string::npos || letters.find("lengthAdjust=\"spacingAndGlyphs\">", text) == std::string::npos ||
        letters.find("\xC3\xA9", text) == std::string::npos || letters.find("<code>") != std::string::npos)
        return Fail("letters the formula fonts lack as text of the formula");
    // What touches a formula stays on its line; text after CJK letters is not taken along whole.
    if (!Entries("such ($x$), the $n$-th, $a$ $b$ and \xE5\x85\xAC$c$\xE6\x98\xAF.\n\n| ($d$) | f |\n|---|---|\n| $e$, | g |\n", entries).Ok() ||
        !CheckEntries(entries, "joined formulas"))
        return Fail("formulas in text");
    std::string joined = *Find(entries, "OEBPS/c0001.xhtml");
    for (size_t at; (at = joined.find("<svg")) != std::string::npos;) joined.replace(at, joined.find("</svg>") + 6 - at, "F");
    if (joined.find("such <span class=\"k\">(F),</span> the <span class=\"k\">F-th,</span> F F and \xE5\x85\xAC" "F\xE6\x98\xAF.") == std::string::npos ||
        joined.find("<th><span class=\"k\">(F)</span></th>") == std::string::npos || joined.find("<td><span class=\"k\">F,</span></td>") == std::string::npos)
        return Fail("a formula and what touches it in one span");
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
    std::vector<PackageEntry> bookEntries;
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
    if (id.size() != 45 || id[23] != '8' || id == identifier(otherZipped)) return Fail("dc:identifier");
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
    std::vector<PackageEntry> entries;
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
    const TinyPdf::Internal::ExportParse nothing(defaults);
    TinyPdf::Internal::Epub::Builder builder(defaults, nothing);
    for (size_t k = 0; k < TinyPdf::Internal::kMaxMediaFiles; k++)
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

// Sets an environment variable, or clears it for "".
void SetEnvironment(const char* name, const std::string& value) {
#ifdef _WIN32
    _putenv_s(name, value.c_str());
#else
    if (value.empty()) {
        unsetenv(name);
    } else {
        setenv(name, value.c_str(), 1);
    }
#endif
}

// A file of `size` bytes that begins with `head`, a hole after it where the file system makes one.
void WriteSized(const fs::path& path, const std::string& head, uintmax_t size) {
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8(path.string()), head);
    fs::resize_file(path, size);
}

// Every colour written #rgb or #rrggbb in `text` is a grey.
bool OnlyGreys(std::string_view text) {
    const auto hex = [text](size_t at) { return at < text.size() && std::isxdigit(static_cast<unsigned char>(text[at])) != 0; };
    for (size_t at = text.find('#'); at != std::string_view::npos; at = text.find('#', at + 1)) {
        size_t digits = 0;
        while (digits < 7 && hex(at + 1 + digits)) digits++;
        const std::string_view c = text.substr(at + 1, digits);
        if (digits == 3 && (c[0] != c[1] || c[1] != c[2])) return false;
        if (digits == 6 && (c.substr(0, 2) != c.substr(2, 2) || c.substr(2, 2) != c.substr(4, 2))) return false;
    }
    return true;
}

const ZipEntry* FindZipped(const std::vector<ZipEntry>& zip, std::string_view name) {
    for (const ZipEntry& entry : zip)
        if (entry.name == name) return &entry;
    return nullptr;
}

// The guarantees of docs/development/native_epub.md that the checks above leave out, an input each
// (run C3). Not built here: an output past 1 GiB (OutputTooLarge), which takes more than 1 GiB of
// memory, and diagram SVGs past 64 MiB, more than a second of layout (the formulas' rule, below).
bool CheckEpubContract() {
    std::vector<PackageEntry> entries;
    TinyPdf::BuildResult result;
    const TinyPdf::PdfOptions defaults;
    // dcterms:modified: the front matter's date, else SOURCE_DATE_EPOCH, else 2000-01-01.
    const char* const epochSet = std::getenv("SOURCE_DATE_EPOCH");
    const std::string epochSaved = epochSet != nullptr ? epochSet : "";
    const auto modified = [&entries](const std::string& markdown) {
        if (!Entries(markdown, entries).Ok()) return std::string();
        const std::string& opf = *Find(entries, "OEBPS/content.opf");
        const size_t at = opf.find("\"dcterms:modified\">");
        return at == std::string::npos ? std::string() : opf.substr(at + 19, 20);
    };
    SetEnvironment("SOURCE_DATE_EPOCH", "");
    const std::string undated = modified("Text\n");
    SetEnvironment("SOURCE_DATE_EPOCH", "86400");
    const std::string epoch = modified("Text\n");
    const std::string dated = modified("---\ndate: 2024-02-29\n---\nText\n");
    SetEnvironment("SOURCE_DATE_EPOCH", epochSaved);
    if (undated != "2000-01-01T00:00:00Z" || epoch != "1970-01-02T00:00:00Z" || dated != "2024-02-29T00:00:00Z")
        return Fail("dcterms:modified from the date, SOURCE_DATE_EPOCH or 2000-01-01");

    // Accessibility metadata: visual and alternativeText only with something to see.
    if (!Entries("Text\n", entries).Ok()) return Fail("text only");
    const std::string textOnly = *Find(entries, "OEBPS/content.opf");
    if (!Entries("Text $x$\n", entries).Ok()) return Fail("a formula");
    const std::string& visual = *Find(entries, "OEBPS/content.opf");
    for (const char* meta : { "accessMode\">textual<", "accessModeSufficient\">textual<", "Feature\">structuralNavigation<",
                              "Feature\">tableOfContents<", "Feature\">readingOrder<", "accessibilityHazard\">none<",
                              "accessibilitySummary\">" }) {
        if (textOnly.find(meta) == std::string::npos || visual.find(meta) == std::string::npos)
            return Fail("accessibility metadata");
    }
    if (textOnly.find("accessMode\">visual<") != std::string::npos || textOnly.find("alternativeText") != std::string::npos ||
        visual.find("accessMode\">visual<") == std::string::npos || visual.find("Feature\">alternativeText<") == std::string::npos)
        return Fail("accessibility metadata: visual only with something to see");

    // Blocks and inline markup.
    if (!Entries("<p align=\"center\">Centred</p>\n\n3. three\n4. four\n\n- [ ] open\n- [x] done\n\n> quoted\n>\n> - in a list\n\n"
                 "| L | C | R |\n|:--|:-:|--:|\n| a<sup>2</sup> | H<sub>2</sub>O | c |\n\n---\n\n<a id=\"here\"></a>\n\n"
                 "**b** *i* ~~s~~ <u>u</u> <mark>m</mark> `c` line<br>break [to here](#here) [away](other.md).\n\n"
                 "```python\ndef f(): pass\n```\n",
                 entries).Ok() ||
        !CheckEntries(entries, "blocks"))
        return Fail("blocks");
    const std::string& blocks = *Find(entries, "OEBPS/c0001.xhtml");
    for (const char* markup :
         { "<p class=\"c\">Centred</p>", "<ol start=\"3\">\n<li>three</li>", "<ul>\n<li class=\"task\"><span class=\"box\">\xE2\x98\x90 </span>open</li>\n"
           "<li class=\"task\"><span class=\"box\">\xE2\x98\x91 </span>done</li>", "<blockquote>\n<p>quoted</p>\n<ul>\n<li>in a list</li>\n</ul>\n</blockquote>",
           "<thead><tr><th>L</th><th class=\"c\">C</th><th class=\"r\">R</th></tr></thead>",
           "<td>a<sup>2</sup></td><td class=\"c\">H<sub>2</sub>O</td>", "<hr/>", "<span id=\"a0\"></span>",
           "<strong>b</strong> <em>i</em> <del>s</del> <u>u</u> <mark>m</mark> <code>c</code> line<br/>break "
           "<a href=\"c0001.xhtml#a0\">to here</a> away.", "<span class=\"t4\">def</span>" }) {
        if (blocks.find(markup) == std::string::npos) return Fail((std::string("block markup: ") + markup).c_str());
    }
    // Bullets and tasks are one list, numbers another; short code is kept whole, and options in long.
    if (!Entries("- a\n- [ ] b\n- c\n\n1. d\n2. e\n\n`--bench` `a-very-long-piece-of-code/x` `plain` `a --toc x/y https://z/ --no-highlight`\n", entries).Ok()) return Fail("a mixed list");
    const std::string& mixed = *Find(entries, "OEBPS/c0001.xhtml");
    if (Occurrences(mixed, "<ul>") != 1 || Occurrences(mixed, "<ol>") != 1 || mixed.find("<code class=\"k\">--bench</code> <code>a-very-long-piece-of-code/<wbr/>x</code>") == std::string::npos ||
        mixed.find("<code>a <span class=\"k\">--toc</span> x/<wbr/>y https://z/ --no-highlight</code>") == std::string::npos ||
        mixed.find("<code>plain</code>") == std::string::npos)
        return Fail("bullets and tasks in one list, short code");
    // Tables: words whole where they fit side by side, else in none; a long word's cell apart.
    const auto row = [](int columns, const char* cell) {
        std::string line = "|";
        for (int column = 0; column < columns; column++) line += std::string(cell) + '|';
        return line + '\n';
    };
    const std::string digest(40, 'f');
    if (!Entries(row(8, "extraordinary") + row(8, "---") + "\n" + row(4, "a<sup>2</sup>") + row(4, "---") + "\n" + row(3, "extraordinary") + row(3, "---") +
                 row(3, digest.c_str()) + "\n| a | b |\n|:-:|--:|\n| " + digest + " | [x](https://" + digest + ".org) |\n| a | 1 480 KB |\n", entries).Ok() ||
        !CheckEntries(entries, "tables"))
        return Fail("tables");
    const std::string& tables = *Find(entries, "OEBPS/c0001.xhtml");
    // Eight columns of 13 letters, bold, 6.9 em each and 0.45 beside them; three of a digest each, as 11 em, and one of
    // them beside a number with its unit are too wide too.
    if (Occurrences(tables, "<div class=\"wide many\" style=\"--t:58.8\">") != 1 || Occurrences(tables, "<th style=\"--w:6.9\">") != 8 ||
        Occurrences(tables, "<div class=\"wide\" style=\"--t:36.45\">\n<table>\n<thead><tr><th style=\"--w:11\">") != 1 ||
        Occurrences(tables, "<div class=\"wide\"") != 2 || Occurrences(tables, "<table>") != 4 || Occurrences(tables, "</table>\n</div>") != 3 ||
        tables.find("</div>\n<table>\n<thead><tr><th>a<sup>2</sup></th>") == std::string::npos || Occurrences(tables, "<td class=\"w\">") != 3 ||
        Occurrences(tables, "<td class=\"w c\">") != 1 || Occurrences(tables, "<td class=\"r\">") != 1 || Occurrences(tables, "<td class=\"k r\">") != 1)
        return Fail("the classes of tables and cells");
    // A list's numbers stand in its indent, which grows with them; a formula wider than a phone's page has a class.
    if (!Entries("98. a\n99. b\n\ntext\n\n1996. a\n1997. b\n\n$x + y$ $" + std::string(80, 'x') + "$\n", entries).Ok()) return Fail("large numbers");
    const std::string& numbers = *Find(entries, "OEBPS/c0001.xhtml");
    if (numbers.find("<ol start=\"98\">") == std::string::npos || numbers.find("<ol start=\"1996\" style=\"padding-left:3.14em\">") == std::string::npos ||
        Occurrences(numbers, "<svg class=\"mi\"") != 1 || Occurrences(numbers, "<svg class=\"mi w\"") != 1)
        return Fail("the indent of large numbers, a wide formula");
    // A night theme gives text without a colour of its own one: no black in the style sheet, a theme's colour there.
    const std::string sheet = *Find(entries, "OEBPS/style.css");
    TinyPdf::PdfOptions coloured;
    std::string themeError;
    if (sheet.find("body { font-family: sans-serif; line-height") == std::string::npos ||
        sheet.find("h1, h2, h3, h4, h5, h6 { font-weight") == std::string::npos ||
        !TinyPdf::Internal::ParseTheme("heading-color = #0B3D91\n", "", coloured.theme, themeError) || !Entries("# A\n", entries, coloured).Ok() ||
        Find(entries, "OEBPS/style.css")->find("h1, h2, h3, h4, h5, h6 { color: #0b3d91; font-weight") == std::string::npos ||
        Find(entries, "OEBPS/style.css")->find("(prefers-color-scheme: dark) { h1, h2, h3, h4, h5, h6 { color: #") == std::string::npos)
        return Fail("colours a night theme may change");
    // A Hebrew book is read from the right, its pages and its lists too; one of its blocks makes no other document so.
    const std::string shin = "\xD7\xA9";
    if (!Entries("# " + shin + "\n\n> " + shin + "\n", entries).Ok() || !CheckEntries(entries, "Hebrew") ||
        Find(entries, "OEBPS/content.opf")->find("<spine toc=\"ncx\" page-progression-direction=\"rtl\">") == std::string::npos ||
        Find(entries, "OEBPS/nav.xhtml")->find("<body dir=\"rtl\">\n<nav ") == std::string::npos ||
        Find(entries, "OEBPS/c0001.xhtml")->find("<body dir=\"rtl\">\n<h1") == std::string::npos ||
        Find(entries, "OEBPS/style.css")->find("border-inline-start-width") == std::string::npos ||
        Find(entries, "OEBPS/style.css")->find("direction") != std::string::npos)   // epubcheck's CSS-001
        return Fail("a document from the right");
    if (!Entries("# A\n\n> " + shin + "\n", entries).Ok() || !CheckEntries(entries, "a Hebrew quote") ||
        Find(entries, "OEBPS/content.opf")->find("<spine toc=\"ncx\">") == std::string::npos ||
        Find(entries, "OEBPS/c0001.xhtml")->find("<blockquote dir=\"rtl\">") == std::string::npos ||
        Find(entries, "OEBPS/style.css")->find("border-inline-start-width") == std::string::npos || sheet.find("inline-start") != std::string::npos)
        return Fail("a quote from the right");
    // Lists of headings show a formula as text.
    if (!Entries("# The $x^2$ rule\n\n## Of $\\frac{a+b}{2}$[^1]\n\n[^1]: Note.\n", entries).Ok() ||
        Find(entries, "OEBPS/nav.xhtml")->find("The x\xC2\xB2 rule") == std::string::npos ||
        Find(entries, "OEBPS/toc.ncx")->find("Of (a + b)/2<") == std::string::npos ||
        Find(entries, "OEBPS/content.opf")->find("<dc:title>The x\xC2\xB2 rule</dc:title>") == std::string::npos)
        return Fail("formulas in the navigation and the title");
    TinyPdf::PdfOptions plainCode;
    plainCode.highlightCode = false;
    if (!Entries("```python\ndef f(): pass\n```\n", entries, plainCode).Ok() ||
        Find(entries, "OEBPS/c0001.xhtml")->find("<pre class=\"code\"><code>def f(): pass</code></pre>") == std::string::npos)
        return Fail("--no-highlight: plain code");

    // The navigation lists headings to --toc-depth; [TOC] places the table in the text, --toc
    // after a title heading; --number-headings numbers headings, navigation and table alike.
    TinyPdf::PdfOptions nav;
    nav.tocDepth = 2;
    nav.numberHeadings = 3;
    if (!Entries("# A\n\n[TOC]\n\n## B\n\n### C\n\n# E\n", entries, nav).Ok() || !CheckEntries(entries, "navigation"))
        return Fail("navigation");
    const std::string& navDoc = *Find(entries, "OEBPS/nav.xhtml");
    const std::string& ncx = *Find(entries, "OEBPS/toc.ncx");
    const std::string& numbered = *Find(entries, "OEBPS/c0001.xhtml");
    if (navDoc.find("<li><a href=\"c0001.xhtml#h1\">1.1 B</a></li>") == std::string::npos ||
        navDoc.find("<li><a href=\"c0001.xhtml#h3\">2 E</a></li>") == std::string::npos || navDoc.find("C<") != std::string::npos ||
        ncx.find("<text>1.1 B</text></navLabel><content src=\"c0001.xhtml#h1\"/>") == std::string::npos ||
        ncx.find("1.1.1") != std::string::npos ||
        numbered.find("<section class=\"toc\" role=\"doc-toc\"><h2>Contents</h2>\n<ol>\n<li><a href=\"c0001.xhtml#h0\">1 A</a>") ==
            std::string::npos ||
        numbered.find("<h3 id=\"h2\"><span class=\"num\">1.1.1</span> C</h3>") == std::string::npos)
        return Fail("navigation to --toc-depth, [TOC] and --number-headings");
    TinyPdf::PdfOptions toc;
    toc.toc = true;
    if (!Entries("# A\n\nText\n\n## B\n", entries, toc).Ok() ||
        Find(entries, "OEBPS/c0001.xhtml")->find("<h1 id=\"h0\">A</h1>\n<section class=\"toc\"") == std::string::npos)
        return Fail("--toc after the title heading");
    // A book's part is a navigation entry without a chapter.
    TinyPdf::Book parts;
    parts.chapters.push_back({ "", "", "Part One", 0, true });
    parts.chapters.push_back({ "# In the part\n", "p.md", "", 1, false });
    result = TinyPdf::Internal::BuildBookEpubEntries(parts, defaults, entries);
    if (!result.Ok() || result.pages != 1 || !CheckEntries(entries, "parts") ||
        Find(entries, "OEBPS/nav.xhtml")->find("<li><span>Part One</span>\n<ol>\n<li><a href=\"c0001.xhtml#h0\">In the part</a>") ==
            std::string::npos)
        return Fail("a book's part in the navigation");

    // Options of the PDF alone change nothing; footnotes at the foot of the page are notes as ever.
    const std::string sample = "# T\n\nText[^1] $x$.\n\n```mermaid\ngraph TD; A-->B\n```\n\n[^1]: Note.\n";
    std::vector<PackageEntry> pdfOnly;
    TinyPdf::PdfOptions pdf;
    pdf.style = TinyPdf::PdfStyle::Tech;
    pdf.margin = TinyPdf::PdfMargin::Wide();
    pdf.pageSize = TinyPdf::PdfPageSize::Letter();
    pdf.pageNumbers = pdf.compress = pdf.fastImages = pdf.pdfa = pdf.pdfua = pdf.embedSource = true;
    pdf.footnotes = TinyPdf::FootnotePlacement::Page;
    pdf.theme.headerLeft = pdf.theme.footerRight = "{page}";
    if (!Entries(sample, entries).Ok() || !Entries(sample, pdfOnly, pdf).Ok() || entries.size() != pdfOnly.size())
        return Fail("options of the PDF alone");
    for (size_t k = 0; k < entries.size(); k++) {
        if (entries[k].name != pdfOnly[k].name || entries[k].data != pdfOnly[k].data)
            return Fail(("options of the PDF alone changed " + entries[k].name).c_str());
    }

    // Obsidian's syntax, as for the PDF, and an embedded note.
    const fs::path folder = TempFolder();
    const fs::path doc = folder / "doc";
    fs::create_directories(doc);
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((doc / "other.md").string()), "Embedded text.\n");
    TinyPdf::PdfOptions obsidian;
    obsidian.dialect = TinyPdf::MarkdownDialect::Obsidian;
    obsidian.hideTags = true;
    obsidian.sourcePath = (doc / "note.md").string();
    result = Entries("# Head\n\n==m== %%gone%% [[#Head]] #tag\n\n![[other]]\n", entries, obsidian);
    const std::string vault = result.Ok() ? *Find(entries, "OEBPS/c0001.xhtml") : std::string();
    const bool obsidianOk = result.Ok() && CheckEntries(entries, "obsidian") && vault.find("<mark>m</mark>") != std::string::npos &&
        vault.find("gone") == std::string::npos && vault.find("#tag") == std::string::npos &&
        vault.find("href=\"c0001.xhtml#h0\"") != std::string::npos && vault.find("<p>Embedded text.</p>") != std::string::npos;

    // Images: stored as they are, of the type their bytes tell; an SVG only if it is XML an EPUB
    // may hold; none from outside the document's folder or past 32 MiB; no URL without
    // --allow-url-images. Text entries are deflated.
    const std::string png = DotPng();
    const std::string jpeg("\xFF\xD8\xFF\xE0\x00\x10JFIF\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00\xFF\xD9", 22);
    const std::string svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"4\" height=\"4\"><rect width=\"4\" height=\"4\"/></svg>";
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((doc / "dot.png").string()), png);
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((doc / "photo.png").string()), jpeg);
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((doc / "good.svg").string()), svg);
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((doc / "bad.svg").string()),
                           "<svg xmlns=\"http://www.w3.org/2000/svg\"><x:rect/></svg>");
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / "outside.png").string()), png);
    const std::string pngHead = png.substr(0, 8);
    WriteSized(doc / "big.png", pngHead, TinyPdf::Internal::kMaxImageBytes + 1);
    TinyPdf::PdfOptions local;
    local.sourcePath = (doc / "doc.md").string();
    const std::string images = "![d](dot.png)\n\n![j](photo.png)\n\n![s](good.svg)\n\n![b](bad.svg)\n\n![o](../outside.png)\n\n"
                               "![big](big.png)\n\n![u](https://example.com/u.png)\n";
    result = Entries(images, entries, local);
    std::string zip;
    const TinyPdf::BuildResult zipped = TinyPdf::BuildEpub(images, local, zip);
    std::vector<ZipEntry> zipEntries;
    const bool imagesOk = result.Ok() && zipped.Ok() && CheckEntries(entries, "images") && result.failedImages == 4 &&
        ReadZip(zip, zipEntries) && FindZipped(zipEntries, "OEBPS/img/i0.png") != nullptr &&
        FindZipped(zipEntries, "OEBPS/img/i0.png")->method == 0 && FindZipped(zipEntries, "OEBPS/img/i0.png")->data == png &&
        FindZipped(zipEntries, "OEBPS/img/i1.jpg") != nullptr && FindZipped(zipEntries, "OEBPS/img/i1.jpg")->method == 0 &&
        FindZipped(zipEntries, "OEBPS/img/i1.jpg")->data == jpeg && FindZipped(zipEntries, "OEBPS/img/i2.svg") != nullptr &&
        FindZipped(zipEntries, "OEBPS/img/i2.svg")->data == svg && FindZipped(zipEntries, "OEBPS/img/i3.png") == nullptr &&
        FindZipped(zipEntries, "OEBPS/c0001.xhtml")->method == 8 && FindZipped(zipEntries, "OEBPS/style.css")->method == 8 &&
        Find(entries, "OEBPS/content.opf")->find("href=\"img/i1.jpg\" media-type=\"image/jpeg\"") != std::string::npos &&
        Find(entries, "OEBPS/c0001.xhtml")->find("<p>b</p>\n<p>o</p>\n<p>big</p>\n<p>u</p>") != std::string::npos;

    // All images: 256 MiB at most.
    std::string many;
    for (int k = 0; k < 8; k++) {
        WriteSized(doc / ("p" + std::to_string(k) + ".png"), pngHead, TinyPdf::Internal::kMaxImageBytes);
        many += "![p](p" + std::to_string(k) + ".png)\n\n";
    }
    result = Entries(many + "![last](dot.png)\n", entries, local);
    const bool allImagesOk = result.Ok() && result.failedImages == 1 && Find(entries, "OEBPS/img/i7.png") != nullptr &&
        Find(entries, "OEBPS/img/i8.png") == nullptr && Find(entries, "OEBPS/c0001.xhtml")->find("<p>last</p>") != std::string::npos;
    entries.clear();

    // --embed-fonts: a theme's faces whole while they total 32 MiB at most; none without it.
    WriteSized(folder / "regular.ttf", std::string("\0\1\0\0", 4), size_t(20) << 20);
    WriteSized(folder / "bold.ttf", std::string("\0\1\0\0", 4), size_t(20) << 20);
    WriteSized(folder / "italic.otf", "OTTO", 1024);
    TinyPdf::PdfOptions fonts;
    fonts.theme.fontPath = (folder / "regular.ttf").string();
    fonts.theme.fontBoldPath = (folder / "bold.ttf").string();
    fonts.theme.fontItalicPath = (folder / "italic.otf").string();
    fonts.embedFonts = true;
    result = Entries("Text\n", entries, fonts);
    const std::string* fontCss = Find(entries, "OEBPS/style.css");
    bool fontsOk = result.Ok() && CheckEntries(entries, "fonts") && Find(entries, "OEBPS/fonts/f0.ttf") != nullptr &&
        Find(entries, "OEBPS/fonts/f0.ttf")->size() == (size_t(20) << 20) && Find(entries, "OEBPS/fonts/f1.otf") != nullptr &&
        Find(entries, "OEBPS/fonts/f2.ttf") == nullptr && Occurrences(*fontCss, "@font-face") == 2 &&
        fontCss->find("font-style: italic; src: url(\"fonts/f1.otf\")") != std::string::npos;
    fonts.embedFonts = false;
    result = Entries("Text\n", entries, fonts);
    fontsOk = fontsOk && result.Ok() && Find(entries, "OEBPS/fonts/f0.ttf") == nullptr &&
        Find(entries, "OEBPS/style.css")->find("@font-face") == std::string::npos;
    std::error_code ignored;
    fs::remove_all(folder, ignored);
    if (!obsidianOk) return Fail("Obsidian's syntax and an embedded note");
    if (!imagesOk) return Fail("images: types, SVG, containment, size, URLs; stored and deflated entries");
    if (!allImagesOk) return Fail("256 MiB of images at most");
    if (!fontsOk) return Fail("--embed-fonts");

    // A theme's colours and cover; --black-text greys the style sheet and diagrams.
    TinyPdf::PdfOptions themed;
    themed.theme.cover = true;
    themed.theme.linkColor = 0x123456;
    if (!Entries("---\ntitle: Cover title\nauthor: Ann\n---\nText\n", entries, themed).Ok() || !CheckEntries(entries, "cover") ||
        Find(entries, "OEBPS/cover.xhtml") == nullptr ||
        Find(entries, "OEBPS/cover.xhtml")->find("<h1>Cover title</h1>\n<p>Ann</p>") == std::string::npos ||
        Find(entries, "OEBPS/content.opf")->find("<spine toc=\"ncx\">\n<itemref idref=\"cover\"/>\n<itemref idref=\"c0001\"/>") ==
            std::string::npos ||
        Find(entries, "OEBPS/style.css")->find("#123456") == std::string::npos)
        return Fail("a theme's colours and cover");
    const std::string diagram = "```mermaid\ngraph TD; A-->B\nstyle A fill:#f00\n```\n";
    if (!Entries(diagram, entries).Ok() || OnlyGreys(*Find(entries, "OEBPS/style.css")) ||
        OnlyGreys(*Find(entries, "OEBPS/img/d0.svg")))
        return Fail("colours without --black-text");
    TinyPdf::PdfOptions black = themed;
    black.blackText = true;
    if (!Entries(diagram, entries, black).Ok() || !OnlyGreys(*Find(entries, "OEBPS/style.css")) ||
        Find(entries, "OEBPS/img/d0.svg") == nullptr || !OnlyGreys(*Find(entries, "OEBPS/img/d0.svg")))
        return Fail("--black-text: greys");

    // Status symbols stay as written, in text, headings, cells and the title, also in a book parsed
    // on several threads (from 256 KiB); the PDF's standard fonts show them as [OK], [!] and [X].
    const char* const check = "\xE2\x9C\x85";
    const char* const cross = "\xE2\x9D\x8C";
    if (!Entries(std::string("# Done ") + check + "\n\n| a | b |\n|---|---|\n| " + check + " | " + cross +
                     " |\n\nWarn \xE2\x9A\xA0\xEF\xB8\x8F here.\n",
                 entries).Ok() ||
        !CheckEntries(entries, "symbols"))
        return Fail("status symbols");
    const std::string& symbols = *Find(entries, "OEBPS/c0001.xhtml");
    if (symbols.find("[OK]") != std::string::npos || symbols.find("[X]") != std::string::npos ||
        symbols.find("[!]") != std::string::npos ||
        symbols.find(std::string("<h1 id=\"h0\">Done ") + check + "</h1>") == std::string::npos ||
        symbols.find(std::string("<td>") + check + "</td><td>" + cross + "</td>") == std::string::npos ||
        symbols.find("Warn \xE2\x9A\xA0\xEF\xB8\x8F here.") == std::string::npos ||
        Find(entries, "OEBPS/content.opf")->find(std::string("<dc:title>Done ") + check + "</dc:title>") == std::string::npos)
        return Fail("status symbols as written");
    TinyPdf::Book symbolBook;
    for (int file = 0; file < 8; file++) {
        std::string text = "# File " + std::to_string(file) + ' ' + check + "\n\n";
        while (text.size() < 40000) text += std::string("Status ") + check + " and " + cross + " in a long file.\n\n";
        symbolBook.chapters.push_back({ text, "s" + std::to_string(file) + ".md", "", 0, false });
    }
    if (!TinyPdf::Internal::BuildBookEpubEntries(symbolBook, defaults, entries).Ok() || Chapters(entries) != 8)
        return Fail("a book of status symbols");
    for (const PackageEntry& entry : entries) {
        if (EndsWith(entry.name, ".xhtml") && entry.data.find("[OK]") != std::string::npos)
            return Fail(("status symbols in a book parsed on several threads: " + entry.name).c_str());
    }

    // Limits: 128 MiB of Markdown, 64 MiB of formula SVGs.
    std::string bytes = "old";
    if (TinyPdf::BuildEpub(std::string((size_t(128) << 20) + 1, 'a'), defaults, bytes).error !=
            TinyPdf::BuildError::SourceTooLarge ||
        !bytes.empty())
        return Fail("128 MiB of Markdown at most");
    TinyPdf::Book large;
    large.chapters.push_back({ std::string(size_t(64) << 20, 'a'), "a.md", "", 0, false });
    large.chapters.push_back({ std::string((size_t(64) << 20) + 1, 'b'), "b.md", "", 0, false });
    if (TinyPdf::Internal::BuildBookEpubEntries(large, defaults, entries).error != TinyPdf::BuildError::SourceTooLarge)
        return Fail("a book of 128 MiB of Markdown at most");
    large.chapters.clear();
    std::string formulas;
    for (int k = 0; k < 40000; k++) formulas += "$x_{" + std::to_string(k) + "}$\n\n";
    result = Entries(formulas, entries);
    const std::string* const spent = Find(entries, "OEBPS/c0001.xhtml");
    size_t mathBytes = 0;
    for (size_t at = spent->find("<svg "); at != std::string::npos; at = spent->find("<svg ", at + 1)) {
        mathBytes += spent->find("</svg>", at) + 6 - at;
    }
    if (!result.Ok() || Occurrences(*spent, "<svg ") >= 40000 || mathBytes > (size_t(64) << 20) ||
        mathBytes < (size_t(63) << 20) || spent->find("<code>$x_{39999}$</code>") == std::string::npos)
        return Fail("64 MiB of formula SVGs, then the TeX source");
    return true;
}

// The findings of the code review (run R1), each as the input that showed it.
bool CheckEpubCodeReview() {
    using parse_limits_tests::Bounded;
    std::vector<PackageEntry> entries;
    TinyPdf::BuildResult result;
    const fs::path folder = TempFolder();
    const auto write = [&](const char* name, const std::string& bytes) {
        fs::create_directories((folder / name).parent_path());
        RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / name).string()), bytes);
    };
    write("dot.png", DotPng());
    TinyPdf::PdfOptions local;
    local.sourcePath = (folder / "doc.md").string();

    // A file is read once a build however its path is spelled, and so is one that is no image:
    // 300 spellings each of two 24 MiB files were 600 reads.
    WriteSized(folder / "big.png", "\x89PNG\r\n\x1a\n", size_t(24) << 20);
    WriteSized(folder / "big.txt", "text", size_t(24) << 20);
    std::string spellings, dots;
    for (int k = 0; k < 300; k++) {
        dots += "./";
        spellings += "![p](" + dots + "big.png)\n\n![t](" + dots + "big.txt)\n\n";
    }
    const bool readOnce = Bounded("300 spellings of two 24 MiB images", 2.0, 256, [&]() {
        result = Entries(spellings, entries, local);
        const std::string* chapter = Find(entries, "OEBPS/c0001.xhtml");
        return result.Ok() && result.failedImages == 300 && chapter != nullptr &&
            Occurrences(*chapter, "src=\"img/i0.png\"") == 300 && Find(entries, "OEBPS/img/i1.png") == nullptr;
    });
    entries.clear();

    // A row of images shows those it can beside the alt text of one it cannot, and adds no file
    // no chapter shows; with none to show, the PDF's fallback paragraph.
    result = Entries("<p><img src=\"dot.png\" alt=\"one\"> <img src=\"gone.png\" alt=\"gone\"></p>\n\n"
                     "<p><img src=\"no.png\" alt=\"a\"> <img src=\"none.png\" alt=\"b\"></p>\n",
                     entries, local);
    const bool rowsOk = result.Ok() && CheckEntries(entries, "rows") && result.failedImages == 3 &&
        Find(entries, "OEBPS/c0001.xhtml")->find("<img src=\"img/i0.png\" alt=\"one\"/>gone</div>") != std::string::npos &&
        Find(entries, "OEBPS/c0001.xhtml")->find("<p>a \xC2\xB7 b</p>") != std::string::npos;

    // A book file without a path resolves its images from the book's folder, as the PDF does, not
    // from the file before it.
    write("a/pic.png", DotPng());
    TinyPdf::Book book;
    book.directory = folder.string();
    book.chapters.push_back({ "# One\n\n![a](pic.png)\n", (folder / "a" / "one.md").string(), "", 0, false });
    book.chapters.push_back({ "# Two\n\n![b](pic.png)\n", "", "", 0, false });
    const TinyPdf::BuildResult epubBook = TinyPdf::Internal::BuildBookEpubEntries(book, TinyPdf::PdfOptions(), entries);
    std::string pdf;
    const TinyPdf::BuildResult pdfBook = TinyPdf::BuildBookPdf(book, TinyPdf::PdfOptions(), pdf);
    const bool pathlessOk = epubBook.Ok() && pdfBook.Ok() && epubBook.failedImages == 1 && pdfBook.failedImages == 1;

    // --embed-fonts without a regular face embeds none: the family would set all text bold.
    WriteSized(folder / "bold.ttf", std::string("\0\1\0\0", 4), 1024);
    TinyPdf::PdfOptions fonts;
    fonts.theme.fontPath = (folder / "missing.ttf").string();
    fonts.theme.fontBoldPath = (folder / "bold.ttf").string();
    fonts.embedFonts = true;
    result = Entries("Text\n", entries, fonts);
    const bool fontsOk = result.Ok() && Find(entries, "OEBPS/fonts/f0.ttf") == nullptr &&
        Find(entries, "OEBPS/style.css")->find("@font-face") == std::string::npos &&
        Find(entries, "OEBPS/style.css")->find("RayoTheme") == std::string::npos;

    // A theme's logo that cannot be read counts as a failed image, as in the PDF.
    TinyPdf::PdfOptions logo;
    logo.theme.cover = true;
    logo.theme.logoPath = (folder / "missing-logo.png").string();
    result = Entries("Text\n", entries, logo);
    const bool logoOk = result.Ok() && result.failedImages == 1 && Find(entries, "OEBPS/cover.xhtml") != nullptr;
    std::error_code ignored;
    fs::remove_all(folder, ignored);
    if (!readOnce) return Fail("an image file read once whatever its spelling");
    if (!rowsOk) return Fail("a row of images that partly fails");
    if (!pathlessOk) return Fail("a book file without a path");
    if (!fontsOk) return Fail("--embed-fonts without a regular face");
    if (!logoOk) return Fail("a theme logo that cannot be read");

    // A link of 100,000 runs before a 1 MB target, and one to a 1 MB fragment no heading has,
    // which is refused: the target's bytes are compared, and the link asked for, once a link.
    std::string label;
    for (int k = 0; k < 50000; k++) label += "*a* b ";
    const std::string target(1 << 20, 'y');
    if (!Bounded("links of 100,000 runs to 1 MB targets", 3.0, 512, [&]() {
            if (!Entries("[" + label + "](http://x.org/" + target + ")\n\n[" + label + "](#" + target + ")\n", entries).Ok())
                return false;
            const std::string& links = *Find(entries, "OEBPS/c0001.xhtml");
            return Occurrences(links, "<a ") == 1 && Occurrences(links, "<em>a</em>") == 100000;
        }))
        return false;

    // Chapters are packed while the next are written, on helper threads where the process may use more than one
    // CPU, but for those with a link to a later one: the EPUB is the entries zipped one by one on this thread,
    // those of every EPUB as they were deflated ahead.
    std::string formulas;
    for (int k = 0; k < 120; k++) {
        const std::string number = std::to_string(k);
        formulas += "# H" + number + "\n\n$x_{" + number + "} + \\frac{a}{b^" + number + "}$[^" + number + "] [back](#h0)" +
            (k % 7 == 0 ? " [on](#h119)" : "") + "\n\n[^" + number + "]: Note.\n\n\\pagebreak\n\n";
    }
    std::string epub, zipped;
    if (!TinyPdf::BuildEpub(formulas, TinyPdf::PdfOptions(), epub).Ok() || !Entries(formulas, entries).Ok())
        return Fail("the chapters' EPUB");
    std::vector<ZipEntry> read;
    RayoMd::File::Pieces whole(zipped);
    ZipWriter zip(whole);
    if (!ReadZip(epub, read) || read.size() != entries.size()) return Fail("the chapters' EPUB does not read back");
    for (size_t k = 0; k < entries.size(); k++) {
        const PackageEntry& entry = entries[k];
        if (read[k].name != entry.name || read[k].data != entry.data) return Fail("entries packed on helper threads");
        // One with known pieces as it is in the EPUB, any other as this thread deflates it.
        const size_t begin = read[k].offset + 30 + entry.name.size();
        const std::string_view packed = std::string_view(epub).substr(begin, Le32(epub, read[k].offset + 18));
        if (!(!entry.known.empty() ? zip.AddPacked(entry.name, packed, 8, Le32(epub, read[k].offset + 14), static_cast<uint32_t>(entry.data.size()))
              : entry.deflate      ? zip.AddDeflated(entry.name, entry.data)
                                   : zip.AddStored(entry.name, entry.data)))
            return Fail("the chapters' entries zipped");
    }
    zip.Finish();
    if (zipped != epub || Chapters(entries) != 120 || !CheckEntries(entries, "chapters packed ahead"))
        return Fail("entries packed on helper threads");

    // A host with a colon or none, which URL parsers refuse, stays text.
    if (!Entries("[p](http://localhost:PORT:8080/) [e](http://) [f](https:///p) [u](http://@/) [v](http://[]/) "
                 "[ok](http://h:8080/) [urn](urn:x)\n", entries).Ok() ||
        Occurrences(*Find(entries, "OEBPS/c0001.xhtml"), "<a ") != 2)
        return Fail("hosts URL parsers refuse");

    // A table of contents that writes nothing (a second one) starts no chapter after a page break.
    if (!Entries("[TOC]\n\n# A\n\nText\n\n\\pagebreak\n\n[TOC]\n", entries).Ok() || !CheckEntries(entries, "contents") ||
        Chapters(entries) != 1)
        return Fail("a page break before a block that writes nothing");

    // Language tags: RFC 5646's well-formed ones; others give the EPUB "und" and the PDF no /Lang.
    for (const char* tag : { "en", "en-US", "zh-Hant-TW", "sr-Latn-RS", "es-419", "de-CH-1996", "zh-min-nan", "x-private",
                             "en-x-a", "en-a-bbb-x-c", "i-klingon", "en-GB-oed", "abcd", "abcde-US" }) {
        if (!TinyPdf::Internal::IsLanguageTag(tag)) return Fail((std::string("a well-formed language tag refused: ") + tag).c_str());
    }
    for (const char* tag : { "", "e", "i", "en-", "-en", "en--US", "en-a", "en-x", "en-a-b", "en-US-GB", "1en", "abcdefghi",
                             "en-Latn-abc", "en-12", "i-xyz", "en_US" }) {
        if (TinyPdf::Internal::IsLanguageTag(tag)) return Fail((std::string("a malformed language tag accepted: ") + tag).c_str());
    }
    if (!Entries("---\nlang: en-a\n---\nText\n", entries).Ok() ||
        Find(entries, "OEBPS/content.opf")->find("<dc:language>und</dc:language>") == std::string::npos)
        return Fail("a malformed language tag in the front matter");
    return true;
}

bool CheckEpub() {
    return CheckEpubWriter() && CheckEpubReview() && CheckEpubContract() && CheckEpubCodeReview();
}

} // namespace epub_tests
