// SPDX-License-Identifier: Apache-2.0

// Needs <algorithm>, <cmath>, <cstdio>, <filesystem>, <fstream>, <string>, <vector>, ../src/core/color_font.h, color_tile.h, tile_kernels.h, emoji.h,
// emoji_fonts.h, png_codec.h, flate.h, rayomd_pdf_source.h, libdeflate.h; shaping_tests::Pack and Layout,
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

// The options of a build that shows them.
struct Colored : TinyPdf::PdfOptions {
    Colored() { emoji = TinyPdf::EmojiStyle::Color; }
};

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
        for (const std::string around : { "", "a", u8"\u0105", u8"\u4E2D", "&", "&#x26;" }) {
            if (HasEmoji(around + text + around) != sequence.picture) return Fail("finding " + text + " beside " + around);
        }
    }
    if (!HasEmoji("a &#128640;") || !HasEmoji("&#x1F468;") || HasEmoji("&#65; &#; &# &amp; &#128640") || HasEmoji("&#9989;&#xFE0E;")) return Fail("finding references");
    // The pass over plain text stops at each of them, a keycap's digit too.
    for (const std::string before : { "", "a", "abc 12", "*", u8"\u0105", "x\n" }) {
        for (const char* const keycap : { u8"5\uFE0F\u20E3", u8"*\u20E3" }) {
            if (!HasEmoji(before + keycap)) return Fail("finding a keycap");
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

// The glyphs of the fonts: characters, then their ligatures, then shapes that layers are of.
enum Glyph : int { kJoiner = 1, kCheck, kL, kP, kWoman, kLaptop, kRocket, kCoder, kFlag, kSquare, kTriangle, kGlyphs };
constexpr int kEm = 1000, kWide = 1200;
struct Character {
    uint32_t code;
    int glyph;
};
constexpr Character kCharacters[] = { { '1', kCheck }, { 0x200D, kJoiner }, { 0x20E3, kRocket }, { 0x2139, kCheck }, { 0x2699, kCheck }, { 0x2705, kCheck },
    { 0x2764, kCheck }, { 0x1F1F1, kL }, { 0x1F1F5, kP }, { 0x1F389, kCheck }, { 0x1F469, kWoman }, { 0x1F4BB, kLaptop }, { 0x1F4E6, kCheck }, { 0x1F680, kRocket },
    { 0x1F6E0, kCheck } };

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

Bytes FontFile(std::vector<std::pair<std::string, Bytes>> tables, bool outlines, int rights = 0, const Bytes& shape = {}) {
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
    for (const Character& c : kCharacters) {
        Put32(cmap, c.code);
        Put32(cmap, c.code);
        Put32(cmap, static_cast<uint32_t>(c.glyph));
    }
    rightsTable[9] = static_cast<char>(rights);
    const Bytes ligatures = shaping_tests::Layout("DFLT", { { "ccmp", { 0 } } }, { shaping_tests::Lookup(4, 0, {
        shaping_tests::Pack({ 1, shaping_tests::Coverage({ kP, kWoman }), 2, shaping_tests::Pack({ 1, shaping_tests::Pack({ kFlag, 2, kL }) }),
            shaping_tests::Pack({ 1, shaping_tests::Pack({ kCoder, 3, kJoiner, kLaptop }) }) }) }) });
    tables.insert(tables.end(), { { "head", head }, { "maxp", maxp }, { "hhea", hhea }, { "hmtx", hmtx }, { "cmap", cmap }, { "OS/2", rightsTable },
        { "GSUB", ligatures } });
    if (outlines) {
        const Bytes square = !shape.empty() ? shape : Outline({ { 100, 0 }, { 100, 800 }, { 900, 800 }, { 900, 0 } }), triangle = Outline({ { 100, 0 }, { 500, 800 }, { 900, 0 } });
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

Bytes GraphFont(const std::vector<std::pair<int, Bytes>>& paints, const Bytes& square = {}) {
    Bytes list, bodies;
    Put32(list, static_cast<uint32_t>(paints.size()));
    for (const auto& [glyph, paint] : paints) {
        Put16(list, glyph);
        Put32(list, static_cast<uint32_t>(4 + paints.size() * 6 + bodies.size()));
        bodies += paint;
    }
    Bytes colr = Words({ 1, 0, 0, 0, 0, 0, 0, 0, 34, 0, 0, 0, 0, 0, 0, 0, 0 });
    return FontFile({ { "COLR", colr + list + bodies }, { "CPAL", Palette() } }, true, 0, square);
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

// A check mark of 7,650 times `leaf`: 30 layers that are the same 255, `shape` being the square.
Bytes HeavyFont(const Bytes& leaf, const Bytes& shape) {
    const auto layers = [](int count, long first) { return Bytes(1, '\x01') + Bytes(1, static_cast<char>(count)) + Words({ 0, first }); };
    Bytes list, colr = Words({ 1, 0, 0, 0, 0, 0, 0, 0, 34, 0, 34 + 16, 0, 0, 0, 0, 0, 0 });
    Put32(list, 30 + 255);
    for (int index = 0; index < 30 + 255; index++) Put32(list, 4 + 4 * 285 + (index < 30 ? 0 : 6));
    colr += Words({ 0, 1, kCheck, 0, 10 }) + layers(30, 0) + list + layers(255, 30) + leaf;
    return FontFile({ { "COLR", colr }, { "CPAL", Palette() } }, true, 0, shape);
}

// The PNG of a picture in the colours of a palette, its rows in two chunks.
std::string PalettePng(std::string_view indexes, size_t width, std::string_view palette, std::string_view transparency) {
    std::string rows, png;
    for (size_t at = 0; at < indexes.size(); at += width) {
        rows += '\0';
        rows += indexes.substr(at, width);
    }
    RayoMd::Flate::Scratch scratch;
    std::string packed(RayoMd::Flate::ZlibBound(rows.size()), '\0');
    packed.resize(RayoMd::Flate::ZlibCompress(rows, reinterpret_cast<uint8_t*>(&packed[0]), scratch));
    TinyPdf::Internal::StartPng(png, width, indexes.size() / width, '\x03');
    TinyPdf::Internal::AppendPngChunk(png, "PLTE", palette);
    TinyPdf::Internal::AppendPngChunk(png, "tRNS", transparency);
    TinyPdf::Internal::AppendPngChunk(png, "IDAT", std::string_view(packed).substr(0, 9));
    TinyPdf::Internal::AppendPngChunk(png, "IDAT", std::string_view(packed).substr(9));
    TinyPdf::Internal::AppendPngChunk(png, "IEND", {});
    return png;
}

// Pictures of 16 by 16 pixels, 14 an em: a disc of red with soft edges, in full colours or in a palette's.
std::string DiscPng(bool palette) {
    std::vector<uint32_t> pixels(256);
    for (int y = 0; y < 16; y++) {
        for (int x = 0; x < 16; x++) {
            const int distance = (2 * x - 15) * (2 * x - 15) + (2 * y - 15) * (2 * y - 15);
            const uint32_t alpha = distance < 170 ? 255 : distance < 230 ? 128 : 0;
            pixels[static_cast<size_t>(y * 16 + x)] = alpha << 24 | alpha << 16;
        }
    }
    if (palette) {
        std::string indexes;        // 0 clear, 1 red at half, 2 red
        for (const uint32_t pixel : pixels) indexes += static_cast<char>(pixel >> 24 == 255 ? 2 : pixel != 0 ? 1 : 0);
        return PalettePng(indexes, 16, std::string_view("\xFF\0\0\xFF\0\0\xFF\0\0", 9), std::string_view("\0\x80", 2));
    }
    std::string png;
    TinyPdf::Internal::PngRows rows;
    TinyPdf::Internal::EncodePng(pixels.data(), 16, 16, rows, png);
    return png;
}

Bytes PictureFont(bool palette = false) {
    const std::string png = DiscPng(palette);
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
        font = ColorFont::Open(path.u8string());
    }
    std::unique_ptr<const ColorFont> font;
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
uint32_t PixelOf(const ColorFont& font, int glyph, int x, int y, const TinyPdf::Internal::PaintColor& ink = { 0, 0, 0, 1 }) {
    png_tests::Image tile;
    tile.width = tile.height = 100;
    TinyPdf::Internal::TileRoom room;
    if (!TinyPdf::Internal::DrawColorTile(font, static_cast<uint16_t>(glyph), 0.1, 0, -100, room, tile, ink)) return 1;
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
        if (!Near(pixel, at.alpha, at.red, at.green, at.blue)) {
            char text[80];
            std::snprintf(text, sizeof(text), "glyph %d at %d, %d is %08X", at.glyph, at.x, at.y, static_cast<unsigned>(pixel));
            return Fail(text);
        }
    }
    return !layers.Look(kSquare).drawable || Fail("a glyph without colours");
}

// Paint of the text's colour, an entry no palette has: black on pages, and what a program asks for.
bool CheckInk(const std::filesystem::path& folder) {
    const Loaded loaded(folder, "ink.ttf", GraphFont({ { kCheck, InGlyph(kSquare, Solid(0xFFFF, 0.5)) },
        { kLaptop, InGlyph(kSquare, Linear(Stops({ { 0, Solid(0xFFFF) }, { 1, Solid(2) } }), { 100, 0, 900, 0, 100, 800 })) }, { kRocket, InGlyph(kSquare, Solid(1)) } }));
    if (loaded.font == nullptr) return Fail("a font with the text's colour");
    const ColorFont& font = *loaded.font;
    if (!font.Look(kCheck).inked || !font.Look(kLaptop).inked || font.Look(kRocket).inked) return Fail("which glyphs have the text's colour");
    if (!Near(PixelOf(font, kCheck, 505, 400), 128, 0, 0, 0)) return Fail("the text's colour is not black on a page");
    const TinyPdf::Internal::PaintColor red{ 1, 0, 0, 1 };
    return (Near(PixelOf(font, kCheck, 505, 400, red), 128, 128, 0, 0) && Near(PixelOf(font, kLaptop, 105, 400, red), 255, 254, 0, 1) &&
               Near(PixelOf(font, kRocket, 505, 400, red), 255, 0, 255, 0)) || Fail("a glyph in the text's colour");
}

// A shaper charges a glyph once: what is made of glyphs it has met is a picture, however long a program lives.
bool CheckShaped(const ColorFont& font) {
    TinyPdf::Internal::EmojiShaper shaper(font);
    std::vector<uint16_t> glyphs;
    const uint32_t work = font.Look(kRocket).work;
    if (work < 50) return Fail("the work of a glyph, " + std::to_string(work));    // so that this takes no second
    for (uint64_t charged = 0; charged < 20000000; charged += work) {
        if (!shaper.Shape(u8"\U0001F680", glyphs) || glyphs != std::vector<uint16_t>{ kRocket }) return Fail("a glyph met again and again");
    }
    return !shaper.Shape("\xE2\x9C\x93", glyphs) && glyphs.empty() ? true : Fail("a character the font lacks");
}

// ---- Rows -------------------------------------------------------------------------------------------------------------------

// The vector rows against the C++ ones they are to equal, byte for byte, at lengths up to 40.
bool CheckRows() {
    using namespace TinyPdf::Internal;
    std::mt19937 random(20);
    const auto between = [&](double from, double to) { return from + (to - from) * static_cast<double>(random()) / 4294967295.0; };
    const auto parts = [&](std::vector<float>& of, double from, double to) {
        for (float& value : of) value = random() % 5 == 0 ? static_cast<float>(random() % 2) : static_cast<float>(between(from, to));
    };
    GradientTable table;
    std::vector<float> colors(std::size(table.colors) * 4), cover(40), under(160), from(160);
    for (int round = 0; round < 20000; round++) {
        const size_t count = random() % 41;
        parts(colors, 0, 1);
        std::copy(colors.begin(), colors.end(), &table.colors[0][0]);
        parts(cover, 0, 1);
        parts(under, 0, 1);
        parts(from, -0.5, 1.5);
        // Circles in one another, side by side, around one place, of one size, and the picture turned and scaled.
        GradientCircles circles{ { between(-2, 2), round % 3 == 0 ? 0 : between(-2, 2), round % 3 == 0 ? 0 : between(-2, 2), between(-2, 2), between(-20, 20), between(-20, 20) },
            between(-20, 20), between(-20, 20), random() % 3 == 0 ? 0 : between(0, 20), round % 4 == 0 ? 0 : between(-20, 20), round % 4 == 0 ? 0 : between(-20, 20), round % 7 == 0 ? 0 : between(-20, 40) };
        if (round % 11 == 0) circles.dy = 0, circles.dx = circles.dr;       // touching ones: no square in t
        const int x = static_cast<int>(random() % 50), y = static_cast<int>(random() % 50);
        const double start = round % 13 == 0 ? std::numeric_limits<double>::quiet_NaN() : between(-2, 2), step = round % 5 == 0 ? 0 : between(-0.3, 0.3);
        struct Rows {
            std::vector<uint16_t> circles, line;
            std::vector<float> solid, steps, layer;
            std::vector<uint32_t> packed;
            bool operator==(const Rows& o) const {
                const auto same = [](const std::vector<float>& a, const std::vector<float>& b) { return std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0; };
                return circles == o.circles && line == o.line && same(solid, o.solid) && same(steps, o.steps) && same(layer, o.layer) && packed == o.packed;
            }
        };
        const auto draw = [&](const TileKernels& tile, const RayoMd::Raster::Kernels& kernels) {
            Rows rows{ std::vector<uint16_t>(41, 7), std::vector<uint16_t>(41, 7), under, under, under, std::vector<uint32_t>(41, 7) };
            tile.circles(circles, x, y, count, rows.circles.data());
            kernels.gradientRow(start, step, round % 2 == 0 ? 255 : kGradientSteps, count, rows.line.data());
            tile.solid(from.data(), cover.data(), rows.solid.data(), count);
            tile.steps(table, rows.circles.data(), cover.data(), rows.steps.data(), count);
            tile.layer(from.data(), cover.data(), rows.layer.data(), count);
            tile.pack(from.data(), rows.packed.data(), count);
            return rows;
        };
        const Rows expected = draw(ScalarTileKernels(), RayoMd::Raster::ScalarKernels());
        if (!(draw(ActiveTileKernels(), RayoMd::Raster::ActiveKernels()) == expected)) return Fail("a row in " + std::string(ActiveTileKernels().isa) + ", round " + std::to_string(round));
        if (!(draw(Sse2TileKernels(), RayoMd::Raster::Sse2Kernels()) == expected)) return Fail("a row in sse2, round " + std::to_string(round));
    }
    return true;
}

// The indexes of a picture in a palette's colours give the pixels and the opacity that its rows give, and there are none where it
// cannot be read: `png`, whole or damaged. `read` counts those that can be.
bool SameByIndexes(const std::string& png, size_t& read) {
    using namespace TinyPdf::Internal;
    PngParts parts;
    if (!ReadPngParts(png, parts) || !parts.Indexed()) return true;
    png_tests::Image image;
    std::string indexes, opacity;
    uint64_t budget = 1 << 20, other = budget;
    const bool pixels = DecodePng(png, image, budget);
    if (ReadPngIndexes(parts, indexes, other) != pixels || budget != other) return false;
    if (!pixels) return true;
    read++;
    PngOpacity(parts, indexes, opacity);
    if (opacity.size() != image.pixels.size()) return false;
    for (size_t at = 0; at < opacity.size(); at++) {
        if (static_cast<unsigned char>(opacity[at]) != image.pixels[at] >> 24) return false;
    }
    for (int shift = 0; shift < 4; shift++) {
        png_tests::Image again;
        if (!DecodePng(png, image, budget, shift) || !DecodePng(png, again, budget, shift, false, &indexes) || again.pixels != image.pixels || again.opaque != image.opaque) return false;
    }
    return true;
}

bool CheckIndexes() {
    using namespace TinyPdf::Internal;
    const std::string whole = DiscPng(true);
    size_t read = 0;
    for (size_t at = 0; at < whole.size() * 4; at++) {
        std::string png = whole;
        if (at != 0) png[at / 4] = static_cast<char>(png[at / 4] ^ (1 << (at % 4 * 2 + 1)));
        if (!SameByIndexes(png, read)) return Fail("the indexes of a strike with byte " + std::to_string(at / 4) + " damaged");
    }
    if (read < 50) return Fail("strikes that are read");
    // Pictures of all sizes, with runs of a colour, with and without a clear one, some with an index past the palette.
    std::mt19937 random(11);
    read = 0;
    for (int round = 0; round < 2000; round++) {
        const size_t width = 1 + random() % 40, height = 1 + random() % 8, colors = 2 + random() % 200;
        std::string indexes(width * height, '\0'), palette(colors * 3, '\0'), transparency(random() % (colors + 1), '\0');
        for (char& byte : palette) byte = static_cast<char>(random());
        for (char& byte : transparency) byte = static_cast<char>(random() % 4 == 0 ? round % 3 != 0 ? 0 : 1 : random() | 1);
        for (size_t at = 0; at < indexes.size();) {
            const char index = static_cast<char>(random() % colors);
            for (size_t run = 1 + random() % 50; run > 0 && at < indexes.size(); run--) indexes[at++] = index;
        }
        const bool past = round % 5 == 0;
        if (past) indexes[random() % indexes.size()] = static_cast<char>(colors);
        const size_t before = read;
        if (!SameByIndexes(PalettePng(indexes, width, palette, transparency), read) || (read == before) != past) return Fail("the indexes of picture " + std::to_string(round));
    }
    // The same disc either way, whole and reduced.
    for (int shift = 0; shift < 4; shift++) {
        png_tests::Image full, few;
        uint64_t budget = 1 << 20;
        if (!DecodePng(DiscPng(false), full, budget, shift) || !DecodePng(DiscPng(true), few, budget, shift) || full.pixels != few.pixels) return Fail("a strike in a palette");
    }
    return true;
}

// A picture reduced as it is read has the means of its squares, at every width the vector code ends in.
bool CheckReduced() {
    std::mt19937 random(7);
    for (int round = 0; round < 400; round++) {
        const size_t width = 1 + random() % 40, height = 1 + random() % 20;
        std::vector<uint32_t> pixels(width * height);
        for (uint32_t& pixel : pixels) pixel = random() | 0xFF000000u;
        std::string png;
        TinyPdf::Internal::PngRows rows;
        TinyPdf::Internal::EncodePng(pixels.data(), width, height, rows, png);
        for (int shift = 1; shift < 4; shift++) {
            png_tests::Image image;
            uint64_t budget = 1000;
            if (!TinyPdf::Internal::DecodePng(png, image, budget, shift)) return Fail("a picture to be reduced");
            const size_t side = size_t(1) << shift, columns = (width + side - 1) >> shift;
            for (size_t at = 0; at < image.pixels.size(); at++) {
                const size_t left = at % columns * side, top = at / columns * side;
                uint32_t sums[4] = {}, count = 0, mean = 0;
                for (size_t y = top; y < std::min(top + side, height); y++) {
                    for (size_t x = left; x < std::min(left + side, width); x++, count++) {
                        for (int channel = 0; channel < 4; channel++) sums[channel] += pixels[y * width + x] >> (8 * channel) & 255;
                    }
                }
                for (int channel = 0; channel < 4; channel++) mean |= (sums[channel] + count / 2) / count << (8 * channel);
                if (image.pixels[at] != mean) return Fail("a picture of " + std::to_string(width) + " pixels a row, reduced " + std::to_string(side) + " times");
            }
        }
    }
    return true;
}

// A tile is the same in room that others have used, larger and smaller ones: every layer is clear again.
bool CheckRoom(const ColorFont& font) {
    TinyPdf::Internal::TileRoom used;
    for (int round = 0; round < 60; round++) {
        const int glyph = kCheck + round % (kFlag - kCheck + 1), side = round % 20 < 2 ? 600 : 20 + round * 37 % 90;
        png_tests::Image tile, other;
        tile.width = other.width = side;
        tile.height = other.height = side + round % 7;
        TinyPdf::Internal::TileRoom fresh;
        const double scale = side / 1000.0;
        if (!font.Look(static_cast<uint16_t>(glyph)).drawable) continue;
        if (!TinyPdf::Internal::DrawColorTile(font, static_cast<uint16_t>(glyph), scale, 0, -side, used, tile) ||
            !TinyPdf::Internal::DrawColorTile(font, static_cast<uint16_t>(glyph), scale, 0, -side, fresh, other) || tile.pixels != other.pixels) {
            return Fail("a tile in used room, round " + std::to_string(round));
        }
        size_t most = used.area.capacity();
        for (const TinyPdf::Internal::TileRoom::Layer& layer : used.layers) most = std::max(most, layer.pixels.capacity());
        for (const TinyPdf::Internal::TileRoom::Mask& mask : used.masks) most = std::max(most, mask.cover.capacity());
        if (most > TinyPdf::Internal::TileRoom::kMaxKept) return Fail("the room kept of a large tile");
    }
    return true;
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

// The points of outlines in a PDF: as they are in the font, or with one decimal in a shape that is scaled.
bool CheckOutlines(const std::filesystem::path& folder) {
    std::mt19937 random(5);
    for (int round = 0; round < 300; round++) {
        const bool large = round % 2 == 0, scaled = round % 3 != 0;
        const int em = large ? 16384 : kEm, reach = large ? 16000 : round % 5 == 0 ? 12 : 1900;
        std::vector<std::pair<int, int>> points;
        for (int count = 3 + static_cast<int>(random() % 5); count > 0; count--) {
            points.emplace_back(static_cast<int>(random() % (2 * reach)) - reach, static_cast<int>(random() % (2 * reach)) - reach);
        }
        const auto scale = [&] { return scaled ? (static_cast<double>(random() % 63) * 2 + 1) / 64 * (random() % 2 == 0 ? 1 : -1) : 1.0; };
        const double across = scale(), up = scale();
        const Bytes shape = InGlyph(kSquare, Solid(0));
        Bytes bytes = GraphFont({ { kCheck, scaled ? Scaled(across, up, shape) : shape } }, Outline(points));
        const auto byte = [&](size_t at) { return static_cast<size_t>(static_cast<unsigned char>(bytes[at])); };
        const size_t entry = bytes.find("head") + 8, head = byte(entry + 2) << 8 | byte(entry + 3);
        bytes.replace(head + 18, 2, Words({ em }));
        const Loaded loaded(folder, "outline.ttf", bytes);
        if (loaded.font == nullptr) return Fail("a font with an outline");
        std::string expected = "1 0 0 rg ";
        for (size_t at = 0; at < points.size(); at++) {
            for (const double value : { points[at].first * across, points[at].second * up }) {
                char number[32];
                const long tenths = std::lround(value * 10);
                std::snprintf(number, sizeof(number), tenths % 10 == 0 ? "%.0f " : "%.1f ", static_cast<double>(tenths) / 10);
                expected += tenths == 0 ? "0 " : number;
            }
            expected += at == 0 ? "m " : "l ";
        }
        expected += "h f";
        TinyPdf::Internal::EmojiSet emoji(*loaded.font);
        std::string marked, content;
        emoji.Restart();
        emoji.Mark(u8"\u2705", marked);
        marked = TinyPdf::Internal::ShowMarks(marked);
        uint32_t picture = 0;
        double width = 0;
        const size_t mark = marked.find('\x04');
        if (mark == std::string::npos || !emoji.Measure(std::string_view(marked).substr(mark, marked.find('$', mark) - mark), picture, width)) {
            return Fail("an emoji with an outline, round " + std::to_string(round));
        }
        emoji.Show(content, picture, 10, 0, 0);
        std::string shown;
        for (const std::string& object : TinyPdf::Internal::MakeEmojiFonts(emoji, 7).objects) shown += Inflated(object, 0);
        if (shown.find(expected) == std::string::npos) return Fail("an outline is " + shown.substr(0, 300) + "\nand not " + expected);
    }
    return true;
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

bool Build(const std::string& markdown, std::string& pdf, const TinyPdf::PdfOptions& options = Colored()) { return TinyPdf::BuildPdf(markdown, options, pdf).Ok(); }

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

    // Character references are the emoji they stand for, in ASCII text too.
    if (!Build("A &#128640; b &#x1F469;&#x200D;&#x1F4BB; `&#128640;`\n", pdf) || EmojiOf(pdf) != std::vector<std::string>{ kRocketHex, kCoderHex }) return Fail("an emoji as a reference");

    // Code keeps its text; the option and a missing font give the document of old.
    const TinyPdf::PdfOptions text;
    std::string plain;
    if (!Build(u8"`\u2705` x\n", pdf) || !Build(u8"`\u2705` x\n", plain, text) || pdf != plain) return Fail("an emoji in code");
    if (!Build(everywhere, plain, text) || plain.find("/Type3") != std::string::npos) return Fail("emoji as text");

    // The source is embedded as it was.
    Colored source;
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
    if (!TinyPdf::BuildBookPdf(book, Colored(), pdf).Ok() || EmojiOf(pdf) != std::vector<std::string>{ kCheckHex, kRocketHex }) return Fail("the emoji of a book");
    // PDF/A and PDF/UA need a font for text, which the system may lack.
    Colored tagged;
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
        u8"$\U0001F680$",
        u8"\\( \U0001F680 \\)", u8"$$\U0001F680$$", u8"\\[ \U0001F680 \\]", u8"$a\U0001F680b$", u8"$$\n\\text{\U0001F680}\n$$",
        u8"```mermaid\ngraph TD\n A[\U0001F680] --> B\n```", u8"![\U0001F680](missing.png)", u8"[a](https://e.org/\U0001F680)", u8"<https://e.org/\U0001F680>",
        u8"https://e.org/\U0001F680", u8"<span title=\"\U0001F680\">x</span>", u8"- ```\n  \U0001F680\n  ```", u8"~~~\n\U0001F680\n~~~", u8"<!-- \U0001F680 -->",
        u8"<pre>\U0001F680</pre>", u8"    \U0001F680", u8"``a ` \U0001F680``", u8"x[^\U0001F680]\n\n[^\U0001F680]: y", u8"# x {#\U0001F680}",
    };
    std::string pdf;
    for (const std::string& place : places) {
        for (const std::string& markdown : { many + place + "\n", place + "\n\n" + many }) {
            for (const auto footnotes : { TinyPdf::FootnotePlacement::End, TinyPdf::FootnotePlacement::Page }) {
                Colored options;
                options.footnotes = footnotes;
                options.toc = footnotes == TinyPdf::FootnotePlacement::Page;
                if (!Build(markdown, pdf, options)) return Fail("no PDF of " + place);
                if (EmojiOf(pdf).size() != 40 || ShowsMark(pdf)) return Fail(std::to_string(EmojiOf(pdf).size()) + " emoji of 40, or a mark, beside " + place);
            }
        }
    }
    // Emoji among a formula's dollar signs and prices.
    if (!Build(u8"Cost $5 and $6 \u2705, $x$\u2705$y$ and $5\u27056 \\$\u2705\\$\n", pdf) || EmojiOf(pdf).size() != 4 || ShowsMark(pdf)) return Fail("emoji among dollar signs");
    // An output in pieces has those of the last build alone, not the images of one before it.
    for (const char* again : { u8"\\[ \U0001F680 \\]", u8"[^1]: \U0001F680" }) {
        const std::string pictured = std::string("![x](docs/assets/branding/rayomd.png)\n\n") + again + "\n";
        Colored with;
        with.sourcePath = std::string(RAYOMD_TEST_SOURCE_DIR) + "/README.md";
        std::string own, whole;
        RayoMd::File::Pieces output(own, true);
        if (!TinyPdf::BuildPdf(pictured, with, output).Ok() || output.pieces.empty()) return Fail("an output in pieces");
        output.ForEach([&whole](std::string_view part) { return whole.append(part), true; });
        if (!Build(pictured, pdf, with) || whole != pdf) return Fail("an output in pieces, built again");
    }
    // A text that has the mark's character is left alone, also as one of a book, and one of marks says nothing.
    TinyPdf::Book typed;
    typed.chapters.resize(2);
    typed.chapters[0].markdown = "$\x04\x0E$ x\n";
    typed.chapters[1].markdown = u8"\u2705\n";
    if (!TinyPdf::BuildBookPdf(typed, Colored(), pdf).Ok() || pdf.find("/Type3") != std::string::npos) return Fail("a mark typed in another file");
    for (const char* own : { u8"\x04 \u2705\n", u8"# A&#4;&#14;B \u2705\n", u8"# A&#x0004;&#xE;B \u2705\n" }) {
        if (!Build(own, pdf) || pdf.find("/Type3") != std::string::npos) return Fail("a text with a mark's character");
    }
    if (!Build(u8"$\x04\x0E$ and \x04\x0F\n", pdf)) return Fail("a forged mark");
    // An emoji between two dollar signs is a formula, not a mark in signs of its own.
    const TinyPdf::PdfOptions words;
    std::string plain;
    TinyPdf::PdfOptions slides = words;
    slides.slides = TinyPdf::SlideSyntax::On;
    for (const TinyPdf::PdfOptions& as : { words, slides }) {
        TinyPdf::PdfOptions color = as;
        color.emoji = TinyPdf::EmojiStyle::Color;
        if (!Build(u8"a\n\n$\U0001F680$\n\nb\n", pdf, color) || !Build(u8"a\n\n$\U0001F680$\n\nb\n", plain, as) || pdf != plain) return Fail("an emoji as a formula of its own");
    }
    if (!Build(u8"before $\u2705$ after\n", pdf) || !Build(u8"before $\u2705$ after\n", plain, words) || pdf != plain) return Fail("an emoji as a formula");
    // A text may end anywhere: no search goes past its end, and what was no emoji is as it was.
    const std::string whole = u8"---\na: b\n---\n\n# \u2705 [a](b \"c\") ![\u2705](d){#fig:x}\n\n> - ```{#lst:y caption=\"\u2705\"}\n>   e\n>   ```\n\n1. `\u2705` ``f` `` <b title=\"g\">"
        u8"\u2705</b> <!-- h --> <pre>i</pre>\n\n[^1] [j][k] https://l.org \\\u2705 &#128640; #m $n$ $$o$$ \u2705\n\n[k]: p\n[^1]: \u2705\n[^2]:";
    for (const TinyPdf::MarkdownDialect dialect : { TinyPdf::MarkdownDialect::GitHub, TinyPdf::MarkdownDialect::Obsidian }) {
        const TinyPdf::Internal::DialectScope scope(dialect, true);
        TinyPdf::Internal::EmojiSet emoji(*TinyPdf::Internal::EmojiFont());
        for (size_t size = 0; size <= whole.size(); size++) {
            // Of its own size, so that a read behind it is one out of bounds.
            const std::vector<char> cut(whole.begin(), whole.begin() + static_cast<std::ptrdiff_t>(size));
            std::string marked, text;
            emoji.Restart();
            emoji.Mark(std::string_view(cut.data(), cut.size()), marked);
            marked = TinyPdf::Internal::ShowMarks(marked);
            for (size_t at = 0; at < marked.size();) {
                const size_t end = TinyPdf::Internal::EmojiMarkEnd(marked, at);
                if (marked[at] != '$' || end == 0) {
                    text += marked[at++];
                    continue;
                }
                text += emoji.TextOf(std::string_view(marked).substr(at + 1, end - at - 2));
                at = end;
            }
            const bool named = size > whole.find("&#128640;") + 8;
            if (text.size() + (named ? 5u : 0u) != size) return Fail("a text cut after " + std::to_string(size) + " bytes");
        }
    }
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
    // So do sequences without end, for a search too, and brackets beside a link's name that has an emoji.
    const std::string joined = math_markdown_tests::Repeat(u8"\U0001F469\u200D", size_t(1) << 20);
    for (const std::string& text : { joined + u8"\U0001F469\uFE0E", joined + u8"\U0001F469", u8"[\U0001F680]: x\n\n" + std::string(size_t(1) << 20, '[') + "](x)\n",
             u8"[\U0001F680]: x\n\n" + math_markdown_tests::Repeat("[a](", size_t(1) << 20) }) {
        std::string marked;
        TinyPdf::Internal::EmojiSet emoji(*TinyPdf::Internal::EmojiFont());
        if (!parse_limits_tests::Bounded("emoji without end", 1.0, 256, [&] {
                emoji.Restart();
                emoji.Mark(text, marked);
                return TinyPdf::Internal::HasEmoji(text);
            })) return false;
    }
    return true;
}

// ---- Texts used twice -------------------------------------------------------------------------------------------------------

// What a PDF says besides its pages: its title, bookmarks, alternate texts, and where its links go.
std::vector<std::string> SaidBeside(const std::string& pdf) {
    std::map<int, int> pages;
    const size_t kids = pdf.find("/Kids [");
    for (const char* at = kids == std::string::npos ? "]" : pdf.c_str() + kids + 7; *at != ']';) {
        char* end = nullptr;
        const int id = static_cast<int>(std::strtol(at, &end, 10));
        if (end == at) break;
        const int page = static_cast<int>(pages.size());
        pages.emplace(id, page);
        at = end + 4;                   // " 0 R"
        while (*at == ' ') at++;
    }
    std::vector<std::string> said;
    for (const std::string key : { "/Title ", "/Alt ", "<dc:title>", "/Dest [", "/D [", "/URI (" }) {
        for (size_t at = pdf.find(key); at != std::string::npos; at = pdf.find(key, at + 1)) {
            const size_t value = at + key.size();
            if (key.back() == '[') {
                // Of a link or a bookmark, as its dictionary begins; the page, and the place on it.
                said.push_back(pdf.substr(pdf.rfind("<< /", at), 8) + key + std::to_string(pages[std::atoi(pdf.c_str() + value)]) +
                    pdf.substr(pdf.find(" /XYZ", value), pdf.find(']', value) - pdf.find(" /XYZ", value)));
                continue;
            }
            const char* const end = pdf[value] == '(' || key.back() == '(' ? ")" : key[0] == '<' ? "</dc:title>" : ">";
            said.push_back(pdf.substr(at, pdf.find(end, value) - at));
        }
    }
    // A link around text and an emoji has a rectangle for each.
    said.erase(std::unique(said.begin(), said.end()), said.end());
    // Tagged, a link is one element with its emoji, and an emoji never a formula.
    for (const std::string element : { "/S /Link", "/S /Formula", "/S /Figure" }) {
        size_t count = 0;
        for (size_t at = pdf.find(element); at != std::string::npos; at = pdf.find(element, at + 1)) count++;
        said.push_back(element + ' ' + std::to_string(count));
    }
    return said;
}

bool SameBeside(const char* name, const std::function<bool(const TinyPdf::PdfOptions&, std::string&)>& build, TinyPdf::PdfOptions options, size_t least) {
    std::string color, text;
    options.pageSize = TinyPdf::PdfPageSize{ 595, 1700 };       // so only breaks part it, not the width of an emoji
    options.emoji = TinyPdf::EmojiStyle::Text;
    if (!build(options, text)) return true;             // a system without a font that this needs
    options.emoji = TinyPdf::EmojiStyle::Color;
    if (!build(options, color) || color.find("/Type3") == std::string::npos) return Fail(std::string("no emoji in ") + name);
    const std::vector<std::string> is = SaidBeside(color), was = SaidBeside(text);
    if (was.size() < least) return Fail(std::string(name) + ": only " + std::to_string(was.size()) + " of " + std::to_string(least));
    // Without a font for all text the emoji of a bookmark have none either.
    if (text.find("/FontFile2") == std::string::npos && text.find("/FontFile3") == std::string::npos) return true;
    for (size_t index = 0; index < std::max(is.size(), was.size()); index++) {
        if (index < is.size() && index < was.size() && is[index] == was[index]) continue;
        return Fail(std::string(name) + ": " + (index < is.size() ? is[index] : "nothing") + " where text has " + (index < was.size() ? was[index] : "nothing"));
    }
    return color.find("/FontFile") != std::string::npos || !ShowsMark(color) || Fail(std::string("a mark in ") + name);
}

// Whatever uses a text a second time has the emoji that were typed, as a document has with its emoji as text.
bool CheckTexts() {
    // An anchor as GitHub makes it, as typed, and as a browser writes it.
    const std::string headings = u8"# \U0001F680 Launch `c` **d**\n\n[a](#-install) [b](#\uFE0F-config) [c](#%EF%B8%8F-build) [d](#1\uFE0F\u20E3-first) [e](#\u2139\uFE0F-info) "
        u8"[f](#%EF%B8%8F-thanks) [g](#-done) [h](#-done-1) [i](#-launch-c-d) [j](#x\U0001F389) [k](#here) [l](#1%EF%B8%8F%E2%83%A3-first) [Go \U0001F680 on](https://e.org/2)\n\n"
        u8"## \U0001F4E6 Install\n\n## \u2699\uFE0F Config\n\n## \U0001F6E0\uFE0F Build\n\n## 1\uFE0F\u20E3 First\n\n## \u2139\uFE0F Info\n\n<div style=\"page-break-after: always\"></div>\n\n"
        u8"## \u2764\uFE0F Thanks\n\n## \U0001F389 Done\n\n## \U0001F389 Done\n\n<a id=\"x\U0001F389\"></a>\n\n### $x^2$ \U0001F680 y\n\n# \U0001F389\n\n## All {#here}\n\n"
        u8"![\U0001F680 alt](missing.png) $a\\text{\U0001F389}$\n\n| \U0001F389 *h* |\n|---|\n| [x](#\uFE0F-config) |\n\nn[^1]\n\n[^1]: \U0001F389\n";
    Colored plain, toc, archive, tagged, second, numbered, notes, source, theme;
    for (bool* const option : { &toc.toc, &archive.pdfa, &tagged.pdfua, &tagged.toc, &second.pdfua, &second.pdfua2, &source.embedSource, &theme.theme.cover }) {
        *option = true;
    }
    numbered.numberHeadings = 1;
    notes.footnotes = TinyPdf::FootnotePlacement::Page;
    theme.theme.headerLeft = "{title}";
    const std::pair<const char*, const TinyPdf::PdfOptions*> all[] = { { "a page", &plain }, { "a page with contents", &toc }, { "PDF/A", &archive },
        { "PDF/UA", &tagged }, { "PDF/UA-2", &second }, { "numbered headings", &numbered }, { "notes at the foot", &notes }, { "a page with its source", &source },
        { "a theme", &theme } };
    for (const std::string& letters : { std::string(), std::string(u8"\n\u0141\u00F3d\u017A\n") }) {
        for (const auto& [name, options] : all) {
            if (!SameBeside(name, [&](const TinyPdf::PdfOptions& with, std::string& pdf) { return Build(headings + letters, pdf, with); }, *options, 24)) return false;
        }
    }
    const std::string slides = u8"# \U0001F680 One\n\n---\n\n## Two \u2764\uFE0F `c`\n\n[x](#1)\n\n---\n\n# \U0001F389\n";
    Colored deck;
    deck.slides = TinyPdf::SlideSyntax::On;
    for (const char* front : { "---\nmarp: true\n---\n\n", "---\nlayout: cover\n---\n\n<Toc/>\n\n" }) {
        if (!SameBeside(front, [&](const TinyPdf::PdfOptions& with, std::string& pdf) { return Build(front + slides, pdf, with); }, deck, 5)) return false;
    }
    TinyPdf::Book book;
    book.chapters.resize(2);
    book.chapters[0].path = "a.md";
    book.chapters[0].markdown = u8"# A \U0001F389\n\n[x](b.md#\uFE0F-config) [y](b.md#-install)\n";
    book.chapters[1].path = "b.md";
    book.chapters[1].markdown = u8"# B \U0001F680\n\n## \u2699\uFE0F Config\n\n## \U0001F4E6 Install\n\n[z](a.md#a-)\n";
    if (!SameBeside("a book", [&](const TinyPdf::PdfOptions& with, std::string& pdf) { return TinyPdf::BuildBookPdf(book, with, pdf).Ok(); }, toc, 8)) return false;
    Colored vault;
    vault.dialect = TinyPdf::MarkdownDialect::Obsidian;
    vault.hideTags = true;
    const std::string note = u8"# \U0001F389 Done\n\n[[#\U0001F389 Done]] text #\U0001F4E6private and #proj\U0001F680 end #\uFE0F\u20E3\n";
    if (!SameBeside("a vault's note", [&](const TinyPdf::PdfOptions& with, std::string& pdf) { return Build(note, pdf, with); }, vault, 3)) return false;
    std::string pdf;
    if (!Build(note, pdf, vault) || EmojiOf(pdf).size() != 2) return Fail("a hidden tag with an emoji");
    // Captions and references (crossref.h): the caption of a picture shows the emoji, its alternate text says it.
    const std::string named = u8"# \U0001F680 Words {#sec:w .unnumbered}\n\n![Photo \U0001F389 one](docs/assets/branding/rayomd.png){#fig:p}\n\n| \U0001F389 |\n|---|\n| a |\n\n"
        u8": Runs \U0001F680 {#tbl:t}\n\n$$x$$ {#eq:e}\n\n```{#lst:l .python caption=\"Code \U0001F389\"}\nx\n```\n\n\U0001F389 @eq:e \U0001F389 [@fig:p] @tbl:t @lst:l @sec:w \U0001F389@eq:e\U0001F389\n\n# B\n";
    for (TinyPdf::PdfOptions with : { plain, toc, archive, tagged, second }) {
        with.sourcePath = RAYOMD_TEST_SOURCE_DIR "/README.md";
        if (!SameBeside("captions", [&](const TinyPdf::PdfOptions& options, std::string& out) { return Build(named, out, options); }, with, 8)) return false;
        if (!Build(named, pdf, with)) continue;
        const size_t shown = EmojiOf(pdf).size(), expected = with.toc ? 11u : 10u;
        if (shown != expected) return Fail(std::to_string(shown) + " emoji of " + std::to_string(expected) + " in captions and references");
    }
    // Text has "[OK]" for a check mark: in a bookmark it is what was typed, and a link finds it by GitHub's anchor and by its text.
    // U+FE0F, which nobody sees, may be missing in a link.
    if (!Build(u8"# \u2705 Done\n\n[a](#-done) [[#\u2705 Done]] [b](#-config) - [c](#\uFE0F-config) - [d](#\u2705-done)\n\n# \u2699\uFE0F Config\n", pdf, vault) ||
        pdf.find("/Title <FEFF27050020") == std::string::npos) return Fail("a heading with a check mark");
    size_t links = 0;
    for (size_t at = pdf.find("/Subtype /Link"); at != std::string::npos; at = pdf.find("/Subtype /Link", at + 1)) links += pdf.substr(at, pdf.find(">>", at) - at).find("/Dest [") != std::string::npos;
    if (links != 5) return Fail(std::to_string(links) + " of 5 links to headings with emoji");
    // A title that the page shows once more, in the fonts for text; a slide's, as the picture it is.
    if (!Build(u8"# \U0001F680 Launch\n", pdf, theme) || pdf.find("(? Launch)") == std::string::npos) return Fail("a theme's title");
    if (!Build(u8"---\nlayout: cover\n---\n\n<Toc/>\n\n---\n\n# \U0001F680\n", pdf, deck) || EmojiOf(pdf).size() != 2) return Fail("the emoji of a deck's contents");
    return true;
}

// ---- As without marks -------------------------------------------------------------------------------------------------------

// The marks of the document that is being said, or null for one without.
TinyPdf::Internal::EmojiSet* said = nullptr;
std::string saidFormulas;       // that has formulas with marks in them, whose source the pages show: noted last, as a build does

// Text a page paints, or an address: marks in it are none (EmojiSet::NoteText).
std::string Painted(std::string_view text) {
    if (said != nullptr) said->NoteText(text, false);
    return TinyPdf::Internal::TypedText(text);
}

void Box(std::string_view mark) {
    uint32_t picture = 0;
    double width = 0;
    if (said != nullptr) said->Measure(mark, picture, width);
}

// Heading or cell text (Block::hasMath).
std::string Plain(std::string_view text) {
    std::string out;
    TinyPdf::Internal::ForEachMathTextSegment(text, [&](std::string_view part, bool math) {
        if (math && part.substr(0, 1) == std::string_view("\x04")) Box(part);
        else if (math) saidFormulas += part;
        else if (said != nullptr) said->NoteText(part, false);
        out += (math && part.substr(0, 1) != std::string_view("\x04") ? "$" : "") + TinyPdf::Internal::TypedText(part);
    });
    return out;
}

// What the parser makes of a text, with the emoji that were typed for their marks. How an emoji looks is left out: a box has no bold.
void SayRuns(std::string_view markdown, std::string& out) {
    using namespace TinyPdf::Internal;
    InlineRuns runs;
    ParseInlineRuns(markdown, runs);
    std::string look;
    for (const InlineRun& run : runs.runs) {
        const std::string_view shown = runs.Text(run);
        const std::string url = PercentDecoded(Painted(runs.Url(run)));
        if (run.lineBreak) out += "<br>";
        const bool mark = run.math == InlineMath::Inline && shown.substr(0, 1) == std::string_view("\x04");
        if (!HoldsText(run.math) && !mark) {
            saidFormulas += shown;
            out += (run.math == InlineMath::Display ? "$$" : run.math == InlineMath::Note ? "^" : "$") + TypedText(shown) + "$";
            continue;
        }
        if (mark) Box(shown);
        const std::string text = PercentDecoded(mark ? TypedText(shown) : Painted(shown));
        const std::string own = "{" + std::to_string(run.bold) + std::to_string(run.italic) + std::to_string(run.strike) + std::to_string(run.code) +
            std::to_string(run.decor) + std::to_string(static_cast<int>(mark ? InlineMath::None : run.math)) + " " + url + "}";
        for (size_t at = 0; at < text.size();) {
            const size_t end = EmojiEnd(text, at);
            if (end != at) {
                out += "(" + url + ")" + text.substr(at, end - at);
                at = end;
                continue;
            }
            if (own != look) out += look = own;
            out += text[at++];
        }
    }
}

void SayBlocks(const std::vector<TinyPdf::Internal::Block>& blocks, bool slides, std::string& out) {
    using namespace TinyPdf::Internal;
    const auto image = [&out](const ImageSource& source) { out += " ![" + Painted(source.alt) + "](" + Painted(source.src) + ")(" + Painted(source.link) + ")"; };
    for (const Block& block : blocks) {
        out += "\n#" + std::to_string(static_cast<int>(block.type)) + " " + std::to_string(block.level) + " " + std::to_string(block.number) + " " +
            std::to_string(block.task) + std::to_string(block.alert) + std::to_string(block.align) + " " + std::to_string(block.sourceLine) + " ";
        const bool plain = block.type == BlockType::Code || block.type == BlockType::MathBlock || block.type == BlockType::Anchor || block.type == BlockType::Image ||
            (block.type == BlockType::Heading && !slides);
        if (block.type == BlockType::Quote && block.alert != 0) {
            out += Plain(WithMarksIn(block.text, kMathTextOpen, kMathTextClose));      // a callout's title
        } else if (block.type == BlockType::MathBlock) {
            saidFormulas += block.text;
            out += TypedText(block.text);
        }
        else if (plain) out += block.hasMath ? Plain(block.text) : Painted(block.text);
        else SayRuns(block.text, out);
        if (block.image != nullptr) {
            image(*block.image);
            for (const ImageSource& more : block.image->row) image(more);
        }
        if (block.type == BlockType::Table) {
            for (const TableRows::Row row : block.rows) {
                for (const std::string_view cell : row) {
                    out += " | ";
                    if (block.hasMath && !block.rows.HoldsMarkdown()) out += Plain(cell);
                    else SayRuns(cell, out);
                }
                out += "\n";
            }
        }
        if (!block.children.empty()) {
            out += "[";
            SayBlocks(block.children, slides, out);
            out += "]";
        }
    }
}

enum class Syntax { GitHub, Obsidian, HiddenTags, Marp, Slidev, Vault, kCount };     // Vault: with embedded notes

// `embeds`: the notes it embeds, for Syntax::Vault. A deck takes in slides of files beside `folder`/main.md.
std::string SayDocument(const std::string& markdown, Syntax syntax, const TinyPdf::Internal::EmbedSet* embeds, const std::string& folder) {
    using namespace TinyPdf::Internal;
    const bool slides = syntax == Syntax::Marp || syntax == Syntax::Slidev;
    const bool obsidian = syntax == Syntax::Obsidian || syntax == Syntax::HiddenTags || syntax == Syntax::Vault;
    const std::unique_ptr<EmbedScope> notesIn(embeds != nullptr ? new EmbedScope(*embeds) : nullptr);
    const DialectScope dialect(obsidian ? TinyPdf::MarkdownDialect::Obsidian : TinyPdf::MarkdownDialect::GitHub, syntax == Syntax::HiddenTags);
    std::string out;
    Footnotes notes;
    std::vector<Block> blocks;
    if (!slides) {
        blocks = ParseMarkdown(markdown, &notes);
        CrossReference(blocks, notes, markdown, true, {});
    } else {
        TinyPdf::PdfOptions options;
        options.sourcePath = folder + "/main.md";
        options.slides = syntax == Syntax::Marp ? TinyPdf::SlideSyntax::Marp : TinyPdf::SlideSyntax::Slidev;
        Deck deck;
        if (!ReadDeck(markdown, options, deck)) return "cancelled";
        const SlideTextScope text;
        blocks = ParseMarkdown(deck.text, &notes);
        CrossReferenceSlides(blocks, notes, markdown, options);
        DivideDeck(deck, blocks, notes);
        for (const Slide& slide : deck.slides) {
            out += "\n---- " + std::to_string(slide.line) + " " + std::to_string(static_cast<int>(slide.layout)) + std::to_string(slide.align) + std::to_string(slide.side) + " " +
                Painted(slide.header) + "|" + Painted(slide.footer) + "|" + Painted(slide.notes) + "|" + Painted(slide.link);
            for (const DeckPicture& picture : slide.pictures) out += " " + Painted(*picture.src) + " " + std::to_string(picture.width);
            for (const SlideColumn& column : slide.columns) out += " " + std::to_string(static_cast<int>(column.slot)) + ":" + std::to_string(column.first) + "-" + std::to_string(column.last);
        }
    }
    SayBlocks(blocks, slides, out);
    out += "\nnotes";
    SayBlocks(notes.notes, slides, out);
    return out;
}

// Prices, formulas, comments, tags, links and emoji ("E") next to each other.
std::string RandomDocument(uint32_t& seed, Syntax syntax) {
    static constexpr const char* kPieces[] = { "E", "E", "E", "E", "EE", "(E)", "E3", "$5", "$5", "$20", "$", "$x$", "$xE$", "$$", "$$y$$", "$$ yE $$", "\\$", "\\( z \\)", "\\[", "\\]",
        "%%", "%%", "%%hidden E%%", "#tag", "#tagE", "#Etag", "[[Note E]]", "[[E Road|road]]", "[[#E h|E]]", "![[a.png|E]]", "==", "==hot E==", "**", "**bE**", "*", "_", "~~", "`", "`E`", "``",
        "a", "one", "two", "3", "50%", "<!-- class: lead -->", "<!-- say E -->", "<!--", "-->", "![bg right](b.png)", "![w:200 E](c.png)", "![E](d.png){#fig:x}", "@fig:x", "[l](u)", "[E l](u)",
        "[l][r]", "[^1]", "<b>", "</b>", "<a href=\"u\">E</a>", "<br>", "<span title=\"E\">", "- ", "> ", "# ", "## E ", "1. ", "- [ ] ", "| E $5 | b |\n|---|---|\n| $6 E | E |", "---",
        "```", "```{#lst:l caption=\"E\"}", "~~~", "\\", "&amp;", "&#128640;", "::right::", "<Toc/>", "https://e.org/", "[^1]: n E", "[r]: v", "> [!NOTE] E", "> [!tip] T $5 E\n> b E\n", "> [!note]- **E** E", "!", ".", ",", ":" };
    static constexpr const char* kGaps[] = { "", "", " ", " ", " ", "\n", "\n", "\n\n" };
    static constexpr const char* kEmoji[] = { u8"\U0001F680", u8"\U0001F389", u8"\U0001F469\u200D\U0001F4BB" };
    const auto next = [&seed](size_t below) {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        return static_cast<size_t>(seed) % below;
    };
    std::string text = syntax == Syntax::Marp ? "---\nmarp: true\n---\n\n" : syntax == Syntax::Slidev ? "---\nlayout: cover\n---\n\n" : "";
    for (size_t pieces = 3 + next(14); pieces > 0; pieces--) {
        // Another file, one of the forty that CheckRandom writes.
        const size_t file = syntax == Syntax::Vault || syntax == Syntax::Slidev ? next(200) : 200;
        if (file < 40) {
            text += syntax == Syntax::Vault ? "\n![[n" + std::to_string(file) + "]]\n" : "\n\n---\nsrc: ./n" + std::to_string(file) + ".md\n---\n\n";
            continue;
        }
        for (const char* c = kPieces[next(std::size(kPieces))]; *c != 0; c++) {
            if (*c == 'E') text += kEmoji[next(std::size(kEmoji))];
            else text += *c;
        }
        text += kGaps[next(std::size(kGaps))];
    }
    return text + "\n\nlast\n";
}

// The document as a build marks it, up to six times (BuildWithEmoji), against the same as typed; empty when they say the same.
std::string Difference(const std::string& markdown, Syntax syntax, const std::string& folder) {
    using TinyPdf::Internal::EmojiSet;
    using TinyPdf::Internal::EmbedSet;
    EmbedSet embeds;
    bool notes = false;
    if (syntax == Syntax::Vault) {
        TinyPdf::PdfOptions options;
        options.dialect = TinyPdf::MarkdownDialect::Obsidian;
        options.sourcePath = folder + "/main.md";
        notes = TinyPdf::Internal::ResolveEmbeds(markdown, options, embeds);
    }
    const std::string typed = SayDocument(markdown, syntax, notes ? &embeds : nullptr, folder);
    const TinyPdf::Internal::DialectScope dialect(syntax == Syntax::Obsidian || syntax == Syntax::HiddenTags || syntax == Syntax::Vault ? TinyPdf::MarkdownDialect::Obsidian : TinyPdf::MarkdownDialect::GitHub,
        syntax == Syntax::HiddenTags);
    EmojiSet emoji(*TinyPdf::Internal::EmojiFont());
    const TinyPdf::Internal::PicturesScope pictures(emoji);
    for (int round = 0; round < 6; round++) {
        std::string marked;
        emoji.Restart();
        EmbedSet own = embeds;
        if (notes) emoji.Mark(markdown, marked, own);
        else emoji.Mark(markdown, marked);
        said = &emoji;
        saidFormulas.clear();
        const std::string is = SayDocument(marked, syntax, notes ? &own : nullptr, folder);
        emoji.NoteText(saidFormulas, false);
        said = nullptr;
        const EmojiSet::Outcome outcome = emoji.Settle();
        if (outcome == EmojiSet::Outcome::Again) continue;
        if (outcome == EmojiSet::Outcome::Whole && is == typed) return {};
        return "in syntax " + std::to_string(static_cast<int>(syntax)) + ":\n" + markdown + "\nmarked: " + is + "\ntyped: " + typed;
    }
    return "without an end:\n" + markdown;
}

bool CheckRandom(const std::string& folder) {
    const auto write = [&folder](const std::string& name, const std::string& text) { std::ofstream(std::filesystem::u8path(folder) / name, std::ios::binary) << text; };
    // Whatever pairs dollar signs took those of marks: a comment was shown, and all behind it lost.
    const std::pair<Syntax, const char*> kFound[] = {
        { Syntax::Obsidian, u8"Price $5 %%\U0001F680 internal, margin 40 percent%% and the rest.\n\nNext.\n" }, { Syntax::Obsidian, u8"Top \U0001F6803 picks %%private (\U0001F680)%% tail\n" },
        { Syntax::Obsidian, u8"| $5 (\U0001F680) %%cost 3%% (\U0001F680) |\n|---|\n| a |\n" }, { Syntax::Obsidian, u8"Budget: $20 [[\U0001F680 Roadmap|roadmap]]\n" },
        { Syntax::Obsidian, u8"$5 ==\U0001F680 hot==\n" }, { Syntax::HiddenTags, u8"$5 #tag\U0001F680 (\U0001F680) #two\n" },
        { Syntax::Marp, u8"From $5 (\U0001F680) ![bg right](b.png) (\U0001F680)\n" }, { Syntax::Marp, u8"From $5 one\ntwo\n**\U0001F680** three\n" },
        { Syntax::Marp, u8"\U0001F680\U0001F680 one\ntwo\nthree \U0001F680\n" }, { Syntax::GitHub, u8"$\U0001F680 a\n\nb $$ c\n" },
        { Syntax::Obsidian, u8"> [!tip] Tip \U0001F680 `a`\n> b \U0001F389\n" }, { Syntax::GitHub, u8"$$ a \U0001F680\U0001F680 b\nc $$\n" }, { Syntax::GitHub, u8"\U0001F680 \\@fig:x {#fig:x} a\n" }, { Syntax::GitHub, u8"$$ ,\n\U0001F680\U0001F680 b\nc $$\n" }, { Syntax::Marp, u8"# \\\U0001F6803\n" },
    };
    for (const auto& [syntax, markdown] : kFound) {
        if (const std::string difference = Difference(markdown, syntax, folder); !difference.empty()) return Fail(difference);
    }
    // A note that a document embeds, one in that, a callout's title, a slide of another file: all in colour, and a page once.
    write("N.md", u8"---\na: \U0001F680\n---\nN \U0001F389[^1]\n\n![[O#Part]]\n\n[^1]: note \U0001F680\n");
    write("O.md", u8"# O \U0001F680\n\n## Part\n\n> [!tip] Tip \U0001F680 $x$\n> b \U0001F389\n");
    Colored vault;
    vault.dialect = TinyPdf::MarkdownDialect::Obsidian;
    vault.sourcePath = folder + "/main.md";
    const std::string main = u8"# M \U0001F680\n\n![[N]]\n\n> [!note] \U0001F389\n\nend[^1]\n\n[^1]: m \U0001F680\n";
    std::string shown;
    if (!Build(main, shown, vault) || EmojiOf(shown).size() != 7) return Fail(std::to_string(EmojiOf(shown).size()) + " emoji of 7 in embedded notes");
    if (!Build(main + u8"\n\u0142\n", shown, vault) || (shown.find("/FontFile") != std::string::npos && EmojiOf(shown).size() != 7)) {
        return Fail(std::to_string(EmojiOf(shown).size()) + " emoji of 7 in embedded notes in a TrueType font");
    }
    if (!Build("# M\n\n![[N]]\n", shown, vault) || EmojiOf(shown).size() != 4) return Fail(std::to_string(EmojiOf(shown).size()) + " emoji of 4 in embedded notes alone");
    vault.embedSource = true;
    if (!Build(main, shown, vault) || RayoMd::PdfSource::Inspect(shown, true).source != main) return Fail("the source beside embedded notes");
    vault.embedSource = false;
    TinyPdf::PdfOptions deck = vault;
    deck.dialect = TinyPdf::MarkdownDialect::GitHub;
    deck.slides = TinyPdf::SlideSyntax::Slidev;
    write("S.md", u8"# S \U0001F680\n\n---\n\nt \U0001F389\n");
    for (const char* first : { "# A\n", u8"# A \U0001F680\n" }) {
        const size_t least = first[3] == '\n' ? 2 : 3;
        if (!Build(std::string(first) + "\n---\nsrc: ./S.md\n---\n", shown, deck) || EmojiOf(shown).size() != least) return Fail(std::to_string(EmojiOf(shown).size()) + " emoji in slides of another file");
    }
    for (const std::string& markdown : { main, std::string("A \xE2\x86\x92 &#128640; \xE4\xB8\xAD\n"), std::string("A \xE4\xB8\xAD `&#128640;` &#128640;\n") }) {
        const png_tests::Built pages(markdown, vault);
        if (!pages.problem.empty() || pages.pages.size() != 1) return Fail("a page of emoji: " + pages.problem);
    }
    // Beside a dollar sign an emoji keeps its colour: neither makes "$$".
    for (const char* beside : { u8"$\U0001F680 a\nb $$\n", u8"a $$x$\U0001F680 b\n", u8"a $\U0001F680 b $$ c\n" }) {
        std::string pdf;
        if (!Build(beside, pdf) || EmojiOf(pdf).size() != 1) return Fail(std::string("no colour in ") + beside);
    }
    uint32_t seed = 20261224;
    for (int file = 0; file < 40; file++) write("n" + std::to_string(file) + ".md", RandomDocument(seed, Syntax::Vault));
    for (int document = 0; document < 30000; document++) {
        const Syntax syntax = static_cast<Syntax>(document % static_cast<int>(Syntax::kCount));
        if (const std::string difference = Difference(RandomDocument(seed, syntax), syntax, folder); !difference.empty()) return Fail(difference);
    }
    return true;
}

// Chinese text with emoji fills its lines as it does without: as many fit on a page.
bool CheckLines() {
    std::string with, without;
    for (int sentence = 0; sentence < 24; sentence++) {
        const std::string text = math_markdown_tests::Repeat(u8"\u4E2D", 3 * 23);
        with += text + u8"\U0001F680";
        without += text + u8"\u4E2D\u4E2D\u4E2D";       // as wide, and what does not fit at a line's end
    }
    Colored options;
    options.pageSize = TinyPdf::PdfPageSize{ 300, 120 };
    options.margin = TinyPdf::PdfMargin::CustomPoints(20);
    std::string color, plain;
    for (const char* line : { "", "# ", "- " }) {
        const TinyPdf::BuildResult lines = TinyPdf::BuildPdf(line + with + "\n", options, color), usual = TinyPdf::BuildPdf(line + without + "\n", options, plain);
        if (plain.find("/FontFile") == std::string::npos) return true;      // no font for it
        if (!lines.Ok() || EmojiOf(color).size() != 24 || lines.pages > usual.pages) {
            return Fail("Chinese text on " + std::to_string(lines.pages) + " pages in place of " + std::to_string(usual.pages));
        }
    }
    return true;
}

bool CheckSession() {
    TinyPdf::BuildSession session;
    std::string kept, own;
    for (const std::string& markdown : { std::string("# A\n\nb\n\nc\n"), std::string(u8"# A\n\nb \u2705\n\nc\n"), std::string(u8"# A\n\nb \u2705 d\n\nc\n"),
             std::string("# A\n\nb\n\nc\n") }) {
        if (!session.Build(markdown, Colored(), kept).Ok() || !Build(markdown, own) || kept != own) return Fail("a session");
    }
    return true;
}

bool CheckPages(bool pictures) {
    // A red check mark, or a disc, at 288 pixels an inch: its middle is where the PDF has it.
    Colored options;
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
    if (loaded.font == nullptr) return true;
    TinyPdf::Internal::EmojiSet emoji(*loaded.font);
    std::string marked, content;
    emoji.Restart();
    emoji.Mark(u8"\u2705 \U0001F680 \U0001F469\u200D\U0001F4BB \U0001F1F5\U0001F1F1 \U0001F469 \U0001F4BB", marked);
    marked = TinyPdf::Internal::ShowMarks(marked);
    for (size_t at = marked.find("$\x04"); at != std::string::npos; at = marked.find("$\x04", at)) {
        const size_t end = marked.find('$', at + 1);
        uint32_t picture = 0;
        double width = 0;
        if (!emoji.Measure(std::string_view(marked).substr(at + 1, end - at - 1), picture, width) || !(width >= 0 && width <= 4)) return Fail("a mark without a width");
        emoji.Show(content, picture, 10, 0, 0);
        const uint16_t glyph = emoji.Glyphs()[picture].glyph;
        png_tests::Image tile;
        tile.width = tile.height = 24;
        TinyPdf::Internal::TileRoom room;
        TinyPdf::Internal::DrawColorTile(*loaded.font, glyph, 24.0 / loaded.font->UnitsPerEm(), 0, -20, room, tile);
        at = end + 1;
    }
    const TinyPdf::Internal::EmojiFonts fonts = TinyPdf::Internal::MakeEmojiFonts(emoji, 7);
    return fonts.fonts.size() == (emoji.Shown().empty() ? 0u : 1u) || Fail("the fonts of a damaged one");
}

bool CheckDamage(const std::filesystem::path& folder) {
    for (const Bytes& bytes : { LayerFont(), GraphFont(Graphs()), PictureFont(), PictureFont(true) }) {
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
    // Reading a glyph is charged as it goes: outlines of many points, and gradients, which a PDF writes out, of many colours.
    std::vector<std::pair<int, int>> points;
    for (int index = 0; index < 60000; index++) points.emplace_back(index % 2 * 10, index % 3 * 10);
    const Bytes tiny = Outline({ { 0, 0 }, { 0, 10 }, { 10, 10 } });
    Bytes stops = Bytes(1, '\0') + Words({ 256 });
    for (int index = 0; index < 256; index++) stops += Words({ index * 64, 0, 16384 });
    for (const auto& [name, bytes] : { std::make_pair("points", HeavyFont(InGlyph(kSquare, Solid(0)), Outline(points))),
             std::make_pair("gradients", HeavyFont(InGlyph(kSquare, Linear(stops, { 0, 0, 10, 0, 0, 10 })), tiny)) }) {
        const Loaded heavy(folder, "heavy.ttf", bytes);
        if (heavy.font == nullptr || !parse_limits_tests::Bounded(name, 1.0, 64, [&, &font = *heavy.font] { return !font.Look(kCheck).drawable; })) return false;
    }
    const Loaded light(folder, "light.ttf", HeavyFont(InGlyph(kSquare, Solid(0)), tiny));
    if (light.font == nullptr || !light.font->Look(kCheck).drawable) return Fail("a glyph of many layers");
    // Paints within themselves, and fonts that may not be embedded.
    const Loaded cycle(folder, "cycle.ttf", GraphFont({ { kCheck, Again(kCheck) }, { kRocket, InGlyph(kSquare, Again(kRocket)) } }));
    if (cycle.font == nullptr || cycle.font->Look(kCheck).drawable || cycle.font->Look(kRocket).drawable) return Fail("a glyph within itself");
    if (Loaded(folder, "restricted.ttf", LayerFont(2)).font != nullptr) return Fail("a font that may not be embedded");
    return true;
}

bool Check() {
    if (!CheckSequences()) return false;
    const TempFolder folder;
    const Loaded layers(folder.path, "layers.ttf", LayerFont()), graphs(folder.path, "graphs.ttf", GraphFont(Graphs())),
        pictures(folder.path, "pictures.ttf", PictureFont()), palette(folder.path, "palette.ttf", PictureFont(true));
    if (layers.font == nullptr || graphs.font == nullptr || pictures.font == nullptr || palette.font == nullptr) return Fail("a font does not open");
    if (!CheckGlyphs(*layers.font, *graphs.font) || !CheckInk(folder.path) || !CheckRows() || !CheckIndexes() || !CheckReduced() || !CheckOutlines(folder.path) || !CheckRoom(*layers.font) || !CheckRoom(*graphs.font) ||
        !CheckShaped(*graphs.font)) return false;
    bool passed = true;
    for (const Loaded* font : { &layers, &graphs, &pictures, &palette }) {
        TinyPdf::Internal::SetEmojiFont(font->font.get());
        passed = passed && CheckDocuments();
    }
    passed = passed && CheckMarks() && CheckTexts() && CheckRandom(folder.path.u8string()) && CheckLines() && CheckSession() && CheckPages(true);
    TinyPdf::Internal::SetEmojiFont(layers.font.get());
    passed = passed && CheckPages(false);
    TinyPdf::Internal::SetEmojiFont(nullptr);
    return passed && CheckDamage(folder.path);
}

} // namespace emoji_tests
