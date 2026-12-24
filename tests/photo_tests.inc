// SPDX-License-Identifier: Apache-2.0

// Needs <filesystem>, <fstream>, epub_tests::TempFolder, png_tests (Random, ReadSeed, DecodeSeed), rayomd/tiny_pdf.h, ../src/common/crc32.h, ../src/core/image_info.h, ../src/core/photo_fit.h,
// ../src/raster/jpeg.h, ../src/raster/jpeg_bits.h, ../src/raster/jpeg_encode.h, ../src/raster/jpeg_kernels.h, ../src/raster/plane_scale.h.
// Photos in documents (docs/development/native_photos.md): EXIF's orientation, the encoder and the turn against
// libjpeg-turbo's bytes, the scaler against means of the decoder's pixels and its vector forms against the C++ one,
// the size a photo is reduced to, and files that are damaged or claim much.
// Included inside the anonymous namespace of tests/core_tests.cpp.

namespace photo_tests {

using png_tests::Image;
using png_tests::Random;
using RayoMd::Raster::PhotoTarget;
using RayoMd::Raster::PlaneScaler;
using TinyPdf::Internal::FittedPhoto;
using TinyPdf::Internal::ImageSource;
using TinyPdf::Internal::PhotoFitter;

bool Fail(const std::string& what) {
    std::cerr << "photos: " << what << std::endl;
    return false;
}

const uint8_t* Bytes(const std::string& text) { return reinterpret_cast<const uint8_t*>(text.data()); }

bool Shrink(const std::string& file, int width, int height, int orientation, std::string& out, int quality = 85) {
    PhotoTarget target;
    target.quality = quality;
    target.width = width;
    target.height = height;
    target.orientation = orientation;
    return RayoMd::Raster::ShrinkPhoto(Bytes(file), file.size(), target, out);
}

bool Turn(const std::string& file, int orientation, std::string& out) {
    PhotoTarget target;
    target.orientation = orientation;
    return RayoMd::Raster::TurnPhoto(Bytes(file), file.size(), target, out);
}

// `bytes` reduced for `source` as the picture of a file of its own.
bool Reduce(PhotoFitter& fitter, const std::string& bytes, const ImageSource* source, FittedPhoto& photo) {
    struct Memory final : PhotoFitter::File {
        explicit Memory(const std::string& text) : held(text) {}
        bool Read(std::string& read) override {
            read = held;
            return true;
        }
        bool Has(const std::string&, size_t&) override { return false; }
        const std::string& held;
    };
    static int files = 0;
    std::string key = "file:" + std::to_string(files++);
    std::string read;
    Memory file(bytes);
    return fitter.Reduce(key, source, file, read, photo) == PhotoFitter::Outcome::Reduced;
}

// An EXIF segment that says `orientation`, in either byte order.
std::string Exif(int orientation, bool little) {
    std::string body = "\xFF\xE1";
    body += std::string("\0\x22" "Exif\0\0", 8);
    if (little) body += std::string("II\x2A\0\x08\0\0\0\x01\0\x12\x01\x03\0\x01\0\0\0", 18) + char(orientation) + std::string(7, '\0');
    else body += std::string("MM\0\x2A\0\0\0\x08\0\x01\x01\x12\0\x03\0\0\0\x01", 18) + '\0' + char(orientation) + std::string(6, '\0');
    return body;
}

int turnedFiles = 0;   // for a key each

// The samples of a picture without symmetry, with some detail: Y, then Cb and Cr at half its size.
struct Samples {
    int width, height;
    std::vector<uint8_t> planes[3];
    Samples(int w, int h) : width(w), height(h) {
        const auto wave = [](int value) { return uint8_t(value % 510 < 255 ? value % 510 : 510 - value % 510); };
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) planes[0].push_back(wave(40 + x * x / 40 + y * 3 + (x / 5 + y / 7) % 3 * 9));
        }
        for (int y = 0; y < (h + 1) / 2; y++) {
            for (int x = 0; x < (w + 1) / 2; x++) {
                planes[1].push_back(wave(90 + x + y / 4));
                planes[2].push_back(wave(130 - x / 3 + y));
            }
        }
    }
    std::string File(int quality, bool grey = false, const std::string& segments = {}) const {
        const uint8_t* const pointers[3] = { planes[0].data(), grey ? nullptr : planes[1].data(), grey ? nullptr : planes[2].data() };
        std::string file;
        return RayoMd::Raster::EncodeJpeg(pointers, width, height, quality, segments, file) ? file : std::string();
    }
};

// The CRC-32 of a file's entropy-coded bytes, from its first start of scan on.
uint32_t ScanCrc(const std::string& file) {
    const size_t scan = file.find("\xFF\xDA");
    return scan == std::string::npos ? 0 : RayoMd::Crc32(Bytes(file) + scan, file.size() - scan);
}

// ---- libjpeg-turbo's bytes ----------------------------------------------------------------------
bool CheckEncoder() {
    // libjpeg-turbo 2.1.5 of the same samples, 2026-12-24: Pillow's save(quality=Q, optimize=True, subsampling=2) of a
    // YCbCr picture whose chroma is these samples twice each way.
    struct Golden { int width, height, quality; bool grey; uint32_t crc; };
    static constexpr Golden kGoldens[] = {
        { 61, 43, 85, false, 0xC66FEB60u }, { 64, 48, 85, false, 0x12EB0781u }, { 200, 121, 95, false, 0xF806BD76u },
        { 9, 90, 30, false, 0xFE79973Bu }, { 61, 43, 85, true, 0x4CEC8E3Fu }, { 1, 1, 85, false, 0x152CB84Au } };
    for (const Golden& golden : kGoldens) {
        const std::string file = Samples(golden.width, golden.height).File(golden.quality, golden.grey);
        if (ScanCrc(file) != golden.crc) return Fail("a file of " + std::to_string(golden.width) + " x " + std::to_string(golden.height) + " is not libjpeg-turbo's");
        Image image;
        if (!png_tests::DecodeSeed(file, image) || image.width != golden.width || image.height != golden.height) return Fail("an encoded file is not read");
    }
    const uint8_t* const none[3] = { Bytes("x"), nullptr, nullptr };
    std::string out;
    if (RayoMd::Raster::EncodeJpeg(none, 65535, 65535, 85, {}, out) || RayoMd::Raster::EncodeJpeg(none, 0, 1, 85, {}, out)) return Fail("a picture of no size a JPEG has");
    return true;
}

