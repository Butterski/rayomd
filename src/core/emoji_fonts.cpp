// SPDX-License-Identifier: Apache-2.0

#include "emoji_fonts.h"

#include "../common/text_utils.h"
#include "../common/thread_object.h"
#include "flate.h"
#include "png_codec.h"

#include <algorithm>
#include <mutex>

namespace TinyPdf::Internal {

using RayoMd::Raster::Matrix;
using RayoMd::Raster::Path;
using RayoMd::Raster::PathView;
using RayoMd::Raster::PointF;
using RayoMd::Raster::Verb;

namespace {

// What names an object of its glyph by its place among them, or the resources all glyphs share.
struct Part {
    static constexpr int kNone = -1, kResources = -2;
    std::string text;                   // up to the reference
    int object = kNone;
    std::string rest;
};

} // namespace

// A glyph as objects of a PDF, whatever their numbers are.
struct EmojiObjects {
    std::string content;                // the stream of the glyph
    std::vector<Part> objects;          // what that draws
    std::vector<Part> names[3];         // and the entries of the resources it draws them by, of kKinds
};

namespace {

enum Kind : size_t { kShading, kState, kXObject };
constexpr const char* kKinds[3] = { "/Shading << ", "/ExtGState << ", "/XObject << " };

void Append(std::string& out, std::initializer_list<std::string_view> texts) {
    for (const std::string_view text : texts) out.append(text);
}

// `value` with up to `places` decimals and a blank after it.
void AppendNumber(std::string& out, double value, int places = 2) {
    static constexpr double kPowers[] = { 1, 10, 100, 1000, 10000, 100000 };
    const double scaled = std::clamp(value * kPowers[places], -1e15, 1e15);
    int64_t units = static_cast<int64_t>(scaled < 0 ? scaled - 0.5 : scaled + 0.5);
    char digits[32];
    char* first = digits + sizeof(digits);
    *--first = ' ';
    const bool negative = units < 0;
    if (negative) units = -units;
    for (; places > 0 && units % 10 == 0; places--) units /= 10;
    if (places > 0) {
        for (; places > 0; places--, units /= 10) *--first = static_cast<char>('0' + units % 10);
        *--first = '.';
    }
    do *--first = static_cast<char>('0' + units % 10); while ((units /= 10) != 0);
    if (negative) *--first = '-';
    out.append(first, static_cast<size_t>(digits + sizeof(digits) - first));
}

void AppendNumbers(std::string& out, std::initializer_list<double> values, int places = 2) {
    for (const double value : values) AppendNumber(out, value, places);
}

void AppendHex(std::string& out, uint32_t value, int digits) {
    while (digits-- > 0) out += "0123456789ABCDEF"[value >> (digits * 4) & 15];
}

// " ... >> stream ... endstream" behind the entries of a stream's dictionary.
std::string StreamRest(std::string_view data, bool compress = true) {
    std::string out;
    if (!compress) {
        out = " /Length ";
        AppendNumber(out, static_cast<double>(data.size()));
        Append(out, { ">>\nstream\n", data, "\nendstream" });
        return out;
    }
    RAYOMD_THREAD_OBJECT(RayoMd::Flate::Scratch, scratch);
    std::string packed(RayoMd::Flate::ZlibBound(data.size()), '\0');
    packed.resize(RayoMd::Flate::ZlibCompress(data, reinterpret_cast<uint8_t*>(&packed[0]), scratch));
    out = " /Filter /FlateDecode";
    return out + StreamRest(packed, false);
}

// Writes a glyph's paint as operators in the font's units. Paths are written where they are seen, so every group has the
// box of the glyph: some viewers lose what is in a group with a much larger one.
class OperatorSink final : public PaintSink {
public:
    OperatorSink(uint16_t glyph, const ColorFont::Glyph& look, EmojiObjects& objects) : objects_(objects), suffix_(std::to_string(glyph) + '_') {
        AppendNumbers(box_, { look.left - 1.0, look.bottom - 1.0, look.right + 1.0, look.top + 1.0 }, 0);
        AppendNumbers(all_, { look.left - 1.0, look.bottom - 1.0, look.right - look.left + 2.0, look.top - look.bottom + 2.0 }, 0);
        all_ += "re ";
        contents_.emplace_back();
    }

