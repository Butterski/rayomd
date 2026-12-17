// SPDX-License-Identifier: Apache-2.0

// Needs <cstdint>, <cstring>, <iostream>, <string>, <vector>, libdeflate.h,
// src/common/crc32.h, src/core/zip_writer.h, src/core/xml_check.h; hardening_tests::Crc32.
// EPUB output: the CRC-32, the ZIP writer, the XML well-formedness check.
// Included inside the anonymous namespace of tests/core_tests.cpp.

namespace epub_tests {

using TinyPdf::Internal::XmlWellFormed;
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
    for (size_t size = 0; size <= bytes.size(); size += size < 64 ? 1 : 61) {
        if (RayoMd::Crc32(bytes.data(), size) != hardening_tests::Crc32(bytes.data(), size)) return Fail("CRC-32");
        // Continued over two pieces.
        const size_t half = size / 3;
        if (RayoMd::Crc32(bytes.data() + half, size - half, RayoMd::Crc32(bytes.data(), half)) !=
            hardening_tests::Crc32(bytes.data(), size))
            return Fail("CRC-32 in pieces");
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
    // The same entries give the same bytes.
    std::string again;
    ZipWriter second(again);
    second.AddStored("mimetype", "application/epub+zip");
    second.AddDeflated("OEBPS/a.xhtml", text);
    second.AddDeflated("OEBPS/noise.bin", noise);
    second.AddDeflated("OEBPS/empty.css", "");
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

bool CheckEpubPieces() {
    return CheckCrc32() && CheckZipWriter() && CheckXmlWellFormed();
}

} // namespace epub_tests