// The pixel of a file of `width` x `height` that stands at (x, y) of the upright picture.
void FilePixel(int orientation, int width, int height, int x, int y, int& u, int& v) {
    u = orientation >= 5 ? y : x;
    v = orientation >= 5 ? x : y;
    if (RayoMd::Raster::MirrorsX(orientation)) u = width - 1 - u;
    if (RayoMd::Raster::MirrorsY(orientation)) v = height - 1 - v;
}

// Whether `jpeg` is the picture of `file` upright: no channel `most` off, on average not `mean`.
bool Upright(const std::string& file, const std::string& jpeg, int orientation, int most, double mean) {
    Image from, to;
    if (!png_tests::DecodeSeed(file, from) || !png_tests::DecodeSeed(jpeg, to)) return false;
    const bool turned = orientation >= 5;
    if (to.width != (turned ? from.height : from.width) || to.height != (turned ? from.width : from.height)) return false;
    double sum = 0;
    for (int y = 0; y < to.height; y++) {
        for (int x = 0; x < to.width; x++) {
            int u = 0, v = 0;
            FilePixel(orientation, from.width, from.height, x, y, u, v);
            const uint32_t a = to.pixels[size_t(y) * size_t(to.width) + size_t(x)];
            const uint32_t b = from.pixels[size_t(v) * size_t(from.width) + size_t(u)];
            for (int shift = 0; shift < 24; shift += 8) {
                const int difference = std::abs(int(a >> shift & 255) - int(b >> shift & 255));
                if (difference > most) return false;
                sum += difference;
            }
        }
    }
    return sum <= mean * 3.0 * to.width * to.height;
}

bool CheckTurns() {
    // jpegtran 2.1.5 -perfect -optimize -copy none of the repository's color.jpg (4:2:0, 24 x 16) and color444.jpg and of
    // Samples(160, 96) at quality 95: -flip horizontal, -rotate 180, -flip vertical, -transpose, -rotate 90, -transverse,
    // -rotate 270. 0: an edge that is no whole MCU, which it refuses too.
    static constexpr uint32_t kTurned[3][9] = {
        { 0, 0, 0, 0, 0xAF626559u, 0x62732643u, 0x0EAF3DC6u, 0, 0 },
        { 0, 0, 0xABE63633u, 0xC235839Cu, 0x6F98E58Du, 0x0974BBFAu, 0xB3C8843Fu, 0xF5CB14F3u, 0xAFC95678u },
        { 0, 0, 0x24E83FF6u, 0xBA1D373Eu, 0x8B7CAFA9u, 0xD8D74442u, 0xC7FCE03Cu, 0xA8791658u, 0x936941D5u } };
    const std::string files[3] = { png_tests::ReadSeed("color.jpg"), png_tests::ReadSeed("color444.jpg"), Samples(160, 96).File(95) };
    for (int kind = 0; kind < 3; kind++) {
        for (int orientation = 2; orientation <= 8; orientation++) {
            std::string out;
            const bool turned = Turn(files[kind], orientation, out);
            if ((turned ? ScanCrc(out) : 0) != kTurned[kind][orientation]) return Fail("a turn is not jpegtran's: file " + std::to_string(kind) + ", orientation " + std::to_string(orientation));
            if (turned && !Upright(files[kind], out, orientation, 6, 0.6)) return Fail("a turn without loss");
        }
    }
    // A grey file whose one component says 2 x 2: its blocks still come one an MCU.
    std::string grey = Samples(40, 24).File(90, true);
    grey[grey.find("\xFF\xC0") + 11] = '\x22';
    for (int orientation = 2; orientation <= 8; orientation++) {
        std::string out;
        if (!Turn(grey, orientation, out) || !Upright(grey, out, orientation, 1, 0.1)) return Fail("a grey file of 2 x 2 blocks");
    }
    return true;
}

// ---- what a document takes ----------------------------------------------------------------------
bool CheckOrientations() {
    const TinyPdf::PdfOptions options;
    PhotoFitter fitter(options);
    for (const bool whole : { true, false }) {
        const Samples samples(whole ? 160 : 150, whole ? 96 : 90);   // 150 x 90 has edges that are no whole blocks
        for (int orientation = 1; orientation <= 8; orientation++) {
            const std::string file = samples.File(95, false, Exif(orientation, orientation % 2 == 0));
            uint32_t width = 0, height = 0;
            uint8_t read = 0;
            if (!TinyPdf::Internal::ImagePixelSize(file, width, height, read) || read != orientation || int(width) != samples.width) return Fail("the orientation of a file");
            FittedPhoto photo;
            if (fitter.Turn("t" + std::to_string(turnedFiles++), nullptr, file, photo) != (orientation > 1)) return Fail("which photos are turned");
            if (orientation == 1) continue;
            if (!Upright(file, photo.bytes, orientation, whole ? 6 : 40, whole ? 0.6 : 3.0)) return Fail(whole ? "a turned photo" : "a photo turned by encoding it again");
            if (!TinyPdf::Internal::ImagePixelSize(photo.bytes, width, height, read) || read != 1 || width != photo.width || height != photo.height) return Fail("what a turned photo says of itself");
        }
    }
    // What is no orientation: another type or value, a directory outside of the segment, one cut short.
    std::string bad[4];
    for (std::string& segment : bad) segment = Exif(6, false);
    bad[0][23] = 4;
    bad[1][29] = 9;
    bad[2][16] = '\x7F';
    bad[3][19] = '\xFF';
    bad[3][21] = 0;
    for (const std::string& segment : bad) {
        uint32_t width = 0, height = 0;
        uint8_t read = 0;
        if (!TinyPdf::Internal::ImagePixelSize(Samples(16, 16).File(85, false, segment), width, height, read) || read != 1) return Fail("a tag that says no orientation");
    }
    return true;
}