    void PushClip(const Path& path, const Matrix& m) override { clips_.push_back(PathOf(path, m)); }
    void PopClip() override { clips_.pop_back(); }

    void Fill(const Brush& brush, const Matrix& m) override {
        std::string& out = contents_.back();
        if (brush.kind == Brush::Kind::Solid) {
            // Where nothing clips, a side of a blend, the glyph's box is filled.
            const size_t clips = clips_.size() - first_;
            const bool saved = clips > 1 || brush.color.alpha < 1.0f;
            if (saved) out += "q ";
            if (brush.color.alpha < 1.0f) SetState(out, Alpha(brush.color.alpha));
            AppendColor(out, brush.color);
            out += "rg ";
            if (clips > 0) AppendClips(out, clips_.size() - 1);
            Append(out, { clips > 0 ? clips_.back() : all_, saved ? "f Q\n" : "f\n" });
            return;
        }
        out += "q ";
        AppendClips(out, clips_.size());
        std::string place;
        AppendNumbers(place, { m.a, m.b, m.c, m.d }, 5);
        AppendNumbers(place, { m.e, m.f });
        place += "cm ";
        const float alpha = brush.stops.front().color.alpha;
        const bool even = std::all_of(brush.stops.begin(), brush.stops.end(), [alpha](const PaintStop& stop) { return stop.color.alpha == alpha; });
        if (!even) {
            // How opaque the colours are is a picture of its own, in grey.
            std::string mask = place;
            AppendShading(mask, brush, true);
            SetState(out, { "<< /SMask << /S /Luminosity /G ", AddForm(mask, "/DeviceGray"), " >> >>" });
        } else if (alpha < 1.0f) {
            SetState(out, Alpha(alpha));
        }
        out += place;
        AppendShading(out, brush, false);
        out += "Q\n";
    }

    void BeginBlend() override {
        outer_.push_back(first_);
        first_ = clips_.size();
        contents_.emplace_back();
    }
    void BlendSource() override { contents_.emplace_back(); }
    void EndBlend(PaintBlend blend) override {
        // Each side is a group: a soft mask takes the place of the one there was, but within a group there is none.
        const int above = AddForm(contents_.back(), "/DeviceRGB");
        contents_.pop_back();
        const int below = AddForm(contents_.back(), "/DeviceRGB");
        contents_.pop_back();
        first_ = outer_.back();
        outer_.pop_back();
        std::string& out = contents_.back();
        out += "q ";
        AppendClips(out, clips_.size());
        if (blend == PaintBlend::In) SetState(out, { "<< /SMask << /S /Alpha /G ", below, " >> >>" });
        else Draw(out, below);
        if (blend == PaintBlend::SoftLight) SetState(out, { "<< /BM /SoftLight >>", Part::kNone, {} });
        Draw(out, above);
        out += "Q\n";
    }

    std::string& Content() { return contents_.front(); }

private:
    static std::string PathOf(const Path& path, const Matrix& m) {
        std::string out;
        const PathView<PointF> points = path.Points();
        const auto put = [&out](double x, double y) { AppendNumbers(out, { x, y }, 1); };
        PointF pen;
        size_t next = 0;
        for (const Verb verb : path.Verbs()) {
            if (verb == Verb::Close) {
                out += "h ";
                continue;
            }
            const PointF from = pen;
            if (verb == Verb::QuadTo) {
                const PointF control = m.Apply(points[next++]);
                pen = m.Apply(points[next++]);
                put(from.x + (control.x - from.x) * 2.0 / 3.0, from.y + (control.y - from.y) * 2.0 / 3.0);
                put(pen.x + (control.x - pen.x) * 2.0 / 3.0, pen.y + (control.y - pen.y) * 2.0 / 3.0);
            } else {
                pen = m.Apply(points[next++]);      // TrueType outlines have no cubic curves
            }
            put(pen.x, pen.y);
            out += verb == Verb::MoveTo ? "m " : verb == Verb::LineTo ? "l " : "c ";
        }
        return out;
    }

