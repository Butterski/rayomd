// SPDX-License-Identifier: Apache-2.0

// Needs <filesystem>, <fstream>, <mutex>, <string>, <vector>, epub_tests::TempFolder, parse_limits_tests::Bounded, ../src/core/flate.h,
// ../src/core/content_painter.h, ../src/core/page_png.h, ../src/core/png_codec.h, ../src/raster/canvas.h, ../src/raster/glyph_masks.h, ../src/raster/jpeg.h, ../src/raster/jpeg_kernels.h,
// ../src/common/crc32.h, Build's RAYOMD_TEST_SOURCE_DIR.
// PNG pages: the JPEG decoder and its kernels, the page's PNG writer against the pixels it was given, and the
// pages of documents, decks and books: their sizes, what stands on them, their order, cancellation.
// Included inside the anonymous namespace of tests/core_tests.cpp.

namespace png_tests {

using RayoMd::Raster::Image;
using RayoMd::Raster::RowSpan;

bool Fail(const std::string& what) {
    std::cerr << "PNG: " << what << std::endl;
    return false;
}

struct Random {
    uint64_t state = 0x9E3779B97F4A7C15ull;
    uint32_t operator()() {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        return static_cast<uint32_t>(state >> 32);
    }
    uint32_t operator()(uint32_t below) { return (*this)() % below; }
};

std::string ReadSeed(const std::string& name) {
    std::ifstream file(std::string(RAYOMD_TEST_SOURCE_DIR) + "/tests/fuzz/seeds/image/" + name, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

bool Decode(const std::string& png, Image& image) {
    uint64_t budget = uint64_t(1) << 28;
    return TinyPdf::Internal::DecodePng(png, image, budget);
}

// ---- JPEG -----------------------------------------------------------------------------------------
bool CheckJpegKernels() {
    Random random;
    for (int round = 0; round < 20000; round++) {
        int16_t block[64] = {};
        const uint32_t kind = random(4);
        for (int16_t& value : block) {
            if (kind == 0) value = static_cast<int16_t>(random());                                   // anything
            else if (kind == 1) value = static_cast<int16_t>(static_cast<int>(random(2049)) - 1024);   // as images have them
            else if (kind == 2 && random(8) == 0) value = static_cast<int16_t>(static_cast<int>(random(401)) - 200);
            else if (kind == 3) value = random(2) ? int16_t(32767) : int16_t(-32768);
        }
        uint8_t vector[8 * 11], reference[8 * 11];
        std::memset(vector, 7, sizeof vector);
        std::memset(reference, 7, sizeof reference);
        RayoMd::Raster::IdctBlock(block, vector, 11);
        RayoMd::Raster::IdctBlockReference(block, reference, 11);
        if (std::memcmp(vector, reference, sizeof vector) != 0) return Fail("the inverse DCT differs from its reference");
    }
    std::vector<uint8_t> planes[3];
    for (auto& plane : planes) {
        for (int k = 0; k < 400; k++) plane.push_back(random(3) == 0 ? (random(2) ? 0 : 255) : static_cast<uint8_t>(random()));
    }
    for (size_t n = 0; n < 60; n++) {
        for (size_t offset = 0; offset < 300; offset += 37) {
            const uint8_t* const rows[3] = { planes[0].data() + offset, planes[1].data() + offset, planes[2].data() + offset };
            std::vector<uint32_t> vector(n + 4, 9), reference(n + 4, 9);
            RayoMd::Raster::YccRow(rows, vector.data(), n);
            RayoMd::Raster::YccRowReference(rows, reference.data(), n);
            if (vector != reference) return Fail("the colour conversion differs from its reference");
        }
    }
    return true;
}

bool DecodeSeed(const std::string& jpeg, Image& image, int shift = 0) {
    return RayoMd::Raster::DecodeJpeg(reinterpret_cast<const uint8_t*>(jpeg.data()), jpeg.size(), image, shift);
}

// The CRC-32 of an image's R, G and B bytes.
uint32_t RgbCrc(const Image& image) {
    std::vector<uint8_t> bytes;
    for (const uint32_t pixel : image.pixels) {
        for (int shift = 16; shift >= 0; shift -= 8) bytes.push_back(static_cast<uint8_t>(pixel >> shift));
    }
    return RayoMd::Crc32(bytes.data(), bytes.size());
}

bool CheckJpeg() {
    if (!CheckJpegKernels()) return false;
    // Against libjpeg-turbo's pixels (Pillow 13, 2026-12-22) where no chroma is scaled up.
    Image gray, color444, progressive, restart;
    const std::string grayFile = ReadSeed("gray.jpg"), colorFile = ReadSeed("color444.jpg");
    if (!DecodeSeed(grayFile, gray) || gray.width != 24 || gray.height != 16 || !gray.opaque || RgbCrc(gray) != 0x07AC16DFu) {
        return Fail("gray.jpg decodes otherwise than with libjpeg-turbo");
    }
    if (!DecodeSeed(colorFile, color444) || RgbCrc(color444) != 0x6793E642u) return Fail("color444.jpg decodes otherwise than with libjpeg-turbo");
    // The same picture in progressive scans and with restart markers.
    if (!DecodeSeed(ReadSeed("progressive.jpg"), progressive) || !DecodeSeed(ReadSeed("restart.jpg"), restart) ||
        progressive.pixels != restart.pixels || progressive.pixels.size() != 24 * 16) {
        return Fail("a progressive JPEG and a sequential one with restarts of one picture differ");
    }
    // Reduced: every sample the mean of a square, so a grey picture's are those of its pixels.
    for (int shift = 1; shift <= 3; shift++) {
        Image reduced;
        const int side = 1 << shift;
        if (!DecodeSeed(grayFile, reduced, shift) || reduced.width != (24 + side - 1) / side || reduced.height != 16 / side) return Fail("a reduced JPEG's size");
        for (int y = 0; y < reduced.height; y++) {
            for (int x = 0; x < reduced.width; x++) {
                uint32_t sum = 0;
                for (int k = 0; k < side * side; k++) sum += gray.pixels[static_cast<size_t>((y * side + k / side) * 24 + x * side + k % side)] & 0xFF;
                if ((reduced.pixels[static_cast<size_t>(y * reduced.width + x)] & 0xFF) != (sum + static_cast<uint32_t>(side * side / 2)) >> (2 * shift)) {
                    return Fail("a reduced JPEG's pixels are not the means of its squares");
                }
            }
        }
    }
    // Chroma of a quarter of the width, and of half the height too, against libjpeg-turbo's pixels.
    Image quarter, eighth;
    if (!DecodeSeed(ReadSeed("color411.jpg"), quarter) || RgbCrc(quarter) != 0x39AC276Fu || !DecodeSeed(ReadSeed("color410.jpg"), eighth) || RgbCrc(eighth) != 0x9F11608Du) {
        return Fail("a JPEG of 4:1:1 or 4:1:0 decodes otherwise than with libjpeg-turbo");
    }
    // Cut short before its first scan, no picture and the image as it was; within a scan, the rows before the cut and the
    // whole size; without its end marker, all of it.
    for (const std::string& file : { grayFile, colorFile, ReadSeed("progressive.jpg"), ReadSeed("restart.jpg") }) {
        Image whole;
        if (!DecodeSeed(file, whole)) return Fail("a seed does not decode");
        const size_t scan = file.find("\xFF\xDA");
        for (size_t size = 0; size < file.size(); size++) {
            Image cut;
            cut.width = 7;
            const bool read = DecodeSeed(file.substr(0, size), cut);
            if (read ? size < scan || cut.width != 24 || cut.pixels.size() != whole.pixels.size() : cut.width != 7) return Fail("a JPEG cut short at " + std::to_string(size));
            if (size >= file.size() - 2 && (!read || cut.pixels != whole.pixels)) return Fail("a JPEG without its end marker");
        }
    }
    // Frames RayoMD does not decode, and a size the data cannot hold.
    for (const uint8_t marker : { 0xC3, 0xC5, 0xC9, 0xCA }) {
        std::string other = grayFile;
        other[other.find("\xFF\xC0") + 1] = static_cast<char>(marker);
        Image image;
        if (DecodeSeed(other, image)) return Fail("a frame of another kind decoded");
    }
    std::string huge = grayFile;
    const size_t frame = huge.find("\xFF\xC0");
    huge.replace(frame + 5, 4, "\x3F\xFF\x3F\xFF");
    Image image;
    if (DecodeSeed(huge, image)) return Fail("a JPEG of forged size decoded");
    return true;
}

// ---- the page's writer ---------------------------------------------------------------------------------
// A page of random rectangles, noise and repeated columns: what was drawn, and a PNG of it that decodes to it.
bool CheckPageWriter() {
    Random random;
    for (int round = 0; round < 400; round++) {
        const bool wide = round % 40 == 0;   // runs of zeros longer than DEFLATE's window
        const size_t width = wide ? 3000 + random(3000) : 1 + random(200), height = wide ? 40 : 1 + random(60);
        const bool grey = round % 3 == 0;
        const auto color = [&]() -> uint32_t {
            const uint32_t value = random();
            return 0xFF000000u | (grey ? (value & 0xFF) * 0x010101u : value & 0xFFFFFF);
        };
        const uint32_t background = random(3) == 0 ? color() : 0xFFFFFFFFu;
        RayoMd::Raster::PixelVector pixels(width * height, background);
        std::vector<RowSpan> drawn(height);
        for (uint32_t shape = random(12); shape > 0; shape--) {
            const size_t x0 = random(static_cast<uint32_t>(width)), y0 = random(static_cast<uint32_t>(height));
            const size_t x1 = std::min(width, x0 + 1 + random(random(2) ? 9 : static_cast<uint32_t>(width))), y1 = std::min(height, y0 + 1 + random(30));
            const uint32_t kind = random(4), fill = color();
            for (size_t y = y0; y < y1; y++) {
                drawn[y].Add(static_cast<int>(x0), static_cast<int>(x1));
                for (size_t x = x0; x < x1; x++) {
                    pixels[y * width + x] = kind == 0 ? color() : kind == 1 ? background : kind == 2 && (x & 4) ? background : fill;
                }
            }
        }
        std::string png;
        const int dpi = 36 + static_cast<int>(random(565));
        TinyPdf::Internal::EncodePagePng(pixels.data(), width, height, drawn.data(), background, dpi, png);
        Image image;
        if (!Decode(png, image) || image.width != static_cast<int>(width) || image.height != static_cast<int>(height)) return Fail("a page's PNG does not decode");
        if (image.pixels != pixels) return Fail("a page's PNG holds other pixels");
        bool colored = false;
        for (const uint32_t pixel : pixels) colored |= (pixel >> 16 & 0xFF) != (pixel & 0xFF) || (pixel >> 8 & 0xFF) != (pixel & 0xFF);
        if (png[25] != (colored ? 2 : 0)) return Fail("a page's PNG is grey where it has a colour, or the other way round");
        if (png.compare(37, 4, "pHYs") != 0) return Fail("a page's PNG does not state its resolution");
        const auto* const bytes = reinterpret_cast<const uint8_t*>(png.data()) + 41;
        const uint32_t perMetre = static_cast<uint32_t>(bytes[0]) << 24 | static_cast<uint32_t>(bytes[1]) << 16 | static_cast<uint32_t>(bytes[2]) << 8 | bytes[3];
        if (std::abs(static_cast<double>(perMetre) * 0.0254 - dpi) > 0.02 || bytes[8] != 1) return Fail("a page's resolution");
        std::string again;
        TinyPdf::Internal::EncodePagePng(pixels.data(), width, height, drawn.data(), background, dpi, again);
        if (again != png) return Fail("one page gave two PNGs");
        TinyPdf::Internal::PagePngEncoder encoder(width, height, !colored, dpi, again);
        for (size_t top = 0, count = 0; top < height; top += count) {
            count = std::min<size_t>(height - top, 1 + random(40));
            encoder.Encode(pixels.data() + top * width, count, drawn.data() + top);
        }
        encoder.Finish();
        if (again != png) return Fail("a page in bands gave another PNG");
    }
    // Noise fills a block's tokens many times over.
    RayoMd::Raster::PixelVector noise(700 * 500);
    for (uint32_t& pixel : noise) pixel = 0xFF000000u | (random() & 0xFFFFFF);
    std::vector<RowSpan> all(500);
    for (RowSpan& row : all) row.Add(0, 700);
    std::string png;
    TinyPdf::Internal::EncodePagePng(noise.data(), 700, 500, all.data(), 0xFFFFFFFFu, 144, png);
    Image image;
    if (!Decode(png, image) || image.pixels != noise || png.size() > noise.size() * 3 + noise.size() / 20) return Fail("a page of noise");
    // Rows that differ in a few bytes: pieces shorter than a step of the search, at every distance from a full block.
    for (size_t first = 1; first <= 12; first++) {
        const size_t width = 64, height = 16000;
        RayoMd::Raster::PixelVector pixels(width * height, 0xFFFFFFFFu);
        std::vector<RowSpan> drawn(height);
        for (size_t y = 0; y < height; y++) {
            const size_t count = y == 0 ? first : 6;
            drawn[y].Add(0, static_cast<int>(count));
            for (size_t x = 0; x < count; x++) pixels[y * width + x] = 0xFF000000u | (random() & 0xFF) * 0x010101u;
        }
        TinyPdf::Internal::EncodePagePng(pixels.data(), width, height, drawn.data(), 0xFFFFFFFFu, 144, png);
        if (!Decode(png, image) || image.pixels != pixels) return Fail("a page of rows that differ in a few pixels");
    }
    // The same stream wherever the thread's tables stand.
    std::string streams[2];
    for (int turn = 0; turn < 2; turn++) {
        RayoMd::Flate::Scratch scratch;
        if (turn == 1) {
            std::string before;
            RayoMd::Flate::SparseDeflater(scratch, before, 3).Finish();
            scratch.base = (1u << 31) - 200000;
        }
        RayoMd::Flate::SparseDeflater deflater(scratch, streams[turn], 3);
        for (int piece = 0; piece < 20; piece++) {
            std::memcpy(deflater.Room(60000), noise.data(), 60000);
            deflater.Take(60000);
        }
        deflater.Finish();
    }
    if (streams[0] != streams[1]) return Fail("a stream depends on what was written before it");
    // Nor what a page given up half-way, as a cancelled build's is, left in them.
    for (int round = 0; round < 6; round++) {
        const size_t width = 1200, height = 400;
        std::vector<RowSpan> whole(height);
        for (RowSpan& row : whole) row.Add(0, static_cast<int>(width));
        std::vector<uint32_t> pages[2];
        for (std::vector<uint32_t>& page : pages) {   // rare colours among two, so that places left behind look like matches
            for (size_t k = 0; k < width * height; k++) page.push_back(0xFF000000u | (random(4) != 0 ? random(2) * 0x090909u : random() & 0xFFFFFFu));
        }
        std::string first, again;
        TinyPdf::Internal::EncodePagePng(pages[0].data(), width, height, whole.data(), 0xFFFFFFFFu, 0, first);
        {
            std::string left;
            TinyPdf::Internal::PagePngEncoder encoder(width, height, false, 0, left);
            encoder.Encode(pages[1].data(), 250, whole.data());
        }
        TinyPdf::Internal::EncodePagePng(pages[0].data(), width, height, whole.data(), 0xFFFFFFFFu, 0, again);
        if (first != again) return Fail("a page depends on one given up before it");
    }
    return true;
}

// Images a PDF shows and pictures' decoders refuse, and letters that are no masks.
bool CheckPageImages() {
    const auto file = [](uint32_t width, uint32_t height, char color, const std::string& palette, const std::string& rows) {
        std::string png("\x89PNG\r\n\x1A\n", 8), header;
        TinyPdf::Internal::AppendBe32(header, width);
        TinyPdf::Internal::AppendBe32(header, height);
        header += '\x08';
        header += color;
        header.append(3, '\0');
        TinyPdf::Internal::AppendPngChunk(png, "IHDR", header);
        if (!palette.empty()) TinyPdf::Internal::AppendPngChunk(png, "PLTE", palette);
        std::string stream(RayoMd::Flate::ZlibBound(rows.size()), '\0');
        RayoMd::Flate::Scratch scratch;
        stream.resize(RayoMd::Flate::ZlibCompress(rows, reinterpret_cast<uint8_t*>(&stream[0]), scratch));
        TinyPdf::Internal::AppendPngChunk(png, "IDAT", stream);
        TinyPdf::Internal::AppendPngChunk(png, "IEND", std::string_view());
        return png;
    };
    uint64_t budget = uint64_t(1) << 32;
    Image image;
    const std::string tall = file(1, 18000, 0, {}, std::string(2 * 18000, '\0'));
    if (Decode(tall, image) || !TinyPdf::Internal::DecodePng(tall, image, budget, 1, true) || image.height != 9000) return Fail("an image taller than a picture may be");
    const std::string indexed = file(3, 1, 3, std::string("\x10\x20\x30\x40\x50\x60", 6), std::string("\0\0\x01\x09", 4));
    if (Decode(indexed, image) || !TinyPdf::Internal::DecodePng(indexed, image, budget, 0, true) || image.pixels != RayoMd::Raster::PixelVector{ 0xFF102030u, 0xFF405060u, 0xFF405060u }) {
        return Fail("an index past the palette");
    }
    RayoMd::Raster::GlyphKey key;
    key.size64 = 20 * 64;
    RayoMd::Raster::Path dash, dense;
    dash.MoveTo(0.0f, 0.2f);
    dash.LineTo(4.0f, 0.2f);
    dash.LineTo(4.0f, 0.3f);
    dash.LineTo(0.0f, 0.3f);
    dash.Close();
    if (!RayoMd::Raster::MakeGlyphMask(dash, key).asPath) return Fail("a letter four ems wide as a mask");
    dense.MoveTo(0.0f, 0.0f);
    for (int line = 0; line < 300000; line++) dense.LineTo(line % 2 ? 0.0f : 1.0f, static_cast<float>(line % 97) / 97.0f);
    dense.Close();
    if (RayoMd::Raster::MakeGlyphMask(dense, key).width != 0) return Fail("a letter of 300,000 lines");
    return true;
}

// ---- shapes --------------------------------------------------------------------------------------------
// The coverage of a sweep, row by row.
struct CoverageSink final : RayoMd::Raster::SpanSink {
    CoverageSink(int width, int height) : stride(width), alpha(static_cast<size_t>(width * height)) {}
    void Span(int y, int x0, int width, const uint8_t* row) override { std::copy_n(row, width, alpha.begin() + y * stride + x0); }
    int stride;
    std::vector<uint8_t> alpha;
};

// Boxes, which have a sweep of their own, against the same with a slanted line beside them, which has not.
bool CheckBoxes() {
    using namespace RayoMd::Raster;
    constexpr int kWidth = 340, kCompared = 300, kHeight = 90;
    Random random;
    Rasterizer raster;
    for (int round = 0; round < 400; round++) {
        Path boxes;
        for (uint32_t box = 1 + random(12); box > 0; box--) {
            const auto part = [&](uint32_t below) { return static_cast<float>(random(below * 64)) / 64.0f; };
            const float x = part(280) - 10.0f, y = part(100) - 5.0f, w = random(4) ? part(60) : 1.0f, h = random(4) ? part(60) : 0.5f;
            boxes.AddRect(random(3) ? x : 40.0f, random(3) ? y : 20.0f, std::min(w, 290.0f - x), random(2) ? h : -h);
        }
        Path beside = boxes;
        beside.MoveTo(310.0f, 0.0f);
        beside.LineTo(330.0f, 90.0f);
        beside.LineTo(310.0f, 90.0f);
        beside.Close();
        for (const FillRule rule : { FillRule::NonZero, FillRule::EvenOdd }) {
            CoverageSink apart(kWidth, kHeight), cells(kWidth, kHeight);
            raster.Reset({ 0, 0, kWidth, kHeight });
            raster.AddPath(boxes, Matrix());
            raster.Sweep(rule, apart);
            raster.Reset({ 0, 0, kWidth, kHeight });
            raster.AddPath(beside, Matrix());
            raster.Sweep(rule, cells);
            for (int y = 0; y < kHeight; y++) {
                if (!std::equal(&apart.alpha[static_cast<size_t>(y * kWidth)], &apart.alpha[static_cast<size_t>(y * kWidth + kCompared)], &cells.alpha[static_cast<size_t>(y * kWidth)])) {
                    return Fail("boxes " + std::to_string(round) + " swept apart, row " + std::to_string(y));
                }
            }
        }
    }
    return true;
}

// A letter's mask from its kept lines against the one from its outline.
bool CheckLetterLines() {
    using namespace RayoMd::Raster;
    Path ring;
    ring.MoveTo(0.05f, 0.35f);
    ring.CubicTo(0.05f, 0.9f, 0.7f, 0.9f, 0.7f, 0.35f);
    ring.QuadTo(0.4f, -0.45f, 0.05f, 0.35f);
    ring.Close();
    ring.MoveTo(0.2f, 0.35f);
    ring.QuadTo(0.4f, 0.0f, 0.55f, 0.35f);
    ring.LineTo(0.3f, 0.6f);
    GlyphLines lines;
    GlyphKey key;
    for (uint32_t round = 0; round < 700; round++) {   // more than are kept
        key.glyph = static_cast<uint16_t>(round);
        key.size64 = 300 + round * 9;
        key.slant = static_cast<uint8_t>(round % 3 * 10);
        for (key.phase = 0; key.phase < 4; key.phase++) {
            const GlyphLines::Shape* shape = lines.Find(key);
            if ((shape != nullptr) != (key.phase != 0)) return Fail("a letter's lines are not kept");
            if (shape == nullptr) shape = lines.Add(key, ring);
            if (shape == nullptr) return Fail("a letter without lines");
            const GlyphMask kept = lines.Mask(*shape, key), made = MakeGlyphMask(ring, key);
            if (kept.alpha != made.alpha || kept.left != made.left || kept.top != made.top || kept.width != made.width || kept.height != made.height) {
                return Fail("letter " + std::to_string(round) + " from its lines");
            }
        }
    }
    return true;
}

// Boxes on whole pixels: cells whose shared border is written a hundredth of a point apart, a rule, and bars that
// overlap a little.
bool CheckSnappedBoxes() {
    using namespace RayoMd::Raster;
    struct Host final : TinyPdf::Internal::ContentHost {
        int Font(std::string_view) override { return -1; }
        void ShowText(TinyPdf::Internal::ContentPainter&, const std::string&) override {}
        void Draw(TinyPdf::Internal::ContentPainter&, std::string_view) override {}
    } host;
    constexpr int kSide = 200;
    for (int place = 0; place < 60; place++) {
        const auto number = [](int hundredths) { return std::to_string(hundredths / 100) + (hundredths % 100 < 10 ? ".0" : ".") + std::to_string(hundredths % 100); };
        const int y = 2000 + place * 3, x = 1000 + place * 7;
        const std::string content = "0.45 w " + number(x) + " " + number(y) + " 30 20 re S " + number(x + 3001) + " " + number(y + 1) + " 30 19.99 re S " +
            number(x) + " " + number(y + 2999) + " m " + number(x + 6000) + " " + number(y + 2999) + " l S " +
            number(x) + " " + number(y + 4000) + " 3 9.31 re f " + number(x) + " " + number(y + 4929) + " 3 9.31 re f";
        std::vector<uint32_t> pixels(static_cast<size_t>(kSide * kSide), 0xFFFFFFFFu);
        Canvas canvas(Surface{ pixels.data(), kSide, kSide, kSide });
        WorkBudget budget;
        TinyPdf::Internal::ContentPainter painter(host, canvas, budget, Matrix{ 2, 0, 0, 2, 0, 0 });
        painter.SnapBoxes();
        if (!painter.Run(content)) return Fail("boxes not drawn");
        const auto dark = [&](int column, int row, int right, int down) {   // from there on, or -1 for a shade between
            int count = 0;
            for (; column < kSide && row < kSide; column += right, row += down) {
                const uint32_t pixel = pixels[static_cast<size_t>(row * kSide + column)];
                if (pixel != 0xFFFFFFFFu && pixel != 0xFF000000u) return -1;
                count += pixel == 0xFF000000u;
            }
            return count;
        };
        const int middle = (y + 1000) / 50, left = x / 50;
        if (dark(0, middle, 1, 0) != 3) return Fail("the borders of two cells at " + number(x));
        if (dark(left + 30, 0, 0, 1) != 3 || dark(left + 90, 0, 0, 1) != 3) return Fail("the borders and the rule at " + number(y));
        const int bar = dark(left + 3, middle + 50, 0, 1);
        if (bar != 37 && bar != 38) return Fail("two bars with a seam at " + number(y));
    }
    return true;
}

// ---- builds --------------------------------------------------------------------------------------------
// The pages of a build, each once, the first after all others.
class Pages final : public TinyPdf::PngPages {
public:
    bool Page(size_t index, size_t pages, const std::string& png) override {
        std::lock_guard<std::mutex> lock(mutex);
        if (files.empty()) files.resize(pages);
        if (files.size() != pages || index >= pages || !files[index].empty() || (index == 0 && given + 1 != pages)) wrong = true;
        else files[index] = png;
        given++;
        return given != stopAt;
    }

    std::mutex mutex;
    std::vector<std::string> files;
    size_t given = 0;
    size_t stopAt = 0;
    bool wrong = false;
};

struct Built {
    TinyPdf::BuildResult result;
    std::vector<std::string> files;
    std::vector<Image> pages;
    std::string problem;

    explicit Built(const std::string& markdown, const TinyPdf::PdfOptions& options = TinyPdf::PdfOptions()) {
        Pages collected;
        result = TinyPdf::BuildPng(markdown, options, collected);
        Take(collected);
    }
    Built(const TinyPdf::Book& book, const TinyPdf::PdfOptions& options) {
        Pages collected;
        result = TinyPdf::BuildBookPng(book, options, collected);
        Take(collected);
    }
    void Take(Pages& collected) {
        files = std::move(collected.files);
        if (!result.Ok()) problem = "error " + std::to_string(static_cast<int>(result.error));
        else if (collected.wrong || files.size() != result.pages) problem = "pages given twice, out of order or not at all";
        for (const std::string& file : files) {
            pages.emplace_back();
            if (problem.empty() && !Decode(file, pages.back())) problem = "a page that does not decode";
        }
    }
};

// The share of the pixels of a part of a page (x, y, width and height as shares of the page) that differ from `background`.
double Ink(const Image& page, double x, double y, double width, double height, uint32_t background = 0xFFFFFFFFu) {
    const int x0 = static_cast<int>(x * page.width), x1 = static_cast<int>((x + width) * page.width);
    const int y0 = static_cast<int>(y * page.height), y1 = static_cast<int>((y + height) * page.height);
    size_t ink = 0;
    for (int row = y0; row < y1; row++) {
        for (int column = x0; column < x1; column++) ink += page.pixels[static_cast<size_t>(row) * static_cast<size_t>(page.width) + static_cast<size_t>(column)] != background;
    }
    return static_cast<double>(ink) / std::max(1, (x1 - x0) * (y1 - y0));
}

bool AllGrey(const Image& page) {
    return std::all_of(page.pixels.begin(), page.pixels.end(), [](uint32_t pixel) { return (pixel >> 16 & 0xFF) == (pixel & 0xFF) && (pixel >> 8 & 0xFF) == (pixel & 0xFF); });
}

TinyPdf::PdfOptions Options() {
    TinyPdf::PdfOptions options;
    options.sourcePath = std::string(RAYOMD_TEST_SOURCE_DIR) + "/docs/test.md";
    return options;
}

bool CheckDocuments() {
    TinyPdf::PdfOptions options = Options();
    // Plain text has no colour; a link does. A4 at 144 and at 72 pixels an inch.
    const Built plain("# Title\n\nSome text in the standard fonts, `code` aside.\n", options);
    if (!plain.problem.empty()) return Fail("a document: " + plain.problem);
    if (plain.pages.size() != 1 || plain.pages[0].width != 1190 || plain.pages[0].height != 1684) return Fail("an A4 page at 144 pixels an inch");
    if (Ink(plain.pages[0], 0.05, 0.03, 0.9, 0.1) < 0.005 || Ink(plain.pages[0], 0.0, 0.5, 1.0, 0.5) != 0.0) return Fail("a document's text is not at its top");
    options.dpi = 72;
    const Built link("# Title\n\n[a link](https://example.com)\n", options);
    if (!link.problem.empty() || link.pages[0].width != 595 || link.pages[0].height != 842 || AllGrey(link.pages[0])) return Fail("a page of 72 pixels an inch with a link");
    options.dpi = 144;
    const Built bare("Text\n", options);
    if (bare.files.empty() || bare.files[0][25] != 3 || !AllGrey(bare.pages[0])) return Fail("a page of text is not in a palette of greys");
    // The same bytes again, in this process, from kept masks.
    if (Built("Text\n", options).files != bare.files) return Fail("one document gave two pages");

    // Page numbers: Helvetica's in a document of the standard fonts and in one of a TrueType font.
    options.pageNumbers = true;
    for (const char* text : { "Text\n\n<!-- pagebreak -->\n\nmore\n", "\xCE\xA9mega \xE2\x86\x92\n\nmore\n" }) {
        const Built numbered(text, options);
        if (!numbered.problem.empty()) return Fail("page numbers: " + numbered.problem);
        for (const Image& page : numbered.pages) {
            if (Ink(page, 0.45, 0.95, 0.1, 0.05) < 0.002) return Fail(std::string("no page number at the foot of a page of ") + text);
        }
    }
    options.pageNumbers = false;

    // Text that names an image as the operators do shows none: its page is what it is beside no picture.
    const std::string named = "\n\n<!-- pagebreak -->\n\n(say \\\\ \"q /Im1 Do Q\") /Im1 Do and `/Im1 `)\n";
    const Built beside("```mermaid\ngraph TD; A-->B\n```" + named, options), alone("Text" + named, options);
    if (!beside.problem.empty() || beside.files.size() != 2 || alone.files.size() != 2 || beside.files[1] != alone.files[1]) return Fail("a text that names an image");

    // Everything at once, in both fonts: formulas, a diagram, a table, code, an SVG and a JPEG, page notes, a TOC.
    for (const char* first : { "# Everything\n\n", "# Everything \xCE\xA9\n\n" }) {
        TinyPdf::PdfOptions all = Options();
        all.toc = true;
        all.sourcePath = std::string(RAYOMD_TEST_SOURCE_DIR) + "/tests/fuzz/seeds/image/a.md";
        all.allowUnsafeLocalImages = true;
        const Built pages(std::string(first) + "*slanted* **bold** ***both*** ~~gone~~ $\\frac{\\pi^2}{6}$ text[^1]\n\n$$\\mathbb{R} \\nearrow \\widehat{x}$$\n\n"
            "```mermaid\ngraph TD; A-->B\n```\n\n```cpp\nint x = 1; // y\n```\n\n| a | b |\n|---|---|\n| 1 | $x$ |\n\n- [x] done\n  - \xE2\x80\xA2\n\n![j](color.jpg)\n\n"
            "![s](../svg/basic.svg)\n\n![broken](gray.jpg.missing)\n\n> [!NOTE]\n> a note\n\n## Two\n\n[^1]: Note.\n", all);
        if (!pages.problem.empty()) return Fail("a document of everything: " + pages.problem);
        if (pages.result.failedImages != 1) return Fail("a document of everything: " + std::to_string(pages.result.failedImages) + " failed images");
        if (Built(std::string(first) + "x\n", all).result.failedImages != 0) return Fail("failed images of an earlier build");
    }

    // A long page is as high as its content; a cover is a page of its own; page sizes and black text.
    options.pageSize = TinyPdf::PdfPageSize{ 300, 0, true };
    const Built low("Text\n", options), high("Text\n\n" + std::string(4000, 'x') + "\n", options);
    if (!low.problem.empty() || !high.problem.empty() || low.pages.size() != 1 || high.pages.size() != 1 || low.pages[0].width != 600 ||
        low.pages[0].height >= high.pages[0].height || Ink(high.pages[0], 0.0, 0.9, 1.0, 0.05) < 0.001) {
        return Fail("long pages");
    }
    options.pageSize = TinyPdf::PdfPageSize();
    options.theme.cover = true;
    options.theme.footerCenter = "{page} / {pages}";
    const Built covered("---\ntitle: The cover\n---\n\nText\n", options);
    if (!covered.problem.empty() || covered.pages.size() != 2 || Ink(covered.pages[0], 0.1, 0.2, 0.8, 0.5) < 0.001 || Ink(covered.pages[1], 0.4, 0.94, 0.2, 0.06) < 0.002) {
        return Fail("a cover page and a footer: " + covered.problem);
    }
    options.theme = TinyPdf::PdfTheme();
    options.blackText = true;
    const Built black("[a link](https://example.com) and `code`\n", options);
    if (!black.problem.empty() || !AllGrey(black.pages[0])) return Fail("black text is not grey");
    return true;
}

// Pages in parallel: each page's own scale of one picture decoded once, the same files in every run.
bool CheckShared() {
    TinyPdf::PdfOptions options = Options();
    std::string markdown;
    for (int page = 0; page < 8; page++) {
        markdown += "<img src=\"assets/branding/rayomd.png\" width=\"" + std::to_string(page % 2 ? 30 : 600) + "\">\n\nPage " + std::to_string(page) +
            "\n\n<div style=\"page-break-after: always\"></div>\n\n";
    }
    const Built first(markdown, options);
    if (!first.problem.empty() || first.pages.size() < 8 || first.result.failedImages != 0) return Fail("pages that share a picture: " + first.problem);
    for (int run = 0; run < 9; run++) {
        if (Built(markdown, options).files != first.files) return Fail("pages that share a picture differ from run to run");
    }
    // A picture whose data is damaged is left out and counted once, however often it stands there.
    std::string damaged = ReadSeed("color.jpg");
    damaged.resize(damaged.size() / 2);
    const std::filesystem::path folder = epub_tests::TempFolder();
    RayoMd::File::WriteAll(RayoMd::File::PathFromUtf8((folder / "rayomd-damaged.jpg").string()), damaged);
    options.sourcePath = (folder / "a.md").string();
    const Built broken("before\n\n![d](rayomd-damaged.jpg)\n\n![d](rayomd-damaged.jpg)\n\nafter\n", options);
    std::filesystem::remove_all(folder);
    if (!broken.problem.empty() || broken.result.failedImages != 1) return Fail("a damaged JPEG: " + std::to_string(broken.result.failedImages) + " failed images " + broken.problem);
    return true;
}

bool CheckDecksAndBooks() {
    TinyPdf::PdfOptions options = Options();
    const Built deck("---\nmarp: true\n---\n\n# One\n\n---\n<!-- _backgroundColor: #102030 -->\n<!-- _color: white -->\n\n# Two\n\n---\n\n![bg left:50%](assets/branding/rayomd.png)\n\n# Three\n", options);
    if (!deck.problem.empty() || deck.pages.size() != 3) return Fail("a deck: " + deck.problem);
    for (const Image& page : deck.pages) {
        if (page.width != 1920 || page.height != 1080) return Fail("a slide's size");
    }
    if (deck.pages[1].pixels.front() != 0xFF102030u || deck.pages[1].pixels.back() != 0xFF102030u || Ink(deck.pages[1], 0.05, 0.4, 0.4, 0.2, 0xFF102030u) < 0.01) return Fail("a dark slide");
    if (Ink(deck.pages[2], 0.0, 0.0, 0.5, 1.0) < 0.1 || deck.files[2][25] != 2 || deck.files[1][25] != 3) return Fail("a slide's picture at its left, in full colour");
    // A ratio whose width is no whole number of pixels: the background reaches both edges.
    const Built odd("---\nlayout: cover\naspectRatio: 1.7777\n---\n\n# T\n\n---\nbackground: \"#112233\"\n---\n\nx\n", [&] {
        TinyPdf::PdfOptions slides = options;
        slides.slides = TinyPdf::SlideSyntax::Slidev;
        return slides;
    }());
    if (!odd.problem.empty() || odd.pages.size() != 2 || odd.pages[1].pixels.back() != 0xFF112233u || odd.pages[1].pixels[static_cast<size_t>(odd.pages[1].width) - 1] != 0xFF112233u) {
        return Fail("a slide's background at its edges");
    }
    TinyPdf::Book book;
    book.title = "The book";
    for (const char* text : { "# First\n\n[to the second](b.md)\n", "# Second\n" }) {
        TinyPdf::BookChapter chapter;
        chapter.path = book.chapters.empty() ? "a.md" : "b.md";
        chapter.markdown = text;
        book.chapters.push_back(chapter);
    }
    const Built pages(book, options);
    if (!pages.problem.empty() || pages.pages.size() != 3) return Fail("a book: " + pages.problem + " " + std::to_string(pages.pages.size()) + " pages");
    return true;
}

bool CheckStops() {
    TinyPdf::PdfOptions options = Options();
    std::string markdown;
    for (int page = 0; page < 40; page++) markdown += "Page\n\n<div style=\"page-break-after: always\"></div>\n\n";
    // A page that cannot be kept ends the build.
    Pages stopping;
    stopping.stopAt = 3;
    if (TinyPdf::BuildPng(markdown, options, stopping).error != TinyPdf::BuildError::Cancelled || stopping.given > 3 + 4) return Fail("a build whose third page was refused went on");
    std::atomic<bool> cancel{ true };
    options.cancel = &cancel;
    Pages none;
    if (TinyPdf::BuildPng(markdown, options, none).error != TinyPdf::BuildError::Cancelled || none.given != 0) return Fail("a cancelled build gave pages");
    options.cancel = nullptr;
    // Cancelled while its pages are given, a build never gives the first, which stands for all of them.
    struct Cancelling final : TinyPdf::PngPages {
        bool Page(size_t index, size_t, const std::string&) override {
            first = first || index == 0;
            *flag = true;
            return true;
        }
        std::atomic<bool>* flag = nullptr;
        std::atomic<bool> first{ false };
    } cancelling;
    cancel = false;
    options.cancel = cancelling.flag = &cancel;
    if (TinyPdf::BuildPng("Page\n\n<div style=\"page-break-after: always\"></div>\n\nPage\n", options, cancelling).error != TinyPdf::BuildError::Cancelled || cancelling.first) {
        return Fail("a cancelled build gave its first page");
    }
    options.cancel = nullptr;
    // A page after one past what the thread keeps of its buffers: white, whatever was let go.
    std::string lines;
    for (int line = 0; line < 330; line++) lines += "line\n\n";
    TinyPdf::PdfOptions screen = Options();
    screen.pageSize.autoHeight = screen.theme.cover = true;
    const Built note("note\n");
    for (int round = 0; round < 4; round++) {
        if (!Built(lines, screen).problem.empty() || Built("note\n").files != note.files) return Fail("a page after a long one");
    }
    // One costly SVG shown again and again takes a bounded time.
    const std::filesystem::path folder = epub_tests::TempFolder();
    std::string svg = "<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:xlink=\"http://www.w3.org/1999/xlink\" width=\"600\" height=\"600\"><defs>"
        "<g id=\"a0\"><path d=\"M0 0";
    for (int k = 0; k < 400; k++) svg += " L" + std::to_string(k % 2 ? 0 : 600) + " " + std::to_string(k * 37 % 600);
    svg += "Z\"/></g>";
    for (int level = 1; level < 5; level++) {
        svg += "<g id=\"a" + std::to_string(level) + "\">";
        for (int k = 0; k < 8; k++) svg += "<use xlink:href=\"#a" + std::to_string(level - 1) + "\"/>";
        svg += "</g>";
    }
    svg += "</defs><use xlink:href=\"#a4\"/></svg>";
    std::ofstream(folder / "costly.svg", std::ios::binary) << svg;
    std::string shown;
    for (int k = 0; k < 40; k++) shown += "![](costly.svg)\n\n";
    TinyPdf::PdfOptions beside;
    beside.sourcePath = (folder / "doc.md").string();
    if (!parse_limits_tests::Bounded("40 costly SVGs as PNG pages", 60.0, 1024, [&]() { return Built(shown, beside).problem.empty(); })) return false;
    // A page past the largest size is drawn smaller: 5,000 points a side at 600 pixels an inch would be 1.7 thousand million.
    options.pageSize = TinyPdf::PdfPageSize{ 5000, 5000 };
    options.dpi = 600;
    Pages large;
    if (!TinyPdf::BuildPng("x\n", options, large).Ok() || large.files.size() != 1) return Fail("a large page");
    const auto* const header = reinterpret_cast<const uint8_t*>(large.files[0].data()) + 16;
    const uint32_t width = static_cast<uint32_t>(header[2]) << 8 | header[3];
    if (header[0] != 0 || header[1] != 0 || width != 8192) return Fail("a large page's size: " + std::to_string(width));
    return true;
}

bool CheckPng() {
    return CheckJpeg() && CheckBoxes() && CheckLetterLines() && CheckSnappedBoxes() && CheckPageWriter() && CheckPageImages() && CheckDocuments() && CheckShared() && CheckDecksAndBooks() && CheckStops();
}

} // namespace png_tests