bool CheckSizes() {
    TinyPdf::PdfOptions options;   // A4, 487 points of text
    options.imageDpi = 150;
    PhotoFitter fitter(options);
    const std::string profile = std::string("\xFF\xE2\0\x18" "ICC_PROFILE\0\1\1", 18) + "12345678";
    const std::string file = Samples(2400, 1800).File(90, false, Exif(6, true) + profile);
    struct Shown { float width, height; bool percent; int wide, high; };
    static constexpr Shown kShown[] = { { 0, 0, false, 1015, 1353 }, { 150, 0, false, 313, 417 }, { 0, 150, false, 235, 313 }, { 0.5f, 0, true, 508, 677 },
        { 150, 300, false, 469, 625 }, { 4000, 0, false, 1015, 1353 }, { 0, TinyPdf::Internal::kCoversRoom, false, 1147, 1530 } };
    for (const Shown& shown : kShown) {
        ImageSource source;
        source.widthHint = shown.width;
        source.heightHint = shown.height;
        source.widthPercent = shown.percent;
        FittedPhoto photo;
        uint32_t width = 0, height = 0;
        if (!Reduce(fitter, file, &source, photo) || !TinyPdf::Internal::ImagePixelSize(photo.bytes, width, height)) return Fail("a photo is not reduced");
        if (int(width) != shown.wide || int(height) != shown.high || photo.width != 1800 || photo.height != 2400) {
            return Fail("a photo of " + std::to_string(width) + " x " + std::to_string(height) + " instead of " + std::to_string(shown.wide) + " x " + std::to_string(shown.high));
        }
        if (photo.bytes.find(profile) == std::string::npos) return Fail("a reduced photo without its profile");
        if (photo.bytes.find("Exif") != std::string::npos) return Fail("a reduced photo that says it is to be turned");
    }
    ImageSource source;
    // A file that is in the document whole already takes no second place there; before that, each size is a photo.
    struct Counted final : PhotoFitter::File {
        bool Read(std::string& bytes) override {
            reads++;
            bytes = *file;
            return true;
        }
        bool Has(const std::string&, size_t&) override { return false; }
        const std::string* file = nullptr;
        int reads = 0;
    };
    Counted counted;
    counted.file = &file;
    const auto outcome = [&](float width) {
        ImageSource shown;
        shown.widthHint = width;
        shown.heightHint = width == 0.0f ? TinyPdf::Internal::kKeepsPixels : 0.0f;
        std::string key = "file:a.jpg", bytes;
        FittedPhoto photo;
        return fitter.Reduce(key, &shown, counted, bytes, photo);
    };
    using Outcome = PhotoFitter::Outcome;
    if (outcome(100) != Outcome::Reduced || outcome(200) != Outcome::Reduced || outcome(0) != Outcome::Whole || outcome(100) != Outcome::Whole || counted.reads != 2) {
        return Fail("a photo at two sizes and whole");
    }
#ifndef _WIN32
    // Of a picture that stays whole no more is read than its first bytes.
    const std::filesystem::path path = epub_tests::TempFolder() / "large.jpg";
    std::ofstream(path, std::ios::binary) << Samples(400, 300).File(90) << std::string(50000, 'x');
    TinyPdf::Internal::UrlFetchBudget budget;
    TinyPdf::Internal::ResolvedImage image;
    const std::string name = path.string();
    image.key = image.pathUtf8 = name;
    TinyPdf::PdfOptions open = options;
    open.allowUnsafeLocalImages = true;
    struct OnDisk final : TinyPdf::Internal::ResolvedPhotoFile {
        using ResolvedPhotoFile::ResolvedPhotoFile;
        bool Read(std::string& bytes) override {
            reads++;
            return ResolvedPhotoFile::Read(bytes);
        }
        bool Has(const std::string&, size_t&) override { return false; }
        int reads = 0;
    } onDisk(open, budget, image, name);
    for (const float width : { 0.0f, 50.0f }) {
        source.widthHint = width;
        std::string key = image.key, bytes;
        FittedPhoto photo;
        const Outcome wanted = width == 0.0f ? Outcome::Whole : Outcome::Reduced;
        PhotoFitter another(open);
        if (another.Reduce(key, &source, onDisk, bytes, photo) != wanted || onDisk.reads != int(width != 0.0f)) return Fail("how often a file is read");
    }
    std::error_code ignored;
    std::filesystem::remove_all(path.parent_path(), ignored);
#endif
    source.heightHint = TinyPdf::Internal::kKeepsPixels;
    FittedPhoto photo;
    if (Reduce(fitter, file, &source, photo)) return Fail("a background that keeps its pixels");
    if (Reduce(fitter, Samples(1100, 80).File(90), nullptr, photo)) return Fail("a photo of nearly the size it needs");
    if (Reduce(fitter, "\x89PNG\r\n\x1a\n", nullptr, photo) || Reduce(fitter, {}, nullptr, photo) || fitter.Turn("x", nullptr, "\xFF\xD8\xFF", photo)) return Fail("bytes that are no JPEG");
    return true;
}

