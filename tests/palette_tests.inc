// SPDX-License-Identifier: Apache-2.0

// Needs <algorithm>, <cstring>, <iostream>, <string>, <vector>, png_tests (Random, Decode), ../src/core/indexed_png.h,
// ../src/raster/canvas.h, ../src/raster/kernels.h, ../src/raster/palette.h, ../src/raster/raster.h.
// Drawings in a palette's colours (raster/palette.h): the entries, the kernels against their C++ forms, a
// canvas of entries against one of pixels, a small shape's coverage against the rasterizer's, and the PNG
// writer against the entries it was given.
// Included inside the anonymous namespace of tests/core_tests.cpp.

namespace palette_tests {

namespace R = RayoMd::Raster;
using png_tests::Random;

bool Fail(const std::string& what) {
    std::cerr << "palette: " << what << std::endl;
    return false;
}

int Differ(uint32_t a, uint32_t b) {
    int most = 0;
    for (int shift = 0; shift < 32; shift += 8) most = std::max(most, std::abs(static_cast<int>(a >> shift & 0xFF) - static_cast<int>(b >> shift & 0xFF)));
    return most;
}

// `color` at a step of coverage over `under`, as the kernels blend pixels.
uint32_t Blended(uint32_t color, uint32_t under, uint32_t step) {
    const uint8_t coverage = static_cast<uint8_t>((step * 255 + 15) / 31);
    R::ScalarKernels().blendSolid(&under, &coverage, 1, color);
    return under;
}

bool CheckEntries() {
    for (uint32_t coverage = 0; coverage < 256; coverage++) {
        const int step = static_cast<int>(R::CoverageStep(coverage));
        if (std::abs(static_cast<int>(coverage) * 31 - step * 255) > 160 || step > 31) return Fail("a coverage's step is not the nearest");
    }
    Random random;
    R::Palette palette;
    for (int round = 0; round < 60; round++) {
        const uint32_t background = random(2) ? 0u : 0xFF000000u | random();
        palette.Reset(background);
        if (palette.Size() != 1 || palette.Color(0) != background || !palette.IsExact(0) || palette.Failed()) return Fail("a new palette has its background");
        std::vector<uint32_t> asked;
        for (int k = 0; k < 6; k++) {
            const uint32_t color = random(4) == 0 ? R::Premultiply(200, 40, static_cast<uint8_t>(random()), 128) : 0xFF000000u | random();
            const uint8_t under = static_cast<uint8_t>(k % 2 == 0 ? 0 : palette.Exact(asked[random(static_cast<uint32_t>(asked.size()))]));
            const uint8_t* const ramp = palette.Ramp(color, under);
            if (ramp[0] != under) return Fail("no coverage changes an entry");
            for (uint32_t step = 1; step <= R::kFullStep; step++) {
                const uint32_t want = Blended(color, palette.Color(under), step);
                if (Differ(palette.Color(ramp[step]), want) > 10) return Fail("a ramp's entry is far from its colour");
                if (palette.Mixed(color, under, step) != ramp[step]) return Fail("an entry depends on how it was asked for");
            }
            if (color >> 24 == 255) {
                if (palette.Color(ramp[R::kFullStep]) != color) return Fail("full coverage is not the colour itself");
                asked.push_back(color);
            }
            if (palette.Ramp(color, under) != ramp) return Fail("a ramp is made twice");
            if (asked.empty()) asked.push_back(background);
        }
        for (const uint32_t color : asked) {
            const uint8_t entry = palette.Exact(color);
            if (palette.Color(entry) != color || !palette.IsExact(entry) || palette.Exact(color) != entry) return Fail("a colour of its own");
        }
        if (palette.Failed()) return Fail("a few colours are too many");
    }
    // Mixed colours leave room for colours of their own; the 257th of those fails it.
    palette.Reset(0xFF000000u);
    for (uint32_t k = 0; k < 4000 && !palette.Failed(); k++) palette.Mixed(0xFF000000u | random(), 0, 1 + random(30));
    if (!palette.Failed()) return Fail("thousands of mixed colours fit");
    palette.Reset(0xFF000000u);
    for (uint32_t k = 1; k < 256; k++) palette.Exact(0xFF000000u | k * 0x010203u);
    if (palette.Failed() || palette.Size() != 256) return Fail("256 colours do not fit");
    palette.Exact(0xFFFEFEFEu);
    if (!palette.Failed()) return Fail("257 colours fit");
    return true;
}

bool CheckKernels(const R::Kernels& vector) {
    Random random;
    const R::Kernels& scalar = R::ScalarKernels();
    uint8_t ramp[32];
    for (uint32_t step = 0; step < 32; step++) ramp[step] = static_cast<uint8_t>(step == 0 ? 7 : random());
    for (int round = 0; round < 4000; round++) {
        const size_t n = random(70), w = 16 * (1 + random(3)), h = 1 + random(12), stride = w + random(9);
        std::vector<uint8_t> a(stride * h + 80, 7), coverage(w * h + 80);
        for (uint8_t& c : coverage) c = random(2) ? 0 : random(3) ? static_cast<uint8_t>(random()) : uint8_t(255);
        for (uint32_t other = random(5); other > 0; other--) a[random(static_cast<uint32_t>(a.size()))] = static_cast<uint8_t>(random());
        std::vector<uint8_t> b = a;
        if (vector.rampRow(a.data(), coverage.data(), n, 7, ramp) != scalar.rampRow(b.data(), coverage.data(), n, 7, ramp) || a != b) return Fail(std::string(vector.isa) + " rampRow");
        if (vector.rampMask(a.data(), stride, coverage.data(), w, w, h, 7, ramp) != scalar.rampMask(b.data(), stride, coverage.data(), w, w, h, 7, ramp) || a != b) {
            return Fail(std::string(vector.isa) + " rampMask");
        }
        const bool wide = random(2) != 0;
        std::vector<int32_t> sumsA(n + 6);
        for (int32_t& sum : sumsA) sum = wide ? static_cast<int32_t>(random()) : static_cast<int32_t>(random(262145)) - 131072;
        std::vector<int32_t> sumsB = sumsA;
        std::vector<uint8_t> alphaA(n + 4, 9), alphaB(n + 4, 9);
        for (uint32_t evenOdd = 0; evenOdd < 2; evenOdd++) {
            const uint32_t anyA = vector.coverRow(sumsA.data(), alphaA.data(), n, evenOdd), anyB = scalar.coverRow(sumsB.data(), alphaB.data(), n, evenOdd);
            if ((anyA != 0) != (anyB != 0) || alphaA != alphaB || sumsA != sumsB) return Fail(std::string(vector.isa) + " coverRow");
            for (size_t k = 0; k < sumsA.size(); k++) sumsA[k] = sumsB[k] = static_cast<int32_t>(random(196609)) - 98304;
        }
    }
    return true;
}

// A closed shape of curves and lines, some of its points outside of the box it is meant for.
R::Path Shape(Random& random, float size) {
    R::Path path;
    const auto at = [&] { return static_cast<float>(random(1000)) / 1000.0f * size * 1.2f - 0.1f * size; };
    for (uint32_t contour = 1 + random(2); contour > 0; contour--) {
        path.MoveTo(at(), at());
        for (uint32_t k = 2 + random(4); k > 0; k--) {
            const uint32_t kind = random(3);
            if (kind == 0) path.LineTo(at(), at());
            else if (kind == 1) path.QuadTo(at(), at(), at(), at());
            else path.CubicTo(at(), at(), at(), at(), at(), at());
        }
        path.Close();
    }
    return path;
}

struct Coverage final : R::SpanSink {
    std::vector<uint8_t> alpha;
    const int width;
    Coverage(int w, int h) : alpha(static_cast<size_t>(w * h)), width(w) {}
    void Span(int y, int x0, int n, const uint8_t* row) override { std::memcpy(&alpha[static_cast<size_t>(y * width + x0)], row, static_cast<size_t>(n)); }
};

// A small shape's lines summed as they come cover what the rasterizer's cells do, whatever was drawn before.
bool CheckSmallShapes() {
    Random random;
    R::Rasterizer one, other;
    for (int round = 0; round < 3000; round++) {
        const int width = 1 + static_cast<int>(random(120)), height = 1 + static_cast<int>(random(120));
        const R::Path path = Shape(random, static_cast<float>(std::max(width, height)));
        const R::FillRule rule = random(2) ? R::FillRule::NonZero : R::FillRule::EvenOdd;
        Coverage summed(width, height), cells(width, height);
        if (!one.ResetSmall({ 0, 0, width, height })) return Fail("a small clip is too large");
        one.AddPath(path, R::Matrix());
        one.Sweep(rule, summed);
        other.Reset({ 0, 0, width, height });
        other.AddPath(path, R::Matrix());
        other.Sweep(rule, cells);
        for (size_t k = 0; k < summed.alpha.size(); k++) {
            // Two units, and one more for each edge a pixel holds beside the first.
            if (std::abs(static_cast<int>(summed.alpha[k]) - static_cast<int>(cells.alpha[k])) > 6) return Fail("a small shape's coverage");
        }
    }
    if (one.ResetSmall({ 0, 0, 200, 100 })) return Fail("a large clip is small");
    return true;
}

// The same drawing in entries and in pixels: rectangles, shapes, strokes, masks, clips and opacities in a few colours.
bool CheckCanvas() {
    Random random;
    R::Canvas pixels, entries;
    R::Palette palette;
    int most = 0;
    for (int round = 0; round < 400; round++) {
        const int width = 1 + static_cast<int>(random(150)), height = 1 + static_cast<int>(random(90));
        const uint32_t background = random(3) == 0 ? 0u : 0xFFFFFFFFu;
        std::vector<uint32_t> want(static_cast<size_t>(width * height), background);
        const int stride = width + 1;
        std::vector<uint8_t> room(static_cast<size_t>(stride * height + R::kIndexedSlack), 0);
        std::fill(room.end() - R::kIndexedSlack, room.end(), uint8_t(0xAB));
        palette.Reset(background);
        pixels.SetTarget(R::Surface{ want.data(), width, height, width });
        entries.SetTarget(R::IndexedSurface{ room.data() + 1, width, height, stride }, palette);
        const uint32_t colors[4] = { 0xFF000000u | random(), 0xFF24292Fu, 0xFF000000u | random(), R::Premultiply(9, 105, 218, 100) };
        const auto both = [&](const auto& draw) {
            draw(pixels);
            draw(entries);
        };
        size_t clips = 0;
        for (uint32_t k = 1 + random(5); k > 0; k--) {
            const uint32_t color = colors[random(4)], kind = random(7);
            const int x = static_cast<int>(random(static_cast<uint32_t>(width))) - 4, y = static_cast<int>(random(static_cast<uint32_t>(height))) - 4;
            const int w = 1 + static_cast<int>(random(80)), h = 1 + static_cast<int>(random(40));
            const R::Path path = Shape(random, static_cast<float>(std::max(w, h)));
            const R::Matrix place = R::Matrix::Translate(x, y);
            if (kind == 0) {
                both([&](R::Canvas& canvas) { canvas.FillRect({ x, y, x + w, y + h }, color); });
            } else if (kind == 1) {
                R::Path box;
                box.AddRoundRect(static_cast<float>(x) + 0.4f, static_cast<float>(y) + 0.3f, static_cast<float>(w), static_cast<float>(h), 3.0f);
                both([&](R::Canvas& canvas) { canvas.FillPath(box, R::Matrix(), R::FillRule::NonZero, R::Paint::Solid(color)); });
            } else if (kind == 2 || kind == 3) {
                both([&](R::Canvas& canvas) { canvas.FillPath(path, place, R::FillRule::NonZero, R::Paint::Solid(color)); });
            } else if (kind == 4) {
                R::StrokeStyle style;
                style.width = 0.5f + static_cast<float>(random(5));
                both([&](R::Canvas& canvas) { canvas.StrokePath(path, place, style, R::Paint::Solid(color)); });
            } else if (kind == 5) {
                const int across = 1 + static_cast<int>(random(30)), rowBytes = (across + 15) & ~15;
                std::vector<uint8_t> mask(static_cast<size_t>(rowBytes * h));
                for (int row = 0; row < h; row++) {
                    for (int column = 0; column < across; column++) mask[static_cast<size_t>(row * rowBytes + column)] = random(2) ? static_cast<uint8_t>(random()) : uint8_t(0);
                }
                both([&](R::Canvas& canvas) { canvas.DrawMask(mask.data(), rowBytes, { x, y, x + across, y + h }, color); });
            } else if (clips < 2) {
                both([&](R::Canvas& canvas) {
                    if (w % 2) canvas.PushClipRect({ x, y, x + 2 * w, y + 2 * h });
                    else canvas.PushClipPath(path, place, R::FillRule::NonZero);
                });
                clips++;
            }
        }
        if (palette.Failed()) continue;   // noise of many opacities: drawn in pixels then
        for (int row = 0; row < height; row++) {
            if (room[static_cast<size_t>(row * stride)] != 0) return Fail("a byte before a row was drawn on");
            for (int column = 0; column < width; column++) {
                const uint32_t have = palette.Color(room[static_cast<size_t>(row * stride + 1 + column)]);
                most = std::max(most, Differ(have, want[static_cast<size_t>(row * width + column)]));
            }
        }
        if (std::any_of(room.end() - R::kIndexedSlack, room.end(), [](uint8_t byte) { return byte != 0xAB; })) return Fail("the bytes after the last row changed");
    }
    // Half a step of coverage and the tolerance, for each of a few shapes one over another.
    if (most > 28) return Fail("a drawing in entries is " + std::to_string(most) + " off the one in pixels");
    // What a palette cannot take.
    std::vector<uint8_t> room(64 * 65 + R::kIndexedSlack, 0);
    const auto fails = [&](const auto& draw) {
        palette.Reset(0);
        entries.SetTarget(R::IndexedSurface{ room.data() + 1, 63, 64, 64 }, palette);
        draw();
        return palette.Failed();
    };
    R::Image image;
    image.width = image.height = 2;
    image.pixels.assign(4, 0xFF808080u);
    auto gradient = std::make_shared<R::LinearGradient>();
    gradient->p1 = { 10, 0 };
    gradient->stops = { { 0, 255, 0, 0 }, { 1, 0, 0, 255 } };
    R::Path square;
    square.AddRect(0, 0, 10, 10);
    if (!fails([&] { entries.DrawImage(image, R::Matrix::Scale(8, 8), 255, true); }) ||
        !fails([&] { entries.FillPath(square, R::Matrix(), R::FillRule::NonZero, R::Paint::Gradient(gradient)); })) {
        return Fail("an image or a gradient in entries");
    }
    return true;
}

// Entries of random runs, repeated rows, letters met before and noise, and the PNG that decodes to them.
bool CheckWriter() {
    Random random;
    constexpr size_t kMargin = TinyPdf::Internal::kIndexedMargin;
    for (int round = 0; round < 500; round++) {
        const uint32_t kind = static_cast<uint32_t>(round % 10);
        const size_t width = kind == 0 ? 3000 + random(38000) : 1 + random(300), height = kind == 0 ? 1 + random(12) : 1 + random(120);
        R::Palette palette;
        const bool clear = random(2) != 0;
        palette.Reset(clear ? 0u : 0xFFFFFFFFu);
        const uint32_t colors = 1 + random(random(2) ? 6 : 255);
        for (uint32_t k = 1; k < colors; k++) palette.Exact(clear && k % 3 == 0 ? R::Premultiply(200, 100, 0, static_cast<uint8_t>(k)) : 0xFF000000u | k * 0x01020Bu);
        const uint32_t entriesMade = static_cast<uint32_t>(palette.Size());
        std::vector<uint8_t> rows((width + 1) * height + 2 * kMargin, 0);
        uint8_t* const first = rows.data() + kMargin;
        for (size_t y = 0; y < height; y++) {
            uint8_t* const row = first + y * (width + 1) + 1;
            const uint32_t like = random(8);
            if (y > 0 && like < 3) std::memcpy(row, row - (width + 1), width);
            else if (like < 5) continue;
            for (uint32_t change = like < 2 ? 0 : random(12); change > 0; change--) {
                const size_t at = random(static_cast<uint32_t>(width)), length = std::min<size_t>(width - at, 1 + random(random(3) ? 9 : 700));
                const uint32_t shape = random(4);
                if (shape == 0) std::memset(row + at, static_cast<int>(random(entriesMade)), length);
                else if (shape == 1 && at > length) std::memcpy(row + at, row + at - length, length);
                else for (size_t k = at; k < at + length; k++) row[k] = static_cast<uint8_t>(random(entriesMade));
            }
        }
        const std::vector<uint8_t> before = rows;
        const int dpi = random(2) ? 144 : 0;
        std::string png, again;
        TinyPdf::Internal::EncodeIndexedPng(first, width, height, palette, dpi, png);
        R::Image image;
        uint64_t budget = uint64_t(1) << 28;
        const bool wide = width > 16384;   // past what a picture may be
        if (!TinyPdf::Internal::DecodePng(png, image, budget, 0, true) || image.width != static_cast<int>(width) || image.height != static_cast<int>(height)) {
            if (width <= 20000) return Fail("a drawing's PNG does not decode");
            continue;
        }
        for (size_t y = 0; y < height; y++) {
            for (size_t x = 0; x < width; x++) {
                const uint32_t want = palette.Color(before[kMargin + y * (width + 1) + 1 + x]);
                if (Differ(image.pixels[y * width + x], want) > (want >> 24 == 255 || want == 0 ? 0 : 1)) return Fail("a drawing's PNG holds other pixels");
            }
        }
        rows = before;
        TinyPdf::Internal::EncodeIndexedPng(rows.data() + kMargin, width, height, palette, dpi, again);
        if (again != png || (png.find("pHYs") != std::string::npos) != (dpi != 0)) return Fail("one drawing gave two PNGs");
        (void)wide;
        // And one given in bands, the rows before each moved in front of it.
        const size_t stride = width + 1;
        TinyPdf::Internal::IndexedPngEncoder encoder(width, height, again);
        const size_t history = encoder.History(), most = history + random(60);
        std::vector<uint8_t> room((history + most) * stride + 2 * kMargin, 0xEE);
        uint8_t* const band = room.data() + kMargin + history * stride;
        for (size_t top = 0; top < height;) {
            const size_t count = std::min(height - top, top == 0 ? most : 1 + random(static_cast<uint32_t>(most)));
            std::memcpy(band, before.data() + kMargin + top * stride, count * stride);
            std::memset(band + count * stride, 0, kMargin);
            encoder.Encode(band, count);
            std::memmove(band - history * stride, band - history * stride + count * stride, history * stride);
            top += count;
        }
        encoder.Finish(palette, dpi);
        if (again != png) return Fail("a drawing in bands gave another PNG");
    }
    return true;
}

// A drawing kept as its calls and drawn on a band is the band of the drawing.
bool CheckDisplayList() {
    Random random;
    R::Canvas direct, recorder, drawer;
    R::DisplayList list;
    for (int round = 0; round < 400; round++) {
        const int width = 20 + static_cast<int>(random(150)), height = 20 + static_cast<int>(random(200));
        std::vector<std::vector<uint8_t>> masks;
        std::vector<std::function<void(R::Canvas&)>> calls;
        int clips = 0;
        for (uint32_t k = 1 + random(random(4) ? 12 : 150); k > 0; k--) {
            const uint32_t color = random(3) ? 0xFF000000u | random() : R::Premultiply(9, 105, 218, 100);
            const int x = static_cast<int>(random(static_cast<uint32_t>(width))) - 10, y = static_cast<int>(random(static_cast<uint32_t>(height))) - 10;
            const R::Path path = Shape(random, static_cast<float>(5 + random(90)));
            const R::Matrix place = R::Matrix::Translate(x, y);
            const uint32_t kind = random(9);
            if (kind == 8) {
                auto image = std::make_shared<R::Image>();
                image->width = 1 + static_cast<int>(random(30));
                image->height = 1 + static_cast<int>(random(30));
                image->opaque = random(2) != 0;
                for (int at = image->width * image->height; at > 0; at--) image->pixels.push_back(image->opaque ? 0xFF000000u | random() : R::Premultiply(200, 40, 90, 128));
                const R::Matrix square{ 5.0 + random(80), 0, random(4) ? 0.0 : 3.5, 5.0 + random(80), static_cast<double>(x), static_cast<double>(y) };
                const uint8_t opacity = random(3) ? uint8_t(255) : uint8_t(90);
                calls.push_back([=](R::Canvas& canvas) { canvas.DrawImage(image, square, opacity, true); });
            } else if (kind < 3) {
                std::vector<R::MaskPlace> line;
                for (uint32_t letter = 1 + random(12); letter > 0; letter--) {
                    const uint16_t across = static_cast<uint16_t>(1 + random(40)), down = static_cast<uint16_t>(1 + random(30));
                    const size_t rowBytes = (across + 15u) & ~15u;
                    std::vector<uint8_t>& mask = masks.emplace_back(rowBytes * down);
                    for (size_t at = 0; at < mask.size(); at++) mask[at] = at % rowBytes < across && random(2) ? static_cast<uint8_t>(random()) : uint8_t(0);
                    line.push_back({ mask.data(), masks.size(), static_cast<int16_t>(x + static_cast<int>(letter) * 9), static_cast<int16_t>(y + static_cast<int>(random(9))), across, down });
                }
                calls.push_back([line, color](R::Canvas& canvas) { canvas.DrawMasks(line.data(), line.size(), color); });
            } else if (kind < 5) {
                const R::FillRule rule = random(2) ? R::FillRule::NonZero : R::FillRule::EvenOdd;
                calls.push_back([=](R::Canvas& canvas) { canvas.FillPath(path, place, rule, R::Paint::Solid(color)); });
            } else if (kind == 5) {
                R::StrokeStyle style;
                style.width = 0.5f + static_cast<float>(random(5));   // undashed: a curve above a band is a chord, whose dashes end elsewhere
                calls.push_back([=](R::Canvas& canvas) { canvas.StrokePath(path, place, style, R::Paint::Solid(color)); });
            } else if (kind == 6 && clips < 3) {
                const bool box = random(2) != 0;
                calls.push_back([=](R::Canvas& canvas) {
                    if (box) canvas.PushClipRect({ x, y, x + 90, y + 90 });
                    else canvas.PushClipPath(path, place, R::FillRule::NonZero);
                });
                clips++;
            } else if (kind == 7 && clips > 0) {
                calls.push_back([](R::Canvas& canvas) { canvas.PopClip(); });
                clips--;
            }
        }
        recorder.Record(list, width, height);
        for (const auto& call : calls) call(recorder);
        if (recorder.Recording() != &list || !list.Whole()) return Fail("a drawing is not kept");
        for (int top = 0; top < height;) {
            const int count = std::min(height - top, round % 4 == 0 ? height : 1 + static_cast<int>(random(60)));
            std::vector<uint32_t> want(static_cast<size_t>(width * count), 0xFFFFFFFFu), have = want;
            direct.SetTarget(R::Surface{ want.data(), width, count, width }, top);
            for (const auto& call : calls) call(direct);
            drawer.SetTarget(R::Surface{ have.data(), width, count, width }, top);
            drawer.Draw(list);
            if (have != want) return Fail("a drawing kept is not the one drawn");
            if (!list.Touches(top, top + count) && std::any_of(want.begin(), want.end(), [](uint32_t pixel) { return pixel != 0xFFFFFFFFu; })) {
                return Fail("rows drawn on that a kept drawing does not know of");
            }
            top += count;
        }
        direct.SetTarget(R::Surface());
        drawer.SetTarget(R::Surface());
    }
    // Whether there is a colour, an image's too.
    auto shared = std::make_shared<R::Image>();
    shared->width = shared->height = 1;
    shared->pixels.assign(1, 0xFF808080u);
    R::Path rule;
    rule.AddRect(1, 1, 5, 5);
    for (const bool grey : { true, false }) {
        shared->grey = grey;
        recorder.Record(list, 10, 10);
        recorder.FillPath(rule, R::Matrix(), R::FillRule::NonZero, R::Paint::Solid(0xFF333333u));
        if (!list.Grey()) return Fail("a grey rule has a colour");
        recorder.DrawImage(shared, R::Matrix::Scale(8, 8), 255, true);
        if (!list.Whole() || list.Grey() != grey) return Fail("the colours of an image kept");
        recorder.FillPath(rule, R::Matrix(), R::FillRule::NonZero, R::Paint::Solid(0xFF333334u));
        if (list.Grey()) return Fail("a rule's colour is not seen");
    }
    // More than a list keeps.
    const std::vector<uint8_t> dot(16, 255);
    const std::vector<R::MaskPlace> dots(4096, R::MaskPlace{ dot.data(), 1, 3, 3, 1, 1 });
    recorder.Record(list, 10, 10);
    for (size_t kept = 0; kept < R::DisplayList::kMaxKept; kept += dots.size()) recorder.DrawMasks(dots.data(), dots.size(), 0xFF000000u);
    if (!list.Whole()) return Fail("as many letters as a list keeps");
    recorder.DrawMasks(dots.data(), 1, 0xFF000000u);
    if (list.Whole()) return Fail("more letters than a list keeps");
    // What is not kept, the caller draws otherwise.
    R::Image image;
    image.width = image.height = 1;
    image.pixels.assign(1, 0xFF808080u);
    recorder.Record(list, 10, 10);
    recorder.DrawImage(image, R::Matrix::Scale(8, 8), 255, true);
    if (list.Whole()) return Fail("an image is not kept");
    recorder.Record(list, 10, 10);
    return list.Whole() && !list.Touches(0, 10) ? true : Fail("a list begun anew");
}

// Lines of letters, some of them on a tile or close to each other, encoded with what the kept drawing knows of where they
// stood before: the PNG decodes to what was drawn, and is no larger for it.
bool CheckRepeats() {
    Random random;
    constexpr size_t kMargin = TinyPdf::Internal::kIndexedMargin;
    size_t known = 0, searched = 0;
    for (int round = 0; round < 60; round++) {
        const int width = 200 + static_cast<int>(random(900)), height = 100 + static_cast<int>(random(300));
        const size_t stride = static_cast<size_t>(width) + 1;
        std::vector<std::vector<uint8_t>> letters(12);
        std::vector<R::MaskPlace> shapes;
        for (std::vector<uint8_t>& mask : letters) {
            const uint16_t across = static_cast<uint16_t>(3 + random(14)), down = static_cast<uint16_t>(4 + random(16));
            const size_t rowBytes = (across + 15u) & ~15u;
            mask.assign(rowBytes * down, 0);
            for (size_t at = 0; at < mask.size(); at++) {
                if (at % rowBytes < across) mask[at] = random(3) == 0 ? static_cast<uint8_t>(random()) : random(2) ? 255 : 0;
            }
            shapes.push_back({ mask.data(), shapes.size(), 0, 0, across, down });
        }
        R::Canvas canvas;
        R::DisplayList list;
        canvas.Record(list, width, height);
        if (round % 3 == 0) {
            R::Path tile;
            tile.AddRect(20, 30, static_cast<float>(width - 60), 50);
            canvas.FillPath(tile, R::Matrix(), R::FillRule::NonZero, R::Paint::Solid(0xFFF6F8FAu));
        }
        const int pitch = 14 + static_cast<int>(random(20));
        for (int y = -12; y < height; y += pitch) {   // the first line partly above the drawing
            std::vector<R::MaskPlace> line;
            uint32_t color = 0xFF1F2328u;
            for (int x = static_cast<int>(random(30)) - 5; x < width + 10; x += 8 + static_cast<int>(random(12))) {
                R::MaskPlace place = shapes[random(static_cast<uint32_t>(shapes.size()))];
                place.x = static_cast<int16_t>(x);
                place.y = static_cast<int16_t>(y + 20 - place.height);
                line.push_back(place);
                if (random(9) == 0) {   // a piece in another colour, as code has them
                    canvas.DrawMasks(line.data(), line.size(), color);
                    line.clear();
                    color = random(2) ? 0xFF1F2328u : 0xFFCF222Eu;
                }
            }
            canvas.DrawMasks(line.data(), line.size(), color);
        }
        std::string png[2];
        std::vector<uint8_t> drawn;
        R::Palette palette;
        for (const bool repeats : { true, false }) {
            TinyPdf::Internal::IndexedPngEncoder encoder(static_cast<size_t>(width), static_cast<size_t>(height), png[repeats]);
            const size_t history = encoder.History();
            const int most = std::max(static_cast<int>(history), 40);
            std::vector<uint8_t> room((history + static_cast<size_t>(most)) * stride + 2 * kMargin, 0);
            uint8_t* const band = room.data() + kMargin + history * stride;
            R::LetterRepeats letterRepeats;
            letterRepeats.Reset(stride);
            palette.Reset(0xFFFFFFFFu);
            drawn.clear();
            for (int top = 0; top < height; top += most) {
                const int count = std::min(height - top, most);
                std::memset(band, 0, static_cast<size_t>(count) * stride + kMargin);
                canvas.SetTarget(R::IndexedSurface{ band + 1, width, count, static_cast<int>(stride) }, palette, top);
                canvas.Draw(list);
                drawn.insert(drawn.end(), band, band + static_cast<size_t>(count) * stride);
                letterRepeats.Read(list, top, top + count);
                encoder.Encode(band, static_cast<size_t>(count), repeats ? &letterRepeats : nullptr);
                std::memmove(band - history * stride, band - history * stride + static_cast<size_t>(count) * stride, history * stride);
            }
            encoder.Finish(palette, 0);
            R::Image image;
            uint64_t budget = uint64_t(1) << 28;
            if (palette.Failed() || !TinyPdf::Internal::DecodePng(png[repeats], image, budget, 0, true) || image.width != width || image.height != height) {
                return Fail("lines of letters do not decode");
            }
            for (size_t y = 0; y < static_cast<size_t>(height); y++) {
                for (size_t x = 0; x < static_cast<size_t>(width); x++) {
                    if (image.pixels[y * static_cast<size_t>(width) + x] != palette.Color(drawn[y * stride + 1 + x])) return Fail("lines of letters hold other pixels");
                }
            }
        }
        known += png[true].size();
        searched += png[false].size();
    }
    if (known > searched + searched / 20) return Fail("letters known to repeat take more than those searched for");

    // The distances: to the last such letter in that colour on the line, or on one before within the window; and with more
    // letters than the table begins with.
    constexpr int kWidth = 1000;
    const std::vector<uint8_t> mask(16 * 10, 255);
    std::vector<R::MaskPlace> places;
    const auto letter = [&](uint64_t id, int x, int y) { places.push_back({ mask.data(), id, static_cast<int16_t>(x), static_cast<int16_t>(y), 8, 10 }); };
    R::Canvas canvas;
    R::DisplayList list;
    canvas.Record(list, kWidth, 200);
    const auto draw = [&](uint32_t color) {
        canvas.DrawMasks(places.data(), places.size(), color);
        places.clear();
    };
    letter(7, 10, 20), letter(8, 20, 20), letter(7, 30, 21), draw(0xFF000000u);
    letter(7, 40, 20), draw(0xFFFF0000u);
    letter(7, 50, 20), draw(0xFF000000u);
    letter(8, 5, 40), letter(7, 992, 40), draw(0xFF000000u);
    for (int k = 0; k < 2000; k++) letter(static_cast<uint64_t>(100 + k), k % 100 * 9, 60 + k / 100 % 2);
    letter(100, 905, 60), draw(0xFF000000u);
    letter(7, 10, 90), draw(0xFF000000u);
    R::LetterRepeats repeats;
    repeats.Reset(kWidth + 1);
    repeats.Read(list, 10, 100);
    const struct {
        int x, y, distance;
    } wanted[] = { { 10, 20, 0 }, { 17, 25, 0 }, { 20, 22, 0 }, { 30, 25, 1021 }, { 37, 25, 1021 }, { 38, 25, 0 }, { 40, 25, 0 }, { 50, 25, 20 - 1001 },
                   { 5, 45, 20 * 1001 - 15 }, { 991, 45, 0 }, { 992, 45, 20 * 1001 + 942 }, { 905, 62, 905 }, { 10, 95, 0 } };
    for (const auto& want : wanted) {
        const uint16_t* const row = repeats.Row(want.y);
        if (row == nullptr || row[want.x + 1] != std::max(want.distance, 0)) return Fail("the distance to a letter at " + std::to_string(want.x) + ", " + std::to_string(want.y));
    }
    if (repeats.Row(35) != nullptr) return Fail("a row without letters has some");

    // A letter partly above the drawing repeats where there were no rows, though what lies before them looks like it.
    std::vector<uint8_t> comb(16 * 10);
    for (size_t at = 0; at < comb.size(); at += 2) comb[at] = at % 16 < 8 ? 255 : 0;
    canvas.Record(list, kWidth, 30);
    for (const int16_t y : { -6, 8 }) places.push_back({ comb.data(), 9, 10, y, 8, 10 });
    draw(0xFF000000u);
    std::vector<uint8_t> room(60 * (kWidth + 1) + 2 * kMargin);
    uint8_t* const rows = room.data() + kMargin + 30 * (kWidth + 1);
    for (size_t at = 0; at < 30 * (kWidth + 1); at++) room[kMargin + at] = at % (kWidth + 1) % 2 == 1 ? 1 : 0;
    R::Palette palette;
    palette.Reset(0xFFFFFFFFu);
    canvas.SetTarget(R::IndexedSurface{ rows + 1, kWidth, 30, kWidth + 1 }, palette);
    canvas.Draw(list);
    repeats.Reset(kWidth + 1);
    repeats.Read(list, 0, 30);
    std::string png;
    TinyPdf::Internal::IndexedPngEncoder encoder(kWidth, 30, png);
    encoder.Encode(rows, 30, &repeats);
    encoder.Finish(palette, 0);
    R::Image image;
    uint64_t budget = uint64_t(1) << 28;
    if (!TinyPdf::Internal::DecodePng(png, image, budget, 0, true) || image.pixels[8 * kWidth + 10] != 0xFF000000u || image.pixels[4 * kWidth + 10] != 0xFFFFFFFFu) {
        return Fail("a letter partly above a drawing");
    }
    return true;
}

bool Check() {
    return CheckEntries() && CheckKernels(R::ActiveKernels()) && CheckKernels(R::Sse2Kernels()) && CheckSmallShapes() && CheckCanvas() && CheckDisplayList() && CheckWriter() && CheckRepeats();
}

} // namespace palette_tests