    // The clips up to `end` of the group being written.
    void AppendClips(std::string& out, size_t end) const {
        for (size_t index = first_; index < end; index++) Append(out, { clips_[index], "W n " });
    }

    static void AppendColor(std::string& out, const PaintColor& color) { AppendNumbers(out, { color.red, color.green, color.blue }, 3); }

    static Part Alpha(float alpha) {
        Part state;
        state.text = "<< /ca ";
        AppendNumber(state.text, alpha, 3);
        state.text += ">>";
        return state;
    }

    // Names `entry` in the resources, as what is alike is named already, and writes the name.
    void AppendName(std::string& out, Kind kind, Part entry) {
        std::vector<Part>& names = objects_.names[kind];
        size_t index = 0;
        while (index < names.size() && (names[index].text != entry.text || names[index].object != entry.object || names[index].rest != entry.rest)) index++;
        if (index == names.size()) names.push_back(std::move(entry));
        Append(out, { "/", suffix_, std::to_string(index), " " });
    }
    void SetState(std::string& out, Part state) {
        AppendName(out, kState, std::move(state));
        out += "gs ";
    }
    void Draw(std::string& out, int form) {
        AppendName(out, kXObject, { {}, form, {} });
        out += "Do ";
    }
    int AddForm(const std::string& content, const char* space) {
        Part form;
        Append(form.text, { "<< /Type /XObject /Subtype /Form /BBox [", box_, "] /Group << /S /Transparency /CS ", space, " >> /Resources " });
        form.object = Part::kResources;
        form.rest = StreamRest(content);
        objects_.objects.push_back(std::move(form));
        return static_cast<int>(objects_.objects.size()) - 1;
    }

    // Paints the colours of a gradient, or with `alpha` how opaque they are as greys.
    void AppendShading(std::string& out, const Brush& brush, bool alpha) {
        Part shading;
        std::string& text = shading.text;
        const bool radial = brush.kind == Brush::Kind::Radial;
        Append(text, { "<< /ShadingType ", radial ? "3" : "2", " /Extend [true true] /ColorSpace ", alpha ? "/DeviceGray" : "/DeviceRGB", " /Coords [" });
        if (radial) AppendNumbers(text, { brush.x0, brush.y0, brush.r0, brush.x1, brush.y1, brush.r1 });
        else AppendNumbers(text, { brush.x0, brush.y0, brush.x1, brush.y1 });
        const auto color = [alpha](std::string& to, const PaintColor& of) {
            if (alpha) AppendNumber(to, of.alpha, 3);
            else AppendColor(to, of);
        };
        // Straight pieces between the stops, one for each two that are apart when written; before the first and behind the
        // last the colour stays.
        std::string functions, bounds, encode;
        const auto piece = [&](const PaintColor& from, const PaintColor& to, double end) {
            functions += "<< /FunctionType 2 /Domain [0 1] /N 1 /C0 [";
            color(functions, from);
            functions += "] /C1 [";
            color(functions, to);
            functions += "] >> ";
            encode += "0 1 ";
            if (end < 1.0) AppendNumber(bounds, end, 4);
        };
        constexpr double kApart = 0.0002;
        double reached = 0.0;
        const PaintStop* last = &brush.stops.front();
        if (last->offset > kApart) {
            reached = std::min<double>(last->offset, 1.0);
            piece(last->color, last->color, reached);
        }
        for (const PaintStop& stop : brush.stops) {
            const double end = std::min<double>(stop.offset, 1.0);
            if (end > reached + kApart) {
                piece(last->color, stop.color, end > 1.0 - kApart ? 1.0 : end);
                reached = end;
            }
            last = &stop;
        }
        if (reached <= 1.0 - kApart) piece(last->color, last->color, 1.0);
        Append(text, { "] /Function << /FunctionType 3 /Domain [0 1] /Functions [", functions, "] /Bounds [", bounds, "] /Encode [", encode, "] >> >>" });
        AppendName(out, kShading, std::move(shading));
        out += "sh ";
    }