// ---- the scaler ---------------------------------------------------------------------------------
bool CheckVectors() {
    Random random;
    const auto side = [&random] {
        PlaneScaler::Side s;
        s.samples = 1 + int(random(150));
        s.blocks = (s.samples + 7) / 8 + int(random(3));
        s.step = 1 + int(random(2));
        s.pixels = 1 + int(random(uint32_t(s.samples)));
        s.perPixel = double(s.samples) / s.pixels;
        s.mirrored = random(2) != 0;
        return s;
    };
    for (int round = 0; round < 600; round++) {
        PlaneScaler vector, sse2, reference;
        PlaneScaler* const scalers[3] = { &vector, &sse2, &reference };
        const PlaneScaler::Side x = side(), y = side();
        uint16_t divisors[64];
        for (uint16_t& divisor : divisors) divisor = uint16_t(1 + random(round % 7 == 0 ? 32767 : 60));
        for (PlaneScaler* const scaler : scalers) {
            if (!scaler->Start(x, y) || !scaler->SetDivisors(divisors)) return Fail("a scaler does not start");
        }
        sse2.Use(PlaneScaler::Form::Sse2);   // where there is one
        if (!reference.Use(PlaneScaler::Form::Reference)) return Fail("a scaler without its reference");
        // Parts of some rows of MCUs, for the reference of all; the rows of an MCU one block of each in turn.
        const int together = 1 + int(random(4));
        PlaneScaler::Part parts[3];
        parts[2].Begin(reference, 0, y.blocks, together);
        for (int from = 0, to = 0; from < y.blocks; from = to) {
            to = std::min(y.blocks, from + together * (1 + int(random(5))));
            for (int i = 0; i < 2; i++) parts[i].Begin(*scalers[i], from, to, together);
            for (int by = from; by < to; by += together) {
                for (int i = 0; i < 3; i++) scalers[i]->RowsDone(parts[i], by);
                for (int bx = 0; bx < x.blocks; bx++) {
                    for (int row = by; row < std::min(to, by + together); row++) {
                        int16_t block[64] = {};
                        for (int16_t& level : block) {
                            if (random(3) == 0) level = round % 5 == 0 ? int16_t(random()) : int16_t(int(random(41)) - 20);
                        }
                        for (int i = 0; i < 3; i++) scalers[i]->Block(parts[i], block, bx, row);
                    }
                }
            }
            for (int i = 0; i < 2; i++) scalers[i]->RowsDone(parts[i], to);
        }
        reference.RowsDone(parts[2], y.blocks);
        for (PlaneScaler* const scaler : scalers) scaler->Finish();
        if (vector.plane != reference.plane || sse2.plane != reference.plane) return Fail("a vector form of the scaler differs from its reference");
    }
    return true;
}

// The decoder's and the encoder's other vector forms against their references.
bool CheckKernels() {
    namespace Raster = RayoMd::Raster;
    Random random;
    std::vector<uint8_t> bytes(4000), one(4096), two(4096);
    for (int round = 0; round < 400; round++) {
        for (uint8_t& byte : bytes) byte = uint8_t(round % 3 == 0 || random(150) != 0 ? random() : 0xFF);
        const size_t from = random(40), count = random(300);
        const size_t plain = Raster::CopyPlain(bytes.data() + from, count, one.data());
        if (plain != Raster::CopyPlainReference(bytes.data() + from, count, two.data()) || !std::equal(one.begin(), one.begin() + std::ptrdiff_t(plain), two.begin())) return Fail("bytes before the first 0xFF");
        const size_t width = 1 + random(60), height = 1 + random(60);
        Raster::TransposePlane(bytes.data(), width, height, one.data());
        Raster::TransposePlaneReference(bytes.data(), width, height, two.data());
        if (!std::equal(one.begin(), one.begin() + std::ptrdiff_t(width * height), two.begin())) return Fail("the rows of a plane as its columns");
        int16_t levels[64], reference[64];
        uint16_t divisors[64];
        uint8_t small[64];
        for (int i = 0; i < 64; i++) {
            levels[i] = reference[i] = int16_t(random());
            divisors[i] = uint16_t(round % 2 != 0 ? random() : random(256));
            small[i] = uint8_t(round < 255 ? round + 1 : 1 + random(255));
        }
        Raster::Dequantize(levels, divisors);
        Raster::DequantizeReference(reference, divisors);
        if (!std::equal(levels, levels + 64, reference)) return Fail("levels times their divisors");
        const Raster::LevelDivisors by(small);
        const uint64_t places = Raster::Levels(bytes.data(), width, by, levels);
        Raster::LevelsReference(bytes.data(), width, by, reference);
        if (!std::equal(levels, levels + 64, reference)) return Fail("the levels of a block of samples");
        for (int i = 0; i < 64; i++) {
            if ((places >> i & 1) != uint64_t(levels[i] != 0)) return Fail("which levels are not 0");
        }
    }
    // The division alone, for all a DCT of 8 bits comes to.
    for (int divisor = 1; divisor < 256; divisor++) {
        uint8_t all[64];
        std::fill(all, all + 64, uint8_t(divisor));
        const Raster::LevelDivisors by(all);
        for (uint32_t n = 0; n < 32768; n++) {
            const uint32_t level = ((n + by.more[0]) * by.inverse[0] >> 16) * by.scale[0] >> 16;
            if (level != (n + uint32_t(divisor) * 4) / (uint32_t(divisor) * 8)) return Fail("a division by " + std::to_string(divisor * 8));
        }
    }
    return true;
}

double Luminance(uint32_t pixel) { return 0.299 * (pixel >> 16 & 255) + 0.587 * (pixel >> 8 & 255) + 0.114 * (pixel & 255); }

// The mean of the pixels each pixel of a reduced picture covers, by areas, against what ShrinkPhoto made of it: luminance,
// as chrominance has half its pixels. `most`: the root of the mean square difference.
bool CheckMeans(const std::string& file, int width, int height, double most) {
    Image from, to;
    std::string out;
    if (!png_tests::DecodeSeed(file, from) || !Shrink(file, width, height, 1, out, 100) || !png_tests::DecodeSeed(out, to) || to.width != width || to.height != height) return false;
    double error = 0;
    for (int y = 0; y < height; y++) {
        for (int x = 0; x < width; x++) {
            const double left = double(x) * from.width / width, right = double(x + 1) * from.width / width;
            const double top = double(y) * from.height / height, bottom = double(y + 1) * from.height / height;
            double sum = 0, area = 0;
            for (int v = int(top); v < std::min(from.height, int(std::ceil(bottom))); v++) {
                for (int u = int(left); u < std::min(from.width, int(std::ceil(right))); u++) {
                    const double share = (std::min(bottom, v + 1.0) - std::max(top, double(v))) * (std::min(right, u + 1.0) - std::max(left, double(u)));
                    if (share <= 0) continue;
                    sum += share * Luminance(from.pixels[size_t(v) * size_t(from.width) + size_t(u)]);
                    area += share;
                }
            }
            const double difference = Luminance(to.pixels[size_t(y) * size_t(width) + size_t(x)]) - sum / area;
            error += difference * difference;
        }
    }
    return std::sqrt(error / width / height) <= most;
}

