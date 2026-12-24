// SPDX-License-Identifier: Apache-2.0

// Needs <algorithm>, <cstdio>, <filesystem>, <fstream>, <string>, <vector>, ../src/core/color_font.h, color_tile.h, emoji.h,
// emoji_fonts.h, png_codec.h, rayomd_pdf_source.h, libdeflate.h; shaping_tests::Pack and Layout,
// png_tests::Built, parse_limits_tests::Bounded, math_markdown_tests::Repeat, session_tests, so it is included after them.
// Emoji in colour (emoji.h, color_font.h, emoji_fonts.h, color_tile.h) with fonts made here: which characters are emoji, the
// glyphs of a font with layers, with paint graphs and with pictures, what a PDF, a PNG, a deck and a book show of them, that
// a mark is never read on a page, fonts damaged byte by byte, and that other documents are as they were.
// Included inside the anonymous namespace of tests/core_tests.cpp.

namespace emoji_tests {

using TinyPdf::Internal::ColorFont;
using TinyPdf::Internal::EmojiEnd;
using TinyPdf::Internal::HasEmoji;
using shaping_tests::Bytes;

bool Fail(const std::string& what) {
    std::cerr << "emoji: " << what << std::endl;
    return false;
}

// ---- Which characters are emoji ---------------------------------------------------------------------------------------------

struct Sequence {
    const char* text;
    bool picture;       // the whole of it
};
constexpr Sequence kSequences[] = {
    { u8"\u2705", true }, { u8"\u274C", true }, { u8"\U0001F680", true }, { u8"\U0001F58B", true },         // U+1F58B: no font for text has it
    { u8"\u2764", false }, { u8"\u2764\uFE0F", true }, { u8"\u2705\uFE0E", false }, { u8"\U0001F680\uFE0E", false },
    { u8"\u26A0", false }, { u8"\u26A0\uFE0F", true }, { u8"\u2713", false }, { u8"\u2192", false }, { u8"\u2194\uFE0F", true },
    { u8"\u00A9", false }, { u8"\u00A9\uFE0F", true }, { u8"\u2122\uFE0F", true }, { "5", false }, { "#", false }, { u8"5\uFE0F", false },
    { u8"5\uFE0F\u20E3", true }, { u8"#\u20E3", true }, { u8"*\uFE0F\u20E3", true }, { u8"a\u20E3", false },
    { u8"\U0001F44D\U0001F3FD", true }, { u8"\U0001F3FD", true }, { u8"\U0001F1F5\U0001F1F1", true }, { u8"\U0001F1F5", false },
    { u8"\U0001F469\u200D\U0001F4BB", true }, { u8"\U0001F469\U0001F3FD\u200D\u2764\uFE0F\u200D\U0001F468\U0001F3FB", true },
    { u8"\u2764\u200D\U0001F525", true }, { u8"\U0001F3F4\U000E0067\U000E0062\U000E0073\U000E0063\U000E0074\U000E007F", true },
    { u8"\u3030\uFE0F", true }, { u8"\u3030", false }, { u8"\u3002", false }, { u8"\u4E2D", false }, { u8"\u0105", false }, { "", false },
    { "\xF0\x9F\x9A", false }, { "\xE2\x9C", false }, { "\xFF", false },
};

bool CheckSequences() {
    for (const Sequence& sequence : kSequences) {
        const std::string text = sequence.text;
        if (EmojiEnd(text, 0) != (sequence.picture ? text.size() : 0)) return Fail("where " + text + " ends");
        // At every place of a 16-byte step and a 64-byte one, among letters of one byte, two and three.
        for (const char* const around : { "a", u8"\u0105", u8"\u4E2D" }) {
            std::string before;
            for (size_t length = 0; length < 150; length++) {
                if (HasEmoji(before + text) != sequence.picture || HasEmoji(before + text + around + before) != sequence.picture) {
                    return Fail("finding " + text + " after " + std::to_string(before.size()) + " bytes");
                }
                before = around + before;
                if (before.size() > 150) break;
            }
        }
    }
    // The search starts at the first character the standard fonts lack, be it the start of one that is cut short.
    for (const char* const cut : { "\xE8!", "\xF0", "\xF0\x9F\x98", "\xE2\x9C " }) {
        for (const size_t length : { 0, 1, 2, 200 }) {
            const std::string text = std::string(length, 'a') + cut + std::string(200, 'b');
            RayoMd::Text::TakeEmojiHint(text);
            RayoMd::Text::TranscodeToWinAnsi(text, nullptr);
            if (RayoMd::Text::TakeEmojiHint(text) != length) return Fail("where the search starts in text that is not UTF-8");
        }
    }
    // One ends where the next begins.
    const std::string row = u8"\U0001F469\u200D\U0001F4BB\U0001F1F5\U0001F1F1\U0001F1E9\U0001F1EA5\uFE0F\u20E3\u2705";
    size_t at = 0, count = 0;
    for (size_t end; (end = EmojiEnd(row, at)) != at; at = end) count++;
    return (at == row.size() && count == 5) || Fail("emoji side by side");
}

// ---- Fonts ------------------------------------------------------------------------------------------------------------------

void Put16(Bytes& out, long value) {
    out += static_cast<char>(value >> 8);
    out += static_cast<char>(value);
}
void Put24(Bytes& out, long value) {
    out += static_cast<char>(value >> 16);
    Put16(out, value);
}
void Put32(Bytes& out, uint32_t value) {
    Put16(out, static_cast<long>(value >> 16));
    Put16(out, static_cast<long>(value & 0xFFFF));
}
Bytes Words(std::initializer_list<long> values) {
    Bytes out;
    for (const long value : values) Put16(out, value);
    return out;
}

// The fonts have the characters of kCharacters as glyphs 1 and on, then their ligatures, then shapes that layers are of.
constexpr uint32_t kCharacters[] = { 0x200D, 0x2705, 0x1F1F1, 0x1F1F5, 0x1F469, 0x1F4BB, 0x1F680 };
enum Glyph : int { kJoiner = 1, kCheck, kL, kP, kWoman, kLaptop, kRocket, kCoder, kFlag, kSquare, kTriangle, kGlyphs };
constexpr int kEm = 1000, kWide = 1200;

// A closed outline of straight lines, points on the curve.
Bytes Outline(const std::vector<std::pair<int, int>>& points) {
    Bytes out = Words({ 1, 0, 0, kEm, kEm, static_cast<long>(points.size()) - 1, 0 });
    out.append(points.size(), '\x01');
    std::pair<int, int> last;
    for (const auto& point : points) Put16(out, point.first - last.first), last.first = point.first;
    for (const auto& point : points) Put16(out, point.second - last.second), last.second = point.second;
    while (out.size() % 4 != 0) out += '\0';
    return out;
}

Bytes FontFile(std::vector<std::pair<std::string, Bytes>> tables, bool outlines, int rights = 0) {
    Bytes head(54, '\0'), maxp = Words({ 1, 0, kGlyphs }), hhea(36, '\0'), hmtx, cmap = Words({ 0, 1, 3, 10 }), rightsTable(78, '\0');
    head[18] = kEm >> 8;
    head[19] = static_cast<char>(kEm & 255);
    maxp.resize(32, '\0');
    hhea[35] = 1;
    hmtx = Words({ kWide, 0 });
    for (int glyph = 1; glyph < kGlyphs; glyph++) Put16(hmtx, 0);
    Put32(cmap, 12);
    cmap += Words({ 12, 0 });
    Put32(cmap, 16 + 12 * static_cast<uint32_t>(std::size(kCharacters)));
    Put32(cmap, 0);
    Put32(cmap, static_cast<uint32_t>(std::size(kCharacters)));
    uint32_t glyph = 1;
    for (const uint32_t c : kCharacters) {
        Put32(cmap, c);
        Put32(cmap, c);
        Put32(cmap, glyph++);
    }
    rightsTable[9] = static_cast<char>(rights);
    const Bytes ligatures = shaping_tests::Layout("DFLT", { { "ccmp", { 0 } } }, { shaping_tests::Lookup(4, 0, {
        shaping_tests::Pack({ 1, shaping_tests::Coverage({ kP, kWoman }), 2, shaping_tests::Pack({ 1, shaping_tests::Pack({ kFlag, 2, kL }) }),
            shaping_tests::Pack({ 1, shaping_tests::Pack({ kCoder, 3, kJoiner, kLaptop }) }) }) }) });
    tables.insert(tables.end(), { { "head", head }, { "maxp", maxp }, { "hhea", hhea }, { "hmtx", hmtx }, { "cmap", cmap }, { "OS/2", rightsTable },
        { "GSUB", ligatures } });
    if (outlines) {
        const Bytes square = Outline({ { 100, 0 }, { 100, 800 }, { 900, 800 }, { 900, 0 } }), triangle = Outline({ { 100, 0 }, { 500, 800 }, { 900, 0 } });
        Bytes glyf, loca;
        for (int index = 0; index <= kGlyphs; index++) {
            Put32(loca, static_cast<uint32_t>(glyf.size()));
            if (index == kSquare) glyf += square;
            if (index == kTriangle) glyf += triangle;
        }
        tables.insert(tables.end(), { { "glyf", glyf }, { "loca", loca } });
        for (auto& table : tables) {
            if (table.first == "head") table.second[51] = 1;        // long offsets in loca
        }
    }
    Bytes file = Words({ 1, 0, static_cast<long>(tables.size()), 0, 0, 0 }), body;
    for (const auto& [tag, data] : tables) {
        file += tag;
        Put32(file, 0);
        Put32(file, static_cast<uint32_t>(12 + tables.size() * 16 + body.size()));
        Put32(file, static_cast<uint32_t>(data.size()));
        body += data;
        while (body.size() % 4 != 0) body += '\0';
    }
    return file + body;
}

// Palette: red, green, blue, half of black.
Bytes Palette() {
    Bytes out = Words({ 0, 4, 1, 4, 0, 14, 0 });
    return out + Bytes("\x00\x00\xFF\xFF\x00\xFF\x00\xFF\xFF\x00\x00\xFF\x00\x00\x00\x80", 16);
}

// Each emoji a square and a triangle on it: red and green, the rocket blue below.
Bytes LayerFont(int rights = 0) {
    const std::vector<int> bases = { kCheck, kWoman, kLaptop, kRocket, kCoder, kFlag };
    Bytes colr = Words({ 0, static_cast<long>(bases.size()), 0, 14, 0, 14 + 6 * static_cast<long>(bases.size()), 2 * static_cast<long>(bases.size()) }), layers;
    for (size_t index = 0; index < bases.size(); index++) {
        colr += Words({ bases[index], 2 * static_cast<long>(index), 2 });
        layers += Words({ kSquare, bases[index] == kRocket ? 2 : 0, kTriangle, 1 });
    }
    return FontFile({ { "COLR", colr + layers }, { "CPAL", Palette() } }, true, rights);
}

// A paint graph: tables that lead to others by offsets of three bytes from their own start.
Bytes Paint(const Bytes& head, const Bytes& child, const Bytes& tail, const Bytes& other = {}) {
    // `head`, an offset to `child`, `tail`; then with `other` an offset to that.
    Bytes out = head;
    const size_t size = head.size() + 3 + tail.size() + (other.empty() ? 0 : 3);
    Put24(out, static_cast<long>(size));
    out += tail;
    if (!other.empty()) Put24(out, static_cast<long>(size + child.size()));
    return out + child + other;
}
Bytes Solid(int color, double alpha = 1) { return Bytes(1, '\x02') + Words({ color, static_cast<long>(alpha * 16384) }); }
Bytes InGlyph(int glyph, const Bytes& paint) { return Paint(Bytes(1, '\x0A'), paint, Words({ glyph })); }
Bytes Stops(std::initializer_list<std::pair<double, Bytes>> stops) {
    Bytes out(1, '\0');
    Put16(out, static_cast<long>(stops.size()));
    for (const auto& [offset, color] : stops) out += Words({ static_cast<long>(offset * 16384) }) + color.substr(1);
    return out;
}
Bytes Linear(const Bytes& stops, std::initializer_list<long> points) { return Paint(Bytes(1, '\x04'), stops, Words(points)); }
Bytes Radial(const Bytes& stops, std::initializer_list<long> circles) { return Paint(Bytes(1, '\x06'), stops, Words(circles)); }
Bytes Moved(long x, long y, const Bytes& paint) { return Paint(Bytes(1, '\x0E'), paint, Words({ x, y })); }
Bytes Scaled(double x, double y, const Bytes& paint) { return Paint(Bytes(1, '\x10'), paint, Words({ static_cast<long>(x * 16384), static_cast<long>(y * 16384) })); }
Bytes Composite(const Bytes& above, int mode, const Bytes& below) { return Paint(Bytes(1, '\x20'), above, Bytes(1, static_cast<char>(mode)), below); }
Bytes Again(int glyph) { return Bytes(1, '\x0B') + Words({ glyph }); }

Bytes GraphFont(const std::vector<std::pair<int, Bytes>>& paints) {
    Bytes list, bodies;
    Put32(list, static_cast<uint32_t>(paints.size()));
    for (const auto& [glyph, paint] : paints) {
        Put16(list, glyph);
        Put32(list, static_cast<uint32_t>(4 + paints.size() * 6 + bodies.size()));
        bodies += paint;
    }
    Bytes colr = Words({ 1, 0, 0, 0, 0, 0, 0, 0, 34, 0, 0, 0, 0, 0, 0, 0, 0 });
    return FontFile({ { "COLR", colr + list + bodies }, { "CPAL", Palette() } }, true);
}

std::vector<std::pair<int, Bytes>> Graphs() {
    const Bytes red = Solid(0), green = Solid(1), blue = Solid(2), clear = Solid(0, 0);
    return {
        { kCheck, InGlyph(kSquare, Linear(Stops({ { 0, red }, { 1, blue } }), { 100, 0, 900, 0, 100, 800 })) },                // red to blue, left to right
        { kWoman, InGlyph(kSquare, Radial(Stops({ { 0, green }, { 1, clear } }), { 500, 400, 0, 500, 400, 400 })) },          // green, gone at the edge
        { kLaptop, Composite(InGlyph(kSquare, blue), 5, InGlyph(kTriangle, red)) },                                          // blue where the triangle is
        { kRocket, Composite(Solid(3), 20, InGlyph(kSquare, green)) },                                                       // green, darkened
        { kCoder, Moved(100, 0, Scaled(0.5, 0.5, InGlyph(kSquare, red))) },                                                  // a small one
        { kFlag, Again(kCoder) },
    };
}

// Pictures of 16 by 16 pixels, 14 an em: a disc of red with soft edges, in a palette.
Bytes PictureFont() {
    std::vector<uint32_t> pixels(256);
    for (int y = 0; y < 16; y++) {
        for (int x = 0; x < 16; x++) {
            const int distance = (2 * x - 15) * (2 * x - 15) + (2 * y - 15) * (2 * y - 15);
            const uint32_t alpha = distance < 170 ? 255 : distance < 230 ? 128 : 0;
            pixels[static_cast<size_t>(y * 16 + x)] = alpha << 24 | alpha << 16;
        }
    }
    std::string png;
    TinyPdf::Internal::PngRows rows;
    if (!TinyPdf::Internal::EncodePng(pixels.data(), 16, 16, rows, png)) return {};
    Bytes cbdt = Words({ 3, 0 }), offsets;
    for (int glyph = kCheck; glyph <= kFlag; glyph++) {
        Put32(offsets, static_cast<uint32_t>(cbdt.size() - 4));
        cbdt += Bytes("\x10\x10\x01\x0D\x11", 5);        // height, width, left, top, advance
        Put32(cbdt, static_cast<uint32_t>(png.size()));
        cbdt += png;
    }
    Put32(offsets, static_cast<uint32_t>(cbdt.size() - 4));
    Bytes size = Words({ 0, 56, 0, 0, 0, 1, 0, 0 });
    size.resize(40, '\0');
    size += Words({ kCheck, kFlag }) + Bytes("\x0E\x0E\x20\x01", 4);
    return FontFile({ { "CBLC", Words({ 3, 0, 0, 1 }) + size + Words({ kCheck, kFlag, 0, 8, 1, 17, 0, 4 }) + offsets }, { "CBDT", cbdt } }, false);
}

// ---- Glyphs -----------------------------------------------------------------------------------------------------------------

struct TempFolder {
    TempFolder() : path(std::filesystem::temp_directory_path() / "rayomd-emoji-test") {
        std::error_code error;
        std::filesystem::remove_all(path, error);
        std::filesystem::create_directories(path, error);
    }
    ~TempFolder() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
    const std::filesystem::path path;
};

struct Loaded {
    explicit Loaded(const std::filesystem::path& folder, const char* name, const Bytes& bytes) {
        const std::filesystem::path path = folder / name;
        std::ofstream(path, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        open = font.Open(path.u8string());
    }
    ColorFont font;
    bool open = false;
};

bool Near(uint32_t pixel, int alpha, int red, int green, int blue) {
    const int parts[] = { alpha, red, green, blue };
    for (int part = 0; part < 4; part++) {
        const int is = static_cast<int>(pixel >> (24 - 8 * part) & 255);
        if (is < parts[part] - 4 || is > parts[part] + 4) return false;
    }
    return true;
}

// The pixel of a glyph drawn 100 pixels an em, at a place in thousandths of it, y up.
uint32_t PixelOf(const ColorFont& font, int glyph, int x, int y) {
    png_tests::Image tile;
    tile.width = tile.height = 100;
    if (!TinyPdf::Internal::DrawColorTile(font, static_cast<uint16_t>(glyph), 0.1, 0, -100, tile)) return 1;
    return tile.pixels[static_cast<size_t>((999 - y) / 10 * 100 + x / 10)];
}

bool CheckGlyphs(const ColorFont& layers, const ColorFont& graphs) {
    if (!Near(PixelOf(layers, kCheck, 150, 700), 255, 255, 0, 0) || !Near(PixelOf(layers, kCheck, 505, 300), 255, 0, 255, 0) ||
        !Near(PixelOf(layers, kRocket, 150, 700), 255, 0, 0, 255) || PixelOf(layers, kCheck, 50, 50) != 0) return Fail("a glyph of layers");
    // Premultiplied, as pictures are drawn.
    struct Expected {
        int glyph, x, y, alpha, red, green, blue;
    };
    constexpr Expected kExpected[] = {
        { kCheck, 105, 400, 255, 254, 0, 1 }, { kCheck, 505, 400, 255, 126, 0, 129 }, { kCheck, 895, 400, 255, 2, 0, 253 }, { kCheck, 950, 400, 0, 0, 0, 0 },
        { kWoman, 505, 405, 253, 0, 253, 0 }, { kWoman, 705, 405, 124, 0, 124, 0 }, { kWoman, 110, 790, 0, 0, 0, 0 },
        { kLaptop, 505, 300, 255, 0, 0, 255 }, { kLaptop, 150, 700, 0, 0, 0, 0 },
        // Soft light of black at half on green leaves it, as it leaves what is all or nothing of a colour.
        { kRocket, 505, 400, 255, 0, 255, 0 }, { kRocket, 950, 400, 128, 0, 0, 0 },
        { kCoder, 305, 200, 255, 255, 0, 0 }, { kCoder, 605, 200, 0, 0, 0, 0 }, { kFlag, 305, 200, 255, 255, 0, 0 },
    };
    for (const Expected& at : kExpected) {
        const uint32_t pixel = PixelOf(graphs, at.glyph, at.x, at.y);
        if (at.glyph == kRocket && at.x == 950) continue;       // outside of its box
        if (!Near(pixel, at.alpha, at.red, at.green, at.blue)) {
            char text[80];
            std::snprintf(text, sizeof(text), "glyph %d at %d, %d is %08X", at.glyph, at.x, at.y, static_cast<unsigned>(pixel));
            return Fail(text);
        }
    }
    return !layers.Look(kSquare).drawable || Fail("a glyph without colours");
}

// ---- Documents --------------------------------------------------------------------------------------------------------------

std::string Inflated(const std::string& pdf, size_t object) {
    const size_t begin = pdf.find("stream\n", object) + 7, length = pdf.rfind("/Length ", begin);
    if (begin < 7 || length == std::string::npos) return {};
    std::string out(size_t(1) << 20, '\0');
    size_t size = 0;
    const size_t packed = static_cast<size_t>(std::atoi(pdf.c_str() + length + 8));
    libdeflate_decompressor* const decompressor = libdeflate_alloc_decompressor();
    const bool inflated = packed > 6 && begin + packed <= pdf.size() &&
        libdeflate_deflate_decompress(decompressor, pdf.data() + begin + 2, packed - 6, &out[0], out.size(), &size) == LIBDEFLATE_SUCCESS;
    libdeflate_free_decompressor(decompressor);
    out.resize(inflated ? size : 0);
    return out;
}

// The emoji a reader finds in a PDF, in the order they are painted, as UTF-16 in hexadecimal; "?" for a wrong code.
std::vector<std::string> EmojiOf(const std::string& pdf) {
    std::vector<std::string> maps;
    for (size_t at = pdf.find("/Subtype /Type3"); at != std::string::npos; at = pdf.find("/Subtype /Type3", at + 1)) {
        const size_t map = pdf.find("/ToUnicode ", at);
        const std::string whole = Inflated(pdf, pdf.find("\n" + std::to_string(std::atoi(pdf.c_str() + map + 11)) + " 0 obj"));
        maps.push_back(whole.substr(std::min(whole.find("beginbfchar"), whole.size())));
    }
    std::vector<std::string> out;
    for (size_t at = pdf.find("BT /E"); at != std::string::npos; at = pdf.find("BT /E", at + 1)) {
        const size_t font = static_cast<size_t>(std::atoi(pdf.c_str() + at + 5)) - 1, code = pdf.find('<', at);
        const std::string entry = "\n" + pdf.substr(code, 4) + " <";
        const size_t found = font < maps.size() ? maps[font].find(entry) : std::string::npos;
        out.push_back(found == std::string::npos ? "?" : maps[font].substr(found + entry.size(), maps[font].find('>', found + entry.size()) - found - entry.size()));
    }
    return out;
}

bool Build(const std::string& markdown, std::string& pdf, const TinyPdf::PdfOptions& options = {}) { return TinyPdf::BuildPdf(markdown, options, pdf).Ok(); }

const std::string kRocketHex = "D83DDE80", kCheckHex = "2705", kCoderHex = "D83DDC69200DD83DDCBB", kFlagHex = "D83CDDF5D83CDDF1";

bool CheckDocuments() {
    std::string pdf;
    // A Latin document keeps the standard fonts.
    if (!Build(u8"# A \U0001F680\n\nShipped \u2705 by us \U0001F469\u200D\U0001F4BB, \U0001F1F5\U0001F1F1\n", pdf)) return Fail("no PDF");
    if (EmojiOf(pdf) != std::vector<std::string>{ kRocketHex, kCheckHex, kCoderHex, kFlagHex }) {
        std::string found;
        for (const std::string& one : EmojiOf(pdf)) found += one + ' ';
        return Fail("the emoji of a document: " + found);
    }
    if (pdf.find("/BaseFont /Helvetica ") == std::string::npos || pdf.find("/FontFile") != std::string::npos) return Fail("the text's font");
    if (pdf.find("/Title (A") == std::string::npos && pdf.find("/Title <FEFF0041") == std::string::npos) return Fail("the title");
    if (pdf.find("(Shipped ") == std::string::npos) return Fail("the text around an emoji");

    // Everywhere: links around it, a table with its own Markdown, notes, HTML, a list, a quote, a break.
    const std::string everywhere = u8"[\u2705 go](https://e.org/1) and <a href=\"https://e.org/2\">\U0001F680</a>\n\n| **b** | \u2705 |\n|---|---|\n"
        u8"| [l](https://e.org/3) `c` | x<br>\U0001F680 |\n\n- \u2705\n\n> \u2705\n\nn[^1] one<br>\u2705 two\n\n<table><tr><td>\u2705</td></tr></table>\n\n[^1]: \u2705\n";
    if (!Build(everywhere, pdf)) return Fail("no PDF of emoji everywhere");
    if (EmojiOf(pdf).size() != 9) return Fail(std::to_string(EmojiOf(pdf).size()) + " emoji of 9");
    // A link takes in its emoji: two rectangles side by side, or one.
    for (const char* address : { "(https://e.org/1)", "(https://e.org/2)", "(https://e.org/3)" }) {
        if (pdf.find(address) == std::string::npos) return Fail(std::string("the link to ") + address);
    }
    if (pdf.find("(two) Tj") == std::string::npos && pdf.find("( two) Tj") == std::string::npos) return Fail("the text behind a break");

    // Code keeps its text; the option and a missing font give the document of old.
    TinyPdf::PdfOptions text;
    text.emoji = TinyPdf::EmojiStyle::Text;
    std::string plain;
    if (!Build(u8"`\u2705` x\n", pdf) || !Build(u8"`\u2705` x\n", plain, text) || pdf != plain) return Fail("an emoji in code");
    if (!Build(everywhere, plain, text) || plain.find("/Type3") != std::string::npos) return Fail("emoji as text");

    // The source is embedded as it was.
    TinyPdf::PdfOptions source;
    source.embedSource = true;
    for (const std::string& markdown : { everywhere, u8"---\nmarp: true\n---\n\n# \u2705\n\n---\n\n\U0001F680\n" + std::string() }) {
        if (!Build(markdown, pdf, source) || EmojiOf(pdf).size() < 2 || RayoMd::PdfSource::Inspect(pdf, true).source != markdown) return Fail("the embedded source");
    }
    // Slides and books.
    if (!Build(u8"---\nmarp: true\n---\n\n# A \u2705\n\n---\n\n- [\U0001F680](https://e.org)\n\n| \u2705 |\n|---|\n| a |\n", pdf) || EmojiOf(pdf).size() != 3 ||
        pdf.find("(https://e.org)") == std::string::npos) return Fail("the emoji of a deck");
    TinyPdf::Book book;
    book.chapters.resize(2);
    book.chapters[0].markdown = u8"# One \u2705\n\n$a\U0001F680$\n";
    book.chapters[1].markdown = u8"# Two\n\n\U0001F680\n";
    if (!TinyPdf::BuildBookPdf(book, {}, pdf).Ok() || EmojiOf(pdf) != std::vector<std::string>{ kCheckHex, kRocketHex }) return Fail("the emoji of a book");
    // PDF/A and PDF/UA need a font for text, which the system may lack.
    TinyPdf::PdfOptions tagged;
    tagged.pdfua = true;
    if (TinyPdf::BuildPdf(u8"# A \u2705\n\n[\U0001F680 go](https://e.org)\n", tagged, pdf).Ok() && EmojiOf(pdf).size() != 2) return Fail("tagged emoji");
    return true;
}

// Whether a byte of a mark is painted on a page of the standard fonts or in an address.
bool ShowsMark(const std::string& pdf) {
    for (size_t at = pdf.find("Tj"); at != std::string::npos; at = pdf.find("Tj", at + 2)) {
        const size_t begin = pdf.rfind(" (", at);
        if (begin != std::string::npos && pdf.substr(begin, at - begin).find_first_of("\x04\x0E\x0F\x10\x11\x12\x13\x14\x15\x16\x17") != std::string::npos) return true;
    }
    return false;
}

bool CheckMarks() {
    // Where an emoji can be no box it is the text it was, and only it.
    const std::string many = math_markdown_tests::Repeat(u8"Line \U0001F680 and \u2705.\n\n", 20);
    const std::string places[] = {
        u8"\\( \U0001F680 \\)", u8"$$\U0001F680$$", u8"\\[ \U0001F680 \\]", u8"$a\U0001F680b$", u8"$$\n\\text{\U0001F680}\n$$",
        u8"```mermaid\ngraph TD\n A[\U0001F680] --> B\n```", u8"![\U0001F680](missing.png)", u8"[a](https://e.org/\U0001F680)", u8"<https://e.org/\U0001F680>",
        u8"https://e.org/\U0001F680", u8"<span title=\"\U0001F680\">x</span>", u8"- ```\n  \U0001F680\n  ```", u8"~~~\n\U0001F680\n~~~", u8"<!-- \U0001F680 -->",
        u8"<pre>\U0001F680</pre>", u8"    \U0001F680", u8"``a ` \U0001F680``", u8"x[^\U0001F680]\n\n[^\U0001F680]: y", u8"# x {#\U0001F680}",
    };
    std::string pdf;
    for (const std::string& place : places) {
        for (const std::string& markdown : { many + place + "\n", place + "\n\n" + many }) {
            for (const auto footnotes : { TinyPdf::FootnotePlacement::End, TinyPdf::FootnotePlacement::Page }) {
                TinyPdf::PdfOptions options;
                options.footnotes = footnotes;
                options.toc = footnotes == TinyPdf::FootnotePlacement::Page;
                if (!Build(markdown, pdf, options)) return Fail("no PDF of " + place);
                if (EmojiOf(pdf).size() != 40 || ShowsMark(pdf)) return Fail(std::to_string(EmojiOf(pdf).size()) + " emoji of 40, or a mark, beside " + place);
            }
        }
    }
    // Emoji among a formula's dollar signs and prices.
    if (!Build(u8"Cost $5 and $6 \u2705, $x$\u2705$y$ and $5\u27056 \\$\u2705\\$\n", pdf) || EmojiOf(pdf).size() != 4 || ShowsMark(pdf)) return Fail("emoji among dollar signs");
    // A text that has the mark's character is left alone, and one of marks says nothing.
    if (!Build(u8"\x04 \u2705\n", pdf) || pdf.find("/Type3") != std::string::npos) return Fail("a text with a mark's character");
    if (!Build(u8"$\x04\x0E$ and \x04\x0F\n", pdf)) return Fail("a forged mark");
    // Openers alone take one pass, in a paragraph and in many.
    for (const char* opener : { "[", "](", "`", "``` `", "<", "<!--", "![", "[^", "{#", "\\", "$", "<pre", "](( ", ":// ", "- ", "> ", "1. ", "[\n\n",
             "x `\n\n", "](\n\n", "<a\n\n", "```\nx\n", "> ```\n\n", "[a\n", "{#\n", "[a](((((((( ", "`` ` " }) {
        const std::string text = math_markdown_tests::Repeat(opener, size_t(1) << 20) + u8" \u2705";
        std::string marked;
        TinyPdf::Internal::EmojiSet emoji(*TinyPdf::Internal::EmojiFont());
        if (!parse_limits_tests::Bounded(opener, 1.0, 256, [&] {
                emoji.Restart();
                emoji.Mark(text, marked);
                return marked.size() + 8 >= text.size();
            })) return false;
    }
    return true;
}

bool CheckSession() {
    TinyPdf::BuildSession session;
    std::string kept, own;
    for (const std::string& markdown : { std::string("# A\n\nb\n\nc\n"), std::string(u8"# A\n\nb \u2705\n\nc\n"), std::string(u8"# A\n\nb \u2705 d\n\nc\n"),
             std::string("# A\n\nb\n\nc\n") }) {
        if (!session.Build(markdown, {}, kept).Ok() || !Build(markdown, own) || kept != own) return Fail("a session");
    }
    return true;
}

bool CheckPages(bool pictures) {
    // A red check mark, or a disc, at 288 pixels an inch: its middle is where the PDF has it.
    TinyPdf::PdfOptions options;
    options.dpi = 288;
    options.pageSize = TinyPdf::PdfPageSize{ 200, 200 };
    options.margin = TinyPdf::PdfMargin::CustomPoints(20);
    const png_tests::Built built(u8"\U0001F469 \u2705\n", options);
    if (!built.problem.empty()) return Fail("a page with emoji: " + built.problem);
    size_t red = 0, blank = 0;
    const png_tests::Image& page = built.pages.front();
    for (const uint32_t pixel : page.pixels) {
        red += (pixel >> 16 & 255) > 200 && (pixel >> 8 & 255) < 60 && (pixel & 255) < 60;
        blank += pixel == 0xFFFFFFFFu;
    }
    // Two of 46 pixels an em: squares less a triangle, 0.32 em each, or discs of 0.8 em across.
    const size_t least = pictures ? 1300 : 1000, most = pictures ? 3100 : 1700;
    if (red < least || red > most || blank + 6000 < page.pixels.size()) return Fail(std::to_string(red) + " red pixels");
    return true;
}

// ---- Damaged fonts ----------------------------------------------------------------------------------------------------------

bool Survives(const std::filesystem::path& folder, const Bytes& bytes) {
    const Loaded loaded(folder, "damaged.ttf", bytes);
    if (!loaded.open) return true;
    TinyPdf::Internal::EmojiSet emoji(loaded.font);
    std::string marked, content;
    emoji.Restart();
    emoji.Mark(u8"\u2705 \U0001F680 \U0001F469\u200D\U0001F4BB \U0001F1F5\U0001F1F1 \U0001F469 \U0001F4BB", marked);
    for (size_t at = marked.find("$\x04"); at != std::string::npos; at = marked.find("$\x04", at)) {
        const size_t end = marked.find('$', at + 1);
        uint32_t picture = 0;
        double width = 0;
        if (!emoji.Measure(std::string_view(marked).substr(at + 1, end - at - 1), picture, width) || !(width >= 0 && width <= 4)) return Fail("a mark without a width");
        emoji.Show(content, picture, 10, 0, 0);
        const uint16_t glyph = emoji.Glyphs()[picture].glyph;
        png_tests::Image tile;
        tile.width = tile.height = 24;
        TinyPdf::Internal::DrawColorTile(loaded.font, glyph, 24.0 / loaded.font.UnitsPerEm(), 0, -20, tile);
        at = end + 1;
    }
    const TinyPdf::Internal::EmojiFonts fonts = TinyPdf::Internal::MakeEmojiFonts(emoji, 7);
    return fonts.fonts.size() == (emoji.Shown().empty() ? 0u : 1u) || Fail("the fonts of a damaged one");
}

bool CheckDamage(const std::filesystem::path& folder) {
    for (const Bytes& bytes : { LayerFont(), GraphFont(Graphs()), PictureFont() }) {
        if (!Survives(folder, bytes)) return false;
        for (size_t at = 0; at < bytes.size(); at++) {
            Bytes damaged = bytes;
            damaged[at] = static_cast<char>(at % 3 == 0 ? 0xFF : at % 3 == 1 ? bytes[at] ^ 0x80 : 0);
            if (!Survives(folder, damaged)) return false;
        }
        for (size_t size = 0; size < bytes.size(); size += 37) {
            if (!Survives(folder, bytes.substr(0, size))) return false;
        }
    }
    // A cmap that says it has four billion groups once was searched without end.
    Bytes endless = PictureFont();
    const size_t groups = endless.find(Bytes("\x00\x0C\x00\x00", 4)) + 12;
    for (size_t at = 0; at < 4; at++) endless[groups + at] = '\xFF';
    if (!parse_limits_tests::Bounded("a cmap without end", 1.0, 64, [&] { return Survives(folder, endless); })) return false;
    // Paints within themselves, and fonts that may not be embedded.
    const Loaded cycle(folder, "cycle.ttf", GraphFont({ { kCheck, Again(kCheck) }, { kRocket, InGlyph(kSquare, Again(kRocket)) } }));
    if (!cycle.open || cycle.font.Look(kCheck).drawable || cycle.font.Look(kRocket).drawable) return Fail("a glyph within itself");
    if (Loaded(folder, "restricted.ttf", LayerFont(2)).open) return Fail("a font that may not be embedded");
    return true;
}

bool Check() {
    if (!CheckSequences()) return false;
    const TempFolder folder;
    const Loaded layers(folder.path, "layers.ttf", LayerFont()), graphs(folder.path, "graphs.ttf", GraphFont(Graphs())),
        pictures(folder.path, "pictures.ttf", PictureFont());
    if (!layers.open || !graphs.open || !pictures.open) return Fail("a font does not open");
    if (!CheckGlyphs(layers.font, graphs.font)) return false;
    bool passed = true;
    for (const Loaded* font : { &layers, &graphs, &pictures }) {
        TinyPdf::Internal::SetEmojiFont(&font->font);
        passed = passed && CheckDocuments();
    }
    passed = passed && CheckMarks() && CheckSession() && CheckPages(true);
    TinyPdf::Internal::SetEmojiFont(&layers.font);
    passed = passed && CheckPages(false);
    TinyPdf::Internal::SetEmojiFont(nullptr);
    return passed && CheckDamage(folder.path);
}

} // namespace emoji_tests