    EmojiObjects& objects_;
    const std::string suffix_;
    std::string box_, all_;                 // around the glyph, as a box and as a path
    std::vector<std::string> contents_;     // of the glyph, and of each blend's sides
    std::vector<std::string> clips_;        // their paths
    size_t first_ = 0;                      // of the clips, those of the group being written
    std::vector<size_t> outer_;
};

uint32_t Be32(std::string_view text, size_t at) {
    uint32_t value = 0;
    for (size_t index = 0; index < 4; index++) value = value << 8 | static_cast<unsigned char>(text[at + index]);
    return value;
}

// The entries of an image's dictionary, and the data, of a PNG in palette colours: a PDF reads its rows as they lie in the file.
bool TakePalette(std::string_view png, std::string& entries, std::string& data) {
    const unsigned depth = static_cast<unsigned char>(png[24]);
    if (png[25] != 3 || png[28] != 0 || depth > 8) return false;
    std::string_view palette;
    for (size_t at = 33; png.size() - at >= 12;) {
        const uint32_t size = Be32(png, at);
        if (size > png.size() - at - 12) return false;
        const std::string_view kind = png.substr(at + 4, 4), chunk = png.substr(at + 8, size);
        if (kind == "PLTE") palette = chunk;
        else if (kind == "IDAT") data += chunk;
        at += size_t(size) + 12;
    }
    if (palette.empty() || palette.size() > 768 || palette.size() % 3 != 0) return false;
    entries += " /ColorSpace [/Indexed /DeviceRGB ";
    AppendNumber(entries, static_cast<double>(palette.size() / 3 - 1));
    entries += '<';
    for (const char byte : palette) AppendHex(entries, static_cast<unsigned char>(byte), 2);
    entries += ">] /BitsPerComponent ";
    AppendNumber(entries, depth);
    entries += "/DecodeParms << /Predictor 15 /BitsPerComponent ";
    AppendNumber(entries, depth);
    entries += "/Columns ";
    AppendNumber(entries, Be32(png, 16));
    entries += ">>";
    return true;
}

// A strike, its pixels `decoded` or still to be, as an image and its mask; false for a PNG that cannot be read.
bool AddPicture(uint16_t glyph, const ColorFont::Glyph& look, const RayoMd::Raster::Image* decoded, EmojiObjects& objects) {
    RayoMd::Raster::Image own;
    uint64_t budget = uint64_t(1) << 24;
    if (decoded == nullptr && !DecodePng(look.png, own, budget)) return false;
    const RayoMd::Raster::Image& image = decoded != nullptr ? *decoded : own;
    std::string size = "<< /Type /XObject /Subtype /Image /Width ";
    AppendNumber(size, image.width);
    size += "/Height ";
    AppendNumber(size, image.height);
    std::string alpha(image.pixels.size(), '\0');
    for (size_t at = 0; at < alpha.size(); at++) alpha[at] = static_cast<char>(image.pixels[at] >> 24);
    Part mask;
    mask.text = size + "/ColorSpace /DeviceGray /BitsPerComponent 8" + StreamRest(alpha);
    objects.objects.push_back(std::move(mask));

    Part picture;
    picture.text = size;
    std::string data;
    const bool taken = TakePalette(look.png, picture.text, data);
    if (!taken) {
        picture.text = size + "/ColorSpace /DeviceRGB /BitsPerComponent 8";
        data.clear();
        data.reserve(image.pixels.size() * 3);
        for (const uint32_t pixel : image.pixels) {
            const uint32_t opaque = std::max(pixel >> 24, 1u);
            for (const int shift : { 16, 8, 0 }) data += static_cast<char>(std::min(255u, ((pixel >> shift & 255) * 255 + opaque / 2) / opaque));
        }
    }
    picture.text += " /SMask ";
    picture.object = 0;
    picture.rest = taken ? " /Filter /FlateDecode" + StreamRest(data, false) : StreamRest(data);
    objects.objects.push_back(std::move(picture));
    objects.names[kXObject].push_back({ {}, 1, {} });
    objects.content += "q ";
    AppendNumbers(objects.content, { look.right - look.left, 0, 0, look.top - look.bottom, look.left, look.bottom });
    Append(objects.content, { "cm /", std::to_string(glyph), "_0 Do Q" });
    return true;
}

std::shared_ptr<const EmojiObjects> ObjectsOf(const ColorFont& font, uint16_t glyph) {
    const ColorFont::Glyph& look = font.Look(glyph);
    static std::mutex mutex;
    static size_t kept = 0;
    std::shared_ptr<const RayoMd::Raster::Image> picture;
    {
        const std::lock_guard<std::mutex> lock(mutex);
        if (look.objects != nullptr) return look.objects;
        picture = std::move(look.picture);
    }
    const auto objects = std::make_shared<EmojiObjects>();
    AppendNumber(objects->content, font.Advance(glyph));
    objects->content += "0 d0\n";
    if (look.png.empty()) {
        OperatorSink sink(glyph, look, *objects);
        font.Paint(glyph, sink);
        objects->content += sink.Content();
    } else {
        AddPicture(glyph, look, picture.get(), *objects);
    }
    objects->content = "<<" + StreamRest(objects->content);
    size_t size = objects->content.size();
    for (const Part& part : objects->objects) size += part.text.size() + part.rest.size();
    constexpr size_t kMaxKept = size_t(8) << 20;
    const std::lock_guard<std::mutex> lock(mutex);
    if (look.objects == nullptr && kept + size <= kMaxKept) {
        kept += size;
        look.objects = objects;
    }
    return objects;
}

void AppendReference(std::string& out, const Part& part, int first, int resources) {
    out += part.text;
    if (part.object != Part::kNone) Append(out, { std::to_string(part.object == Part::kResources ? resources : first + part.object), " 0 R" });
    out += part.rest;
}

} // namespace

EmojiFonts MakeEmojiFonts(const EmojiSet& emoji, int first) {
    EmojiFonts made;
    const ColorFont& font = emoji.Font();
    const std::vector<uint32_t>& shown = emoji.Shown();
    const auto next = [&] { return first + static_cast<int>(made.objects.size()); };
    made.objects.emplace_back();        // the resources, `first`
    std::string resources[3];
    std::vector<int> contents;
    for (const uint32_t index : shown) {
        const uint16_t glyph = emoji.Glyphs()[index].glyph;
        const std::shared_ptr<const EmojiObjects> objects = ObjectsOf(font, glyph);
        const int base = next();
        for (const Part& part : objects->objects) AppendReference(made.objects.emplace_back(), part, base, first);
        for (size_t kind = 0; kind < 3; kind++) {
            for (size_t name = 0; name < objects->names[kind].size(); name++) {
                Append(resources[kind], { "/", std::to_string(glyph), "_", std::to_string(name), " " });
                AppendReference(resources[kind], objects->names[kind][name], base, first);
                resources[kind] += '\n';
            }
        }
        contents.push_back(next());
        made.objects.push_back(objects->content);
    }
    made.objects[0] = "<< ";
    for (size_t kind = 0; kind < 3; kind++) {
        if (!resources[kind].empty()) Append(made.objects[0], { kKinds[kind], resources[kind], ">> " });
    }
    made.objects[0] += ">>";

    const int unitsPerEm = font.UnitsPerEm();
    // poppler takes the size of a Type 3 font's text from the width of its glyph "m", and without one tears such text out of
    // its line: an empty one, as wide as it thinks usual, is the last of each font, for no code that is used.
    const double usual = unitsPerEm * 0.6;
    const int blank = next();
    std::string empty;
    AppendNumber(empty, usual);
    made.objects.push_back("<<" + StreamRest(empty + "0 d0", false));
    for (size_t begin = 0; begin < shown.size(); begin += EmojiSet::kCodes) {
        const size_t count = std::min<size_t>(EmojiSet::kCodes, shown.size() - begin);
        std::string widths, names, glyphs, map;
        double box[4] = { 0, 0, 0, 0 };
        for (size_t code = 0; code < count; code++) {
            const EmojiSet::Shape& shape = emoji.Glyphs()[shown[begin + code]];
            const ColorFont::Glyph& look = font.Look(shape.glyph);
            box[0] = std::min<double>(box[0], look.left);
            box[1] = std::min<double>(box[1], look.bottom);
            box[2] = std::max<double>(box[2], look.right);
            box[3] = std::max<double>(box[3], look.top);
            AppendNumber(widths, font.Advance(shape.glyph));
            const std::string name = "/e" + std::to_string(code);
            names += name;
            Append(glyphs, { name, " ", std::to_string(contents[begin + code]), " 0 R " });
            if (code % 100 == 0) {
                if (code != 0) map += "endbfchar\n";
                Append(map, { std::to_string(std::min<size_t>(100, count - code)), " beginbfchar\n" });
            }
            map += '<';
            AppendHex(map, static_cast<uint32_t>(code), 2);
            map += "> <";
            // A further glyph of an emoji that the font shows as several stands for nothing more.
            const std::string_view text = shape.text.empty() ? std::string_view("\xE2\x80\x8B") : std::string_view(shape.text);
            for (size_t at = 0; at < text.size();) {
                uint32_t c = 0;
                size_t length = 1;
                if (!RayoMd::Text::DecodeUtf8(text, at, c, length)) c = static_cast<unsigned char>(text[at]);    // ASCII
                at += std::max<size_t>(length, 1);
                if (c > 0xFFFF) AppendHex(map, 0xD800 + ((c - 0x10000) >> 10), 4);
                AppendHex(map, c > 0xFFFF ? 0xDC00 + ((c - 0x10000) & 0x3FF) : c, 4);
            }
            map += ">\n";
        }
        std::string body = "<< /Type /Font /Subtype /Type3 /FontBBox [";
        AppendNumbers(body, { box[0] - 1, box[1] - 1, box[2] + 1, box[3] + 1 }, 0);
        // 1 / unitsPerEm in ten decimals.
        std::string unit = std::to_string((10000000000 + unitsPerEm / 2) / unitsPerEm);
        unit.insert(0, 10 - unit.size(), '0');
        Append(body, { "] /FontMatrix [0.", unit, " 0 0 0.", unit, " 0 0] /FirstChar 0 /LastChar ", std::to_string(count), " /Widths [", widths });
        AppendNumber(body, usual);
        Append(body, { "] /Encoding << /Type /Encoding /Differences [0 ", names, "/m] >> /CharProcs << ", glyphs, "/m ", std::to_string(blank),
            " 0 R >> /Resources ", std::to_string(first), " 0 R /ToUnicode ", std::to_string(next()), " 0 R >>" });
        made.objects.push_back("<<" + StreamRest("/CIDInit /ProcSet findresource begin\n12 dict begin\nbegincmap\n/CMapName /RayoMDEmoji def\n"
            "/CMapType 2 def\n1 begincodespacerange\n<00> <FF>\nendcodespacerange\n" + map + "endbfchar\nendcmap\nend\nend"));
        made.fonts.push_back(next());
        made.objects.push_back(std::move(body));
    }
    return made;
}

} // namespace TinyPdf::Internal