// `samples` as a file of three scans, one a component, at their own sizes; with `again`, the first scan once more.
std::string ThreeScans(const Samples& samples, bool again) {
    std::string parts[3];
    for (int c = 0; c < 3; c++) {
        const uint8_t* const plane[3] = { samples.planes[c].data(), nullptr, nullptr };
        const int shift = c != 0;
        RayoMd::Raster::EncodeJpeg(plane, (samples.width + shift) >> shift, (samples.height + shift) >> shift, 90, {}, parts[c]);
        parts[c].resize(parts[c].size() - 2);
    }
    const size_t frame = parts[0].find("\xFF\xC0");
    std::string file = parts[0].substr(0, frame);
    file += std::string("\xFF\xC0\0\x11\x08", 5) + parts[0].substr(frame + 5, 4) + std::string("\3\1\x22\0\2\x11\0\3\x11\0", 10);
    for (int c = 0; c < 3 + again; c++) {
        std::string scan = parts[c % 3].substr(parts[c % 3].find("\xFF\xC4"));
        scan[scan.find("\xFF\xDA") + 5] = char(c % 3 + 1);
        file += scan;
    }
    return file + "\xFF\xD9";
}

bool CheckShrink() {
    const Samples samples(200, 121);
    const std::string file = samples.File(95);
    for (const auto& [width, height] : { std::pair<int, int>(100, 61), { 51, 31 }, { 200, 121 }, { 199, 120 }, { 7, 5 }, { 1, 1 } }) {
        if (!CheckMeans(file, width, height, 4.0)) return Fail("the means of " + std::to_string(width) + " x " + std::to_string(height) + " pixels");
    }
    for (const char* const seed : { "color.jpg", "color444.jpg", "color411.jpg", "color410.jpg", "gray.jpg", "progressive.jpg", "restart.jpg" }) {
        if (!CheckMeans(png_tests::ReadSeed(seed), 12, 8, 6.0)) return Fail(std::string("the means of ") + seed);
    }
    // One picture in one scan or three, and upright from every side.
    std::string one, three;
    if (!Shrink(file, 64, 40, 1, one) || !Shrink(ThreeScans(Samples(200, 121), false), 64, 40, 1, three)) return Fail("a file of three scans");
    Image a, b;
    if (!png_tests::DecodeSeed(one, a) || !png_tests::DecodeSeed(three, b)) return Fail("a reduced file is not read");
    for (size_t i = 0; i < a.pixels.size(); i++) {
        for (int shift = 0; shift < 24; shift += 8) {
            if (std::abs(int(a.pixels[i] >> shift & 255) - int(b.pixels[i] >> shift & 255)) > 24) return Fail("a file of three scans has another picture");
        }
    }
    for (int orientation = 2; orientation <= 8; orientation++) {
        std::string turned;
        if (!Shrink(file, orientation >= 5 ? 40 : 64, orientation >= 5 ? 64 : 40, orientation, turned) || !Upright(one, turned, orientation, 40, 3.5)) return Fail("a photo reduced and turned");
    }
    // A component coded twice, whose first rows are gone; more pixels than the file has; a file cut short, which shows what it has.
    std::string out;
    if (Shrink(ThreeScans(Samples(64, 64), true), 16, 16, 1, out) || Turn(ThreeScans(Samples(64, 64), true), 3, out)) return Fail("a component of two scans");
    if (Shrink(file, 201, 100, 1, out) || Shrink(file, 0, 1, 1, out)) return Fail("a size the file does not have");
    if (!Shrink(file.substr(0, file.size() / 2), 50, 30, 1, out) || Turn(Samples(160, 96).File(90).substr(0, 1500), 3, out)) return Fail("a file cut short");
    // RGB samples, as Adobe's transform 0 says.
    std::string rgb = png_tests::ReadSeed("color444.jpg");
    rgb.insert(2, std::string("\xFF\xEE\0\x0E" "Adobe\0\x64\0\0\0\0\0", 16));
    if (!CheckMeans(rgb, 24, 16, 12.0) || Turn(rgb, 3, out)) return Fail("a file of RGB samples");
    return true;
}

// A photo with blocks full to their last place, long codes and values, and the same coefficients in a progressive file, whose scans
// refine them: the same pixels, reduced and turned files.
bool CheckDense() {
    const std::string dense = png_tests::ReadSeed("dense.jpg"), progressive = png_tests::ReadSeed("dense_progressive.jpg");
    std::string out, other;
    if (!Turn(dense, 5, out) || ScanCrc(out) != 0xAD1410F8u) return Fail("a dense photo turned is not jpegtran's");
    if (!Turn(progressive, 5, other) || other != out) return Fail("a progressive photo turned is another picture");
    for (const int shift : { 0, 1, 3 }) {
        RayoMd::Raster::Image one, two;
        if (!RayoMd::Raster::DecodeJpeg(Bytes(dense), dense.size(), one, shift) || !RayoMd::Raster::DecodeJpeg(Bytes(progressive), progressive.size(), two, shift) || one.pixels != two.pixels) return Fail("the pixels of a progressive photo");
    }
    for (int orientation = 1; orientation <= 8; orientation++) {
        const bool turned = orientation >= 5;
        if (!Shrink(dense, turned ? 19 : 31, turned ? 31 : 19, orientation, out) || !Shrink(progressive, turned ? 19 : 31, turned ? 31 : 19, orientation, other) || other != out) return Fail("a progressive photo reduced");
    }
    // Restart markers behind each row of MCUs, which four threads read; and one of the wrong number.
    struct Crew final : RayoMd::Raster::PhotoCrew {
        void Run(void (*work)(void*), void* context) override {
            runs++;
            std::thread others[3];
            for (std::thread& other : others) other = std::thread(work, context);
            work(context);
            for (std::thread& other : others) other.join();
        }
        int runs = 0;
    } crew;
    std::string restart = png_tests::ReadSeed("dense_restart.jpg");
    for (int orientation = 1; orientation <= 8; orientation++) {
        for (const int across : { 1, 5, 29, 56 }) {
            PhotoTarget target;
            target.width = target.height = across;
            target.orientation = orientation;
            if (!RayoMd::Raster::ShrinkPhoto(Bytes(dense), dense.size(), target, out)) return Fail("a dense photo reduced");
            target.crew = &crew;
            if (!RayoMd::Raster::ShrinkPhoto(Bytes(restart), restart.size(), target, other) || other != out) return Fail("a photo reduced on four threads");
        }
    }
    PhotoTarget target;
    target.orientation = 5;
    target.crew = &crew;
    if (!Turn(dense, 5, out) || !RayoMd::Raster::TurnPhoto(Bytes(restart), restart.size(), target, other) || other != out || crew.runs != 33) return Fail("a photo turned on four threads");
    const size_t marker = restart.find("\xFF\xD1");
    if (marker == std::string::npos) return Fail("a photo without restart markers");
    restart[marker + 1] = '\xD2';
    if (RayoMd::Raster::TurnPhoto(Bytes(restart), restart.size(), target, other) || crew.runs != 33) return Fail("a restart marker of the wrong number");
    if (!Upright(dense, dense, 1, 0, 0) || !CheckMeans(dense, 30, 20, 9.0)) return Fail("the means of a dense photo");
    return true;
}

bool CheckHostile() {
    Random random;
    TinyPdf::PdfOptions options;
    options.imageDpi = 96;
    for (int round = 0; round < 3000; round++) {
        std::string file = round % 4 == 3 ? ThreeScans(Samples(48, 32), round % 8 == 7) : Samples(48, 32).File(90, round % 5 == 0, Exif(1 + round % 8, round % 2 != 0));
        if (round % 3 == 0) file.resize(1 + random(uint32_t(file.size())));
        for (uint32_t k = random(6); k > 0; k--) file[random(round % 3 == 1 ? 60 : uint32_t(file.size()))] = char(random());
        uint32_t width = 0, height = 0;
        uint8_t orientation = 1;
        TinyPdf::Internal::ImagePixelSize(file, width, height, orientation);
        if (orientation < 1 || orientation > 8) return Fail("an orientation that is none");
        PhotoFitter fitter(options);
        fitter.SetRoom(10.0 + random(40), 10.0 + random(40));
        FittedPhoto photo;
        if (!Reduce(fitter, file, nullptr, photo)) fitter.Turn("t" + std::to_string(turnedFiles++), nullptr, file, photo);
    }
    // An Adobe marker behind the picture, which told the reader that planes of half the size are RGB's and whole; the marker counts
    // before the first scan only. With it anywhere the file is what it is without.
    const std::string adobe = std::string("\xFF\xEE\0\x0E" "Adobe\0\x64\0\0\0\0\0", 16);
    for (const char* const seed : { "color.jpg", "color444.jpg", "progressive.jpg" }) {
        const std::string file = png_tests::ReadSeed(seed);
        const std::string late = file.substr(0, file.size() - 2) + adobe + "\xFF\xD9";
        std::string plain, out;
        if (!Shrink(file, 11, 7, 1, plain) || !Shrink(late, 11, 7, 1, out) || out != plain) return Fail("a colour model after the picture");
        if (Turn(file, 6, plain) != Turn(late, 6, out) || out != plain) return Fail("a colour model after a picture that is turned");
    }
    // A file of a scan for each component may have more blocks an MCU than one scan may: it is encoded again.
    std::string blocks = ThreeScans(Samples(160, 96), false);
    const size_t frame = blocks.find("\xFF\xC0");
    std::string out;
    if (!Turn(blocks, 3, out)) return Fail("a file of three scans is not turned");
    blocks[frame + 14] = blocks[frame + 17] = '\x22';   // 4:4:4 of 2 x 2 blocks each; its chroma scans are then cut short
    if (Turn(blocks, 3, out)) return Fail("a turned file of twelve blocks an MCU");
    // RGB by the names of the components alone, without a JFIF header.
    std::string named = png_tests::ReadSeed("color444.jpg");
    const size_t jfif = named.find("JFIF"), named_frame = named.find("\xFF\xC0"), scan = named.find("\xFF\xDA");
    named[jfif] = 'X';
    for (int c = 0; c < 3; c++) named[named_frame + 10 + size_t(c) * 3] = named[scan + 5 + size_t(c) * 2] = "RGB"[c];
    if (Shrink(named, 11, 7, 1, out) || Turn(named, 3, out)) return Fail("RGB samples told by their names");
    // A cancelled build gets no photo.
    const std::atomic<bool> cancel{ true };
    PhotoTarget target;
    target.width = target.height = 10;
    target.cancel = &cancel;
    const std::string whole = Samples(160, 96).File(90);
    if (RayoMd::Raster::ShrinkPhoto(Bytes(whole), whole.size(), target, out) || RayoMd::Raster::TurnPhoto(Bytes(whole), whole.size(), target, out)) return Fail("a cancelled photo");
    // Coefficients past what the caller has room for, which a sequential file that is reduced does not need.
    target.cancel = nullptr;
    target.coefficientBytes = 1000;
    const std::string progressive = png_tests::ReadSeed("progressive.jpg");
    if (!RayoMd::Raster::ShrinkPhoto(Bytes(whole), whole.size(), target, out) || RayoMd::Raster::TurnPhoto(Bytes(whole), whole.size(), target, out) ||
        RayoMd::Raster::ShrinkPhoto(Bytes(progressive), progressive.size(), target, out)) {
        return Fail("a limit on coefficients");
    }
    return true;
}

// A document's photos, turned and at several sizes, in builds one after the other: helper threads, the process's cache of
// images, a session's kept layout and another option in between change no byte.
bool CheckBuilds() {
    const std::filesystem::path folder = epub_tests::TempFolder();
    const auto put = [&folder](const char* name, const std::string& bytes) { std::ofstream(folder / name, std::ios::binary) << bytes; };
    put("one.jpg", Samples(1200, 900).File(92, false, Exif(6, true)));
    put("two.jpg", Samples(1000, 1300).File(92));
    put("three.jpg", Samples(900, 1200).File(92, true, Exif(3, false)));
    put("four.jpg", Samples(1201, 803).File(92, false, Exif(8, false)));
    const std::string markdown = "# Photos\n\n![One](one.jpg)\n\nText.\n\n<img src=\"two.jpg\" width=\"200\">\n\n![Two](two.jpg)\n\n![Three](three.jpg)\n\n"
        "![Four](four.jpg)\n\n> ![One](one.jpg)\n\n![Missing](five.jpg)\n";
    TinyPdf::PdfOptions options;
    options.sourcePath = (folder / "note.md").string();
    TinyPdf::BuildSession session;
    std::string first[2];
    for (const int round : { 0, 1, 2 }) {
        for (const int reduced : { 0, 1 }) {
            options.imageDpi = reduced != 0 ? 96 : 0;
            std::string pdf, kept, docx;
            const TinyPdf::BuildResult result = TinyPdf::BuildPdf(markdown, options, pdf);
            if (!result.Ok() || result.failedImages != 1) return Fail("a document of photos");
            if (!session.Build(markdown, options, kept).Ok() || !session.Build(markdown + "\nMore.\n", options, docx).Ok() ||
                !session.Build(markdown, options, docx).Ok() || kept != pdf || docx != pdf) {
                return Fail("a session's photos");
            }
            if (round == 0) first[reduced] = pdf;
            if (pdf != first[reduced]) return Fail("the same document in build " + std::to_string(round));
        }
    }
    std::error_code ignored;
    std::filesystem::remove_all(folder, ignored);
    return first[1].size() < first[0].size() || Fail("photos at 96 pixels an inch take " + std::to_string(first[1].size()) + " of " + std::to_string(first[0].size()) + " bytes");
}

// What a build writes depends on its document and options alone: two builds after each other in one process, each of every
// pair of documents, formats and options, with and without a folder of kept photos, against each built where nothing is
// kept. The documents: more photos than a build may decode, with one whose reduced photo would be larger than the file;
// a PNG and a photo at two sizes; a theme's logo that the document shows too.
bool CheckPairs() {
    namespace fs = std::filesystem;
    struct Variant { int document; int dpi; int format; };   // 0 PDF, 1 DOCX, 2 HTML
    static constexpr Variant kVariants[] = { { 0, 0, 0 }, { 0, 96, 0 }, { 1, 0, 0 }, { 1, 96, 0 }, { 2, 0, 0 }, { 2, 96, 0 }, { 0, 96, 1 }, { 2, 0, 1 }, { 0, 0, 1 }, { 1, 96, 1 }, { 1, 96, 2 } };
    constexpr size_t kCount = std::size(kVariants);
    static const char* const kDocuments[] = {
        "![A](a.jpg)\n\n![Flat](flat.jpg)\n\n![B](b.jpg)\n\n![C](c.jpg)\n\n![A](a.jpg)\n\n<img src=\"a.jpg\" width=\"70\">\n\n<img src=\"b.jpg\" width=\"70\">\n\n<img src=\"c.jpg\" width=\"70\">\n",
        "<img src=\"clear.png\" width=\"60\">\n\n<img src=\"clear.png\" width=\"120\">\n\n![P](clear.png)\n\n<img src=\"a.jpg\" width=\"60\">\n\n![A](a.jpg)\n\n<img src=\"a.jpg\" width=\"60\">\n",
        "# Logo\n\n![Logo](logo.jpg)\n\n![B](b.jpg)\n" };
    std::vector<std::pair<std::string, std::string>> files = { { "a.jpg", Samples(400, 300).File(90, false, Exif(6, true)) }, { "b.jpg", Samples(420, 300).File(90) },
        { "c.jpg", Samples(300, 410).File(90, false, Exif(8, false)) }, { "flat.jpg", Samples(400, 304).File(2, false, Exif(6, false)) },
        { "logo.jpg", Samples(480, 320).File(92, false, Exif(3, true)) } };
    Image clear;
    clear.width = 400;
    clear.height = 300;
    clear.opaque = false;
    for (uint32_t i = 0; i < 400 * 300; i++) clear.pixels.push_back(RayoMd::Raster::PackArgb(uint8_t(i % 251), 0, uint8_t(i % 251 / 2), 0));
    std::string png;
    if (!TinyPdf::Internal::EncodePngPixels(clear, png)) return Fail("a PNG of the test's");
    files.emplace_back("clear.png", png);
    const auto fresh = [&files] {
        const fs::path folder = epub_tests::TempFolder();
        for (const auto& [name, bytes] : files) std::ofstream(folder / name, std::ios::binary) << bytes;
        return folder;
    };
    const auto build = [](const fs::path& folder, const Variant& variant, const std::string& kept) {
        TinyPdf::PdfOptions options;
        options.sourcePath = (folder / "note.md").string();
        options.pageSize = { 260.0, 360.0 };
        options.imageDpi = variant.dpi;
        options.imageCacheDirectory = kept;
        if (variant.document == 2) {
            options.theme.logoPath = (folder / "logo.jpg").string();
            options.theme.headerLeft = "{logo}";
        }
        std::string out;
        const std::string markdown = kDocuments[variant.document];
        const TinyPdf::BuildResult result = variant.format == 0 ? TinyPdf::BuildPdf(markdown, options, out)
            : variant.format == 1 ? TinyPdf::BuildDocx(markdown, options, out) : TinyPdf::BuildHtml(markdown, options, out);
        return result.Ok() && result.failedImages == 0 ? out : std::string();
    };
    const uint64_t before = PhotoFitter::SetMaxPixels(400 * 300 + 420 * 300 + 100);   // for the second sizes of a.jpg and b.jpg, not of c.jpg
    std::error_code ignored;
    std::string problem;
    std::string alone[kCount];
    for (size_t i = 0; i < kCount; i++) {
        const fs::path folder = fresh();
        alone[i] = build(folder, kVariants[i], {});
        if (alone[i].empty()) problem = "variant " + std::to_string(i) + " is not built";
        fs::remove_all(folder, ignored);
    }
    if (alone[1] == alone[0] || alone[3].size() >= alone[2].size() || alone[5].size() >= alone[4].size()) problem = "reduced photos make no smaller file";
    for (size_t pair = 0; pair < kCount * kCount * 2 && problem.empty(); pair++) {
        const size_t one = pair / 2 / kCount, two = pair / 2 % kCount;
        const fs::path folder = fresh();
        const std::string kept = pair % 2 != 0 ? (folder / "kept").string() : std::string();
        if (build(folder, kVariants[one], kept) != alone[one] || build(folder, kVariants[two], kept) != alone[two] || build(folder, kVariants[one], kept) != alone[one]) {
            problem = "variants " + std::to_string(one) + " and " + std::to_string(two) + (kept.empty() ? "" : " with kept photos") + " change each other's output";
        }
        fs::remove_all(folder, ignored);
    }
    PhotoFitter::SetMaxPixels(before);
    return problem.empty() || Fail(problem);
}

// An album in a build that may decode nothing past what its files' bytes stand for: every photo is upright, or reduced. One
// that claims more, and a second size, are charged: they stay as their files are, and are counted.
bool CheckAlbum() {
    const uint64_t before = PhotoFitter::SetMaxPixels(0);
    TinyPdf::PdfOptions options;
    options.pageSize = { 260.0, 360.0 };
    const std::filesystem::path folder = epub_tests::TempFolder();
    options.sourcePath = (folder / "note.md").string();
    std::string album;
    constexpr int kPhotos = 40;
    for (int i = 0; i < kPhotos; i++) {
        const std::string name = "p" + std::to_string(i) + ".jpg";
        // Half with edges that are whole blocks.
        std::ofstream(folder / name, std::ios::binary) << Samples(i % 2 != 0 ? 400 : 390, 304 + i % 3).File(60 + i, false, Exif(6 + i % 2 * 2, true));
        album += "![P](" + name + ")\n\n";
    }
    std::string problem, docx, html, plain;
    TinyPdf::BuildResult result = TinyPdf::BuildDocx(album, options, docx);
    if (!result.Ok() || result.photosLeft != 0 || result.failedImages != 0) problem = std::to_string(result.photosLeft) + " photos of an album stay on their side";
    TinyPdf::BuildHtml(album, options, plain);
    options.imageDpi = 96;
    result = TinyPdf::BuildHtml(album, options, html);
    if (!result.Ok() || result.photosLeft != 0 || html.size() * 10 > plain.size() * 9) problem = std::to_string(result.photosLeft) + " photos of an album stay whole";
    result = TinyPdf::BuildDocx("<img src=\"p1.jpg\" width=\"60\">\n\n<img src=\"p1.jpg\" width=\"100\">\n", options, docx);
    if (!result.Ok() || result.photosLeft == 0) problem = "a photo is decoded twice for nothing";
    std::ofstream(folder / "p1.jpg", std::ios::binary) << Samples(2000, 1300).File(1, true, Exif(6, true));
    result = TinyPdf::BuildDocx("![P](p1.jpg)\n", options, docx);
    if (!result.Ok() || result.photosLeft != 1) problem = "a photo neither reduced nor turned is counted " + std::to_string(result.photosLeft) + " times";
    options.imageDpi = 0;
    std::ofstream(folder / "p1.jpg", std::ios::binary) << Samples(2400, 1600).File(1, true, Exif(6, true));
    result = TinyPdf::BuildDocx("![P](p1.jpg)\n", options, docx);
    if (!result.Ok() || result.photosLeft != 1 || result.failedImages != 0) problem = "a photo of more pixels than its bytes hold: " + std::to_string(result.photosLeft);
    PhotoFitter::SetMaxPixels(before);

    // A PPTX reads the sizes of its photos alone: 2^30 pixels are no bound of an album's.
    std::string deck;
    for (int i = 0; i < 6; i++) {
        std::string vast = Samples(64, 48).File(60 + i, false, "");
        vast.replace(vast.find("\xFF\xC0") + 5, 4, std::string("\x3E\x80\x3E\x80", 4));   // 16,000 pixels a side
        std::ofstream(folder / ("v" + std::to_string(i) + ".jpg"), std::ios::binary) << vast;
        deck += "![P](v" + std::to_string(i) + ".jpg)\n\n";
    }
    std::string pptx;
    result = TinyPdf::BuildPptx(deck, options, pptx);
    if (!result.Ok() || result.failedImages != 0) problem = std::to_string(result.failedImages) + " photos of an album are not in a PPTX";

    // One small photo at forty sizes takes at most what two of its files do and one more.
    std::string sizes;
    for (int width = 40; width < 200; width += 4) sizes += "<img src=\"p2.jpg\" width=\"" + std::to_string(width) + "\">\n\n";
    std::string whole, many;
    TinyPdf::BuildPdf(sizes, options, whole);
    options.imageDpi = 96;
    TinyPdf::BuildPdf(sizes, options, many);
    const size_t file = std::filesystem::file_size(folder / "p2.jpg");
    if (many.size() > whole.size() + file * 2 + 40 * 600) problem = "a photo at forty sizes: " + std::to_string(whole.size()) + " bytes whole, " + std::to_string(many.size()) + " reduced";
    std::error_code ignored;
    std::filesystem::remove_all(folder, ignored);

    // Encoded again to be turned, a photo keeps its file's divisors and about its size.
    TinyPdf::PdfOptions plainly;
    PhotoFitter fitter(plainly);
    for (const int quality : { 30, 60, 80, 92, 100 }) {
        const std::string coarse = Samples(810, 603).File(quality, false, Exif(6, true));
        FittedPhoto photo;
        if (!fitter.Turn("q" + std::to_string(quality), nullptr, coarse, photo) || photo.bytes.size() > coarse.size() * 21 / 20) {
            problem = "a photo of quality " + std::to_string(quality) + ", " + std::to_string(coarse.size()) + " bytes, takes " + std::to_string(photo.bytes.size()) + " turned";
        }
    }
    return problem.empty() || Fail(problem);
}

bool CheckPhotos() {
    return CheckEncoder() && CheckTurns() && CheckOrientations() && CheckSizes() && CheckVectors() && CheckKernels() && CheckShrink() && CheckDense() && CheckHostile() && CheckBuilds() && CheckPairs() && CheckAlbum();
}

} // namespace photo_tests
