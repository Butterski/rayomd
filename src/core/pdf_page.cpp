// SPDX-License-Identifier: Apache-2.0

#include "pdf_page.h"

#include "embeds.h"

#include "../common/text_utils.h"
#include "flate.h"
#include "markdown_parser.h"
#include "pdf_read/document.h"
#include "pdf_read/syntax.h"

#include <algorithm>
#include <charconv>
#include <initializer_list>
#include <iterator>
#include <unordered_map>
#include <utility>
#include <vector>

namespace TinyPdf::Internal {

using RayoPdf::Budget;
using RayoPdf::Document;
using RayoPdf::PdfDictEntry;
using RayoPdf::PdfRect;
using RayoPdf::Account;
using RayoPdf::PdfSpan;
using RayoPdf::PdfValue;
using RayoPdf::StreamStatus;

namespace {

// What reading PDF files may cost (pdf_read/budget.h). All files of a build together: kMostWork and what their bytes bring,
// kMostMemory for their values, and copies of kSpareBytes and twice their bytes, as streams may lie in one another, while an
// honest file has each byte once. A file, over all its pages: about half a second and kMostMemory at most, less for a small
// one, whose bytes can hardly need it, so that it ends soon and leaves enough to the others: its bytes bring all an honest one
// needs, and kLeastWork is to spare. Of 67,877 files, the largest 32 MiB
// (kMaxImageBytes), none took more than 56 units of work and 15 bytes of values for a byte.
constexpr uint64_t kLeastWork = uint64_t(1) << 25;
constexpr uint64_t kWorkForAByte = 64;
constexpr uint64_t kMostWork = uint64_t(1) << 29;
constexpr size_t kLeastMemory = size_t(16) << 20;
constexpr size_t kMemoryForAByte = 32;
constexpr size_t kMostMemory = size_t(256) << 20;
constexpr size_t kSpareBytes = size_t(16) << 20;
// Units of it: an entry of a dictionary, whose key is looked for among many, an item of an array, an object of its own, a
// byte of its text.
constexpr uint64_t kCopiedEntry = 128;
constexpr uint64_t kCopiedItem = 32;
constexpr uint64_t kCopiedObject = 256;
constexpr uint64_t kCopiedByte = 2;
// A byte of operators, one that Balance stops at, and one that is looked at for what PDF/A forbids.
constexpr uint64_t kScannedByte = 1;
constexpr uint64_t kNotedByte = 8;
constexpr uint64_t kArchiveByte = 4;
// Values nest at most this deep; what is deeper is copied as null.
constexpr int kMaxDepth = 64;
constexpr int kMaxAppearances = 10000;
constexpr size_t kMaxMetadataBytes = size_t(1) << 20;

// Whether `word` is one of `words`, which have one blank between them.
bool IsOneOf(std::string_view word, std::string_view words) {
    if (word.empty() || word.find(' ') != std::string_view::npos) return false;
    for (size_t at = words.find(word); at != std::string_view::npos; at = words.find(word, at + 1)) {
        const size_t end = at + word.size();
        if ((at == 0 || words[at - 1] == ' ') && (end == words.size() || words[end] == ' ')) return true;
    }
    return false;
}

// ---------------------------------------------------------------- PDF syntax

void AppendInteger(std::string& out, int64_t value) {
    char digits[24];
    out.append(digits, std::to_chars(digits, digits + sizeof(digits), value).ptr);
}

// With at most ten decimals. Not by std::to_chars(double), whose tables are 200 KB of code nothing else here needs.
void AppendReal(std::string& out, double value) {
    constexpr uint64_t kOne = 10000000000u;
    constexpr int kDecimals = 10;
    if (!(value > -1e15 && value < 1e15)) value = 0.0;
    if (value < 0.0) {
        out += '-';
        value = -value;
    }
    uint64_t whole = static_cast<uint64_t>(value);
    uint64_t fraction = static_cast<uint64_t>((value - static_cast<double>(whole)) * static_cast<double>(kOne) + 0.5);
    if (fraction >= kOne) {
        whole++;
        fraction = 0;
    }
    AppendInteger(out, static_cast<int64_t>(whole));
    if (fraction == 0) return;
    char decimals[kDecimals];
    for (int i = kDecimals; i-- > 0; fraction /= 10) decimals[i] = static_cast<char>('0' + fraction % 10);
    size_t count = kDecimals;
    while (decimals[count - 1] == '0') count--;
    out += '.';
    out.append(decimals, count);
}

void AppendReals(std::string& out, std::initializer_list<double> values) {
    for (const double value : values) {
        AppendReal(out, value);
        out += ' ';
    }
}

void AppendName(std::string& out, std::string_view name) {
    static const char kHex[] = "0123456789ABCDEF";
    out += '/';
    for (const char ch : name) {
        const unsigned char byte = static_cast<unsigned char>(ch);
        if (byte > ' ' && byte < 127 && byte != '#' && !RayoPdf::Syntax::IsDelimiter(byte)) {
            out += ch;
        } else {
            out += '#';
            out += kHex[byte >> 4];
            out += kHex[byte & 15];
        }
    }
}

void AppendString(std::string& out, std::string_view text) {
    out += '(';
    for (const char ch : text) {
        if (ch == '\r') {    // a reader takes a bare one for a line feed
            out += "\\r";
            continue;
        }
        if (ch == '(' || ch == ')' || ch == '\\') out += '\\';
        out += ch;
    }
    out += ')';
}

void AppendReference(std::string& out, int id) {
    AppendInteger(out, id);
    out += " 0 R";
}

// ---------------------------------------------------------------- what is copied

// What a value is for. A value is followed only where it is what its place holds (PdfPageCopier::Belongs).
enum class Role : uint8_t {
    Plain,
    Resources,
    // Dictionaries whose keys the page or a font chose, not the format: a font may be called /F or /AA.
    Fonts, XObjects, GraphicsStates, ColorSpaces, Patterns, Shadings, PropertyLists, Glyphs,
    // What they hold.
    Font, XObject, GraphicsState, ColorSpace, Pattern, Shading, PropertyList, Glyph,
    FontAndSize,    // an array, of a graphics state
    Appearance,     // the picture of an annotation: a form, which some writers do not call one
};

bool HasChosenKeys(Role role) { return role >= Role::Fonts && role <= Role::Glyphs; }

struct Category {
    std::string_view key;
    Role role;
};
constexpr Category kResourceCategories[] = {
    { "Font", Role::Fonts }, { "XObject", Role::XObjects }, { "ExtGState", Role::GraphicsStates },
    { "ColorSpace", Role::ColorSpaces }, { "Pattern", Role::Patterns }, { "Shading", Role::Shadings },
    { "Properties", Role::PropertyLists },
};

// The role of the value under `key` of a dictionary.
Role RoleOf(Role dictionary, std::string_view key) {
    if (HasChosenKeys(dictionary)) {
        return static_cast<Role>(static_cast<int>(dictionary) + static_cast<int>(Role::Font) - static_cast<int>(Role::Fonts));
    }
    if (dictionary == Role::Resources) {
        for (const Category& category : kResourceCategories) if (category.key == key) return category.role;
    }
    if (key == "Resources") return Role::Resources;
    if (key == "CharProcs") return Role::Glyphs;
    if (key == "Colorants") return Role::ColorSpaces;
    return dictionary == Role::GraphicsState && key == "Font" ? Role::FontAndSize : Role::Plain;
}

// Every key of the format that painting a page needs; no other is copied. What leads from a page to an action, a
// script, a link, another file, the document or its structure (/A, /AA, /F, /JS, /Metadata, /Names, /Parent, /StructParents,
// /URI and whatever a later version adds) is therefore left out. So are /OC, as hidden layers are refused and all others
// show; halftones and PostScript, which are for a press; and /CIDSet and /CharSet, which PDF/A-3 wants complete and few writers
// have so.
constexpr std::string_view kPaintingKeys =
    "AIS ActualText Alt Alternate AntiAlias Ascent AvgWidth BBox BC BG BG2 BM Background BaseEncoding BaseFont "
    "BitsPerComponent BitsPerCoordinate BitsPerFlag BitsPerSample BlackIs1 BlackPoint Bounds C0 C1 CA CIDSystemInfo "
    "CIDToGIDMap CMapName CS CapHeight CharProcs ColorSpace ColorTransform Colorants Colors Columns Components Coords D DP DW "
    "DW2 DamagedRowsBeforeError Decode DecodeParms DescendantFonts Descent Differences Domain DotGain E EarlyChange "
    "Encode EncodedByteAlign Encoding EndOfBlock EndOfLine ExtGState Extend FL Filter FirstChar Flags Font FontBBox "
    "FontDescriptor FontFamily FontFile FontFile2 FontFile3 FontMatrix FontName FontStretch FontWeight FormType "
    "Function FunctionType Functions G Gamma Group Height I ImageMask Intent Interpolate ItalicAngle JBIG2Globals K "
    "LC LJ LW Lang LastChar Leading Length1 Length2 Length3 MCID ML Mask Matrix Matte MaxWidth MissingWidth "
    "MixingHints N Name OCGs OP OPM Order Ordering PaintType Panose Pattern PatternType Predictor PrintingOrder "
    "Process Properties RI Range Registry Resources Rows S SA SM SMask SMaskInData Shading ShadingType Size "
    "Solidities StemH StemV Style Subtype Supplement TK TR TR2 TilingType ToUnicode Type UCR UCR2 UseBlackPtComp "
    "UseCMap VerticesPerRow W W2 WMode WhitePoint Width Widths XHeight XObject XStep YStep ca op";

// Objects that are no part of a page's painting, whatever key led to them.
bool IsOfDocument(std::string_view type) {
    return IsOneOf(type, "Page Pages Catalog StructElem StructTreeRoot Action Annot Filespec EmbeddedFile");
}

// ---------------------------------------------------------------- what PDF/A allows

// Colours an sRGB output intent does not explain, and filters that PDF/A forbids or binds to rules not checked here.
bool IsNameOutsideArchive(std::string_view name) {
    return IsOneOf(name, "DeviceCMYK CMYK LZWDecode LZW JPXDecode Crypt");
}

// Whether XMP gives `property` one of the one-character `values`: <pdfaid:part>2</pdfaid:part> or pdfaid:part="2".
bool MetadataSays(std::string_view xmp, std::string_view property, std::string_view values) {
    for (size_t at = xmp.find(property); at != std::string_view::npos; at = xmp.find(property, at + 1)) {
        const size_t after = at + property.size();
        const size_t value = xmp.find_first_not_of("=>\"' \t\r\n", after);
        if (value == std::string_view::npos) return false;
        if (value > after && values.find(xmp[value]) != std::string_view::npos) return true;
    }
    return false;
}

// The position after the string that starts at content[at], npos for one that does not end.
size_t SkipString(std::string_view content, size_t at) {
    int open = 0;
    for (; at < content.size(); at++) {
        if (content[at] == '\\') at++;
        else if (content[at] == '(') open++;
        else if (content[at] == ')' && --open == 0) return at + 1;
    }
    return std::string_view::npos;
}

// A name of a content stream without its '/', its #xx escapes decoded in `storage`.
std::string_view DecodedName(std::string_view name, std::string& storage) {
    if (name.find('#') == std::string_view::npos) return name;
    storage.clear();
    for (size_t i = 0; i < name.size(); i++) {
        const auto digit = [&](size_t at) { return RayoPdf::Syntax::kHexValues.of[static_cast<unsigned char>(name[at])]; };
        if (name[i] == '#' && i + 2 < name.size() && digit(i + 1) >= 0 && digit(i + 2) >= 0) {
            storage += static_cast<char>(digit(i + 1) << 4 | digit(i + 2));
            i += 2;
        } else {
            storage += name[i];
        }
    }
    return storage;
}

// The position after the data of an inline image, whose ID operator ends at `at`: after an EI that stands alone.
size_t SkipInlineImage(std::string_view content, size_t at) {
    const auto white = [&](size_t i) {
        return i >= content.size() || RayoPdf::Syntax::IsWhite(static_cast<unsigned char>(content[i]));
    };
    for (size_t end = content.find("EI", at + 1); end != std::string_view::npos; end = content.find("EI", end + 1)) {
        if (white(end - 1) && white(end + 2)) return end + 2;
    }
    return content.size();
}

// Whether PDF/A allows what a content stream does: no colour in CMYK, no PostScript and no interpolated inline image; with
// tags (`tagged`) no artifacts either, which may not stand inside of the figure the page becomes.
bool IsArchiveContent(std::string_view content, bool tagged) {
    std::string storage;
    bool inImage = false;         // between BI and ID
    bool interpolated = false;    // after its key /I
    size_t at = 0;
    while (at < content.size()) {
        const char ch = content[at];
        if (ch == '(') {
            at = std::min(SkipString(content, at), content.size());
        } else if (ch == '%') {
            at = std::min(content.find_first_of("\r\n", at), content.size());
        } else if (ch == '/' || RayoPdf::Syntax::IsRegular(static_cast<unsigned char>(ch))) {
            const size_t start = at++;
            while (at < content.size() && RayoPdf::Syntax::IsRegular(static_cast<unsigned char>(content[at]))) at++;
            const std::string_view word = content.substr(start, at - start);
            if (word[0] == '/') {
                const std::string_view name = DecodedName(word.substr(1), storage);
                if (IsNameOutsideArchive(name) || (tagged && name == "Artifact")) return false;
                interpolated = inImage && (name == "I" || name == "Interpolate");
                continue;
            }
            // An operator may follow its last number without a blank: "0 0 0 1k".
            const size_t number = std::min(word.find_first_not_of("+-.0123456789"), word.size());
            const std::string_view action = word.substr(number);
            if (IsOneOf(action, "k K PS BX") || (interpolated && word == "true")) return false;
            interpolated = false;
            if (action == "BI") inImage = true;
            if (action == "ID" && inImage) {
                at = SkipInlineImage(content, at);
                inImage = false;
            }
        } else {
            at++;
        }
    }
    return true;
}

// The bytes Balance looks at: what begins a string, a comment, a name, an array or a dictionary, ends one of these, or begins
// one of its operators.
struct NotedBytes {
    bool of[256] = {};
    constexpr NotedBytes() {
        for (const char ch : { '(', '<', '>', '[', ']', '%', '/', 'q', 'Q', 'B', 'E', 'I' }) {
            of[static_cast<unsigned char>(ch)] = true;
        }
    }
};
constexpr NotedBytes kNoted;

// Closes what a content stream leaves open, and blanks what closes something it did not open: on a page viewers pass over
// that, but in a form it could act on the state around it, in our document. Whether anything changed. States, text,
// compatibility sections and marked content are held to this. No operator stands in an array, a dictionary or the head of
// an inline image, so one of theirs is blanked there, whatever a viewer would make of it. It ends with the budget.
bool Balance(std::string& content, Budget& budget) {
    enum Pair { State, Text, Section, Marked, kPairs };
    static constexpr std::string_view kClosing[kPairs] = { "Q", "ET", "EX", "EMC" };
    size_t open[kPairs] = {};
    std::string brackets;    // what closes the arrays and dictionaries that are open, the innermost last
    size_t image = std::string::npos;    // where a BI stands whose ID has not come
    bool changed = false;
    size_t at = 0;
    const auto cut = [&](size_t end) {
        content.resize(end);
        changed = true;
    };
    const auto regular = [&](size_t i) { return RayoPdf::Syntax::IsRegular(static_cast<unsigned char>(content[i])); };
    while (true) {
        const char* const bytes = content.data();
        const size_t size = content.size();
        while (at < size && !kNoted.of[static_cast<unsigned char>(bytes[at])]) at++;
        if (at >= size) break;
        if (!budget.Spend(kNotedByte)) return false;
        const char ch = bytes[at];
        if (ch == '(') {
            const size_t end = SkipString(content, at);
            if (end == std::string::npos) cut(at);
            else at = end;
        } else if (ch == '<' && content.compare(at, 2, "<<") != 0) {
            const size_t end = content.find('>', at);
            if (end == std::string::npos) cut(at);
            else at = end + 1;
        } else if (ch == '%') {
            at = std::min(content.find_first_of("\r\n", at), content.size());
        } else if (ch == '[' || ch == '<') {
            brackets += ch == '[' ? ']' : '>';
            at += ch == '[' ? 1 : 2;
        } else if (ch == ']' || ch == '>') {
            if (!brackets.empty() && brackets.back() == ch && (ch == ']' || content.compare(at, 2, ">>") == 0)) brackets.pop_back();
            at += content.compare(at, 2, ">>") == 0 ? 2 : 1;
        } else {
            const size_t start = at++;
            while (at < size && regular(at)) at++;
            if (ch == '/') continue;
            // An operator begins a word, or follows its last number without a blank: "0 0 0 1k", as above.
            size_t before = start;
            while (before > 0 && std::string_view("+-.0123456789").find(content[before - 1]) != std::string_view::npos) before--;
            if (before > 0 && regular(before - 1)) continue;
            const std::string_view action = std::string_view(content).substr(start, at - start);
            const bool operand = !brackets.empty() || image != std::string::npos;
            if (action == "BI" && !operand) image = start;
            if (action == "ID" && image != std::string::npos) {
                image = std::string::npos;
                brackets.clear();
                at = SkipInlineImage(content, at);
                if (at == content.size() && content.compare(at - 2, 2, "EI") != 0) {
                    content += "\nEI";
                    at = content.size();
                    changed = true;
                }
                continue;
            }
            const int opened = action == "q" ? State : action == "BT" ? Text : action == "BX" ? Section :
                action == "BMC" || action == "BDC" ? Marked : kPairs;
            const int closed = static_cast<int>(std::find(kClosing, kClosing + kPairs, action) - kClosing);
            if (opened == kPairs && closed == kPairs) continue;
            if (operand || (closed != kPairs && open[closed] == 0)) {
                content.replace(start, at - start, at - start, ' ');
                changed = true;
            } else if (closed != kPairs) {
                open[closed]--;
            } else {
                open[opened] = opened == Text ? 1 : open[opened] + 1;    // text does not nest
            }
        }
    }
    if (image != std::string::npos) {
        cut(image);
        brackets.clear();
    }
    std::string closing;
    for (size_t i = brackets.size(); i-- > 0;) closing += brackets[i] == ']' ? " ]" : " >>";
    for (const Pair pair : { Text, Marked, Section, State }) {
        for (size_t i = 0; i < open[pair]; i++) (closing += ' ') += kClosing[pair];
    }
    if (!closing.empty()) content += '\n' + closing;    // on a line of its own, as a comment may stand before it
    return changed || !closing.empty();
}

// By number: of an object of the file, of one in a role, or of a page.
using Numbers = std::unordered_map<uint64_t, int>;

} // namespace

// ---------------------------------------------------------------- the file

struct PdfFile::Impl {
    Impl(std::string&& data, PdfPageRule asked, std::shared_ptr<Account> shared, Budget::Cancelled cancelled)
        : bytes(std::move(data)), rule(asked), account(std::move(shared)),
          budget(std::min(kLeastWork + kWorkForAByte * bytes.size(), kMostWork),
              std::min(kLeastMemory + kMemoryForAByte * bytes.size(), kMostMemory), *account, cancelled) {
        account->work += kWorkForAByte * bytes.size();
        account->copies += 2 * bytes.size();
    }

    const std::string bytes;    // `document` reads them where they lie
    const PdfPageRule rule;
    const std::shared_ptr<Account> account;    // of the build
    Budget budget;
    std::unique_ptr<Document> document;
    Numbers hiddenLayers;    // the optional content groups that are off: kOff, or kOffInViewers
    // The objects of the pages that were looked at and found good, with all they name (PdfPageCopier::NumberOf): of another
    // page they need no second look. 0 for an object no page can need.
    Numbers good;
    // The streams of operators that Balance changes, by where their data begins: they are not copied as they lie.
    Numbers unbalanced;

    static constexpr int kOff = 1;
    static constexpr int kOffInViewers = 2;    // by an automatic state, which not every viewer knows

    void ReadLayers();
    bool DeclaresArchive() const;
    bool IsHiddenLayer(const PdfValue& value);
    bool IsLeftOut(const PdfValue& layer);
    bool HasEmbeddedProgram(const PdfValue& font) const;
};

// The layers the default configuration switches off, also those it has a viewer switch by their /Usage (/AS).
void PdfFile::Impl::ReadLayers() {
    const PdfValue& properties = document->Get(document->Catalog(), "OCProperties");
    const PdfValue& defaults = document->Get(properties, "D");
    const PdfSpan<PdfValue> all = document->Get(properties, "OCGs").Array();
    constexpr size_t kLayerBytes = 64;    // of an entry of hiddenLayers
    const auto add = [&](const PdfSpan<PdfValue>& groups) {
        for (const PdfValue& group : groups) {
            if (group.IsRef() && hiddenLayers.emplace(group.refNum, kOff).second && !budget.Hold(kLayerBytes)) return;
        }
    };
    if (document->Get(defaults, "BaseState").IsName("OFF")) {
        add(all);
        for (const PdfValue& group : document->Get(defaults, "ON").Array()) if (group.IsRef()) hiddenLayers.erase(group.refNum);
    }
    add(document->Get(defaults, "OFF").Array());
    if (document->Get(defaults, "AS").Array().empty()) return;
    for (const PdfValue& group : all) {
        const PdfValue& view = document->Get(document->Get(group, "Usage"), "View");
        if (group.IsRef() && document->Get(view, "ViewState").IsName("OFF")) hiddenLayers.emplace(group.refNum, kOffInViewers);
    }
}

// Whether content of `value`, a layer or a membership in several, may be hidden: the layer is off, or one of the several is.
// What a policy or an expression makes of them is not worked out, but taken as hidden: it can hide what no layer alone does.
// So is an object that only names another, which the format does not know.
bool PdfFile::Impl::IsHiddenLayer(const PdfValue& value) {
    const auto off = [&](const PdfValue& group) {
        return group.IsRef() && (hiddenLayers.count(group.refNum) != 0 || document->Object(group.refNum).IsRef());
    };
    if (off(value)) return true;
    const PdfValue& membership = document->Resolve(value);
    const PdfValue& policy = document->Get(membership, "P");
    if (document->Entry(membership, "VE") != nullptr || policy.IsName("AllOff") || policy.IsName("AnyOff")) return true;
    const PdfValue* const groups = document->Entry(membership, "OCGs");
    if (groups == nullptr) return false;
    const PdfSpan<PdfValue> several = document->Resolve(*groups).Array();
    return !budget.Spend(kCopiedItem * several.size()) || off(*groups) || std::any_of(several.begin(), several.end(), off);
}

// Whether every viewer leaves out a picture or form whose /OC is `layer`: the layer is off, or the policy of its layers says so.
// False where that is not certain; IsHiddenLayer then refuses the page.
bool PdfFile::Impl::IsLeftOut(const PdfValue& layer) {
    const PdfValue& membership = document->Resolve(layer);
    const PdfValue* groups = document->Entry(membership, "OCGs");
    if (document->Entry(membership, "VE") != nullptr) return false;
    const PdfValue& policy = document->Get(membership, "P");
    const PdfValue& several = groups != nullptr ? document->Resolve(*groups) : layer;
    const PdfSpan<PdfValue> listed = several.Array();
    const PdfValue* const first = several.IsArray() ? listed.begin() : groups != nullptr ? groups : &layer;
    const size_t count = several.IsArray() ? listed.size() : 1;
    if (count == 0 || !budget.Spend(kCopiedItem * count)) return false;
    size_t off = 0;
    for (const PdfValue* group = first; group != first + count; group++) {
        if (!group->IsRef() || !document->Object(group->refNum).IsDict()) return false;
        const auto known = hiddenLayers.find(group->refNum);
        if (known == hiddenLayers.end()) continue;
        if (known->second != kOff) return false;
        off++;
    }
    if (groups == nullptr) return off != 0;    // one layer
    if (policy.IsName("AllOff")) return off != count;
    if (policy.IsName("AnyOff")) return off == 0;
    if (policy.IsName("AllOn")) return off != 0;
    return off == count;    // AnyOn
}

// Whether the file's metadata says it is PDF/A-1, -2 or -3. What only a validator could tell of its fonts (their widths,
// glyphs and encodings) is taken on its author's word. PDF/UA asks for a Unicode value of every glyph, which PDF/A
// has at its levels A and U.
bool PdfFile::Impl::DeclaresArchive() const {
    std::string xmp;
    document->StreamData(document->Get(document->Catalog(), "Metadata"), xmp, kMaxMetadataBytes);
    if (!MetadataSays(xmp, "pdfaid:part", "123")) return false;
    return rule != PdfPageRule::ArchiveTagged || MetadataSays(xmp, "pdfaid:conformance", "AU") ||
        MetadataSays(xmp, "pdfuaid:part", "1");
}

bool PdfFile::Impl::HasEmbeddedProgram(const PdfValue& font) const {
    const PdfValue& kind = document->Get(font, "Subtype");
    if (kind.IsName("Type3")) return true;
    const PdfValue* described = &font;
    if (kind.IsName("Type0")) {
        const PdfSpan<PdfValue> descendants = document->Get(font, "DescendantFonts").Array();
        if (descendants.empty()) return false;
        described = &document->Resolve(descendants[0]);
    }
    const PdfValue& descriptor = document->Get(*described, "FontDescriptor");
    for (const std::string_view key : { "FontFile", "FontFile2", "FontFile3" }) {
        if (document->Get(descriptor, key).IsStream()) return true;
    }
    return false;
}

// ---------------------------------------------------------------- the copy of a page

namespace {

// How a page stands when it is shown: its box and what puts it over the unit square.
struct Placement {
    PdfRect box;
    double matrix[6] = {};
    double width = 0.0;    // in points, turned as /Rotate says
    double height = 0.0;
};

bool PlaceOf(const Document& document, int page, Placement& placement) {
    const PdfRect box = document.CropBox(page);
    const double w = box.Width();
    const double h = box.Height();
    if (!(w > 0.01 && h > 0.01 && w < 1e6 && h < 1e6)) return false;
    double unit = 1.0;    // points in a unit of the page
    const bool given = document.Number(document.Get(document.PageDict(page), "UserUnit"), unit);
    if (!given || !(unit > 0.01 && unit < 1000.0)) unit = 1.0;
    const auto set = [&](double a, double b, double c, double d, double e, double f) {
        const double values[6] = { a, b, c, d, e, f };
        std::copy(values, values + 6, placement.matrix);
    };
    const int turned = document.Rotate(page);    // clockwise
    switch (turned) {
    case 90: set(0.0, -1.0 / w, 1.0 / h, 0.0, -box.y0 / h, box.x1 / w); break;
    case 180: set(-1.0 / w, 0.0, 0.0, -1.0 / h, box.x1 / w, box.y1 / h); break;
    case 270: set(0.0, 1.0 / w, -1.0 / h, 0.0, box.y1 / h, -box.x0 / w); break;
    default: set(1.0 / w, 0.0, 0.0, 1.0 / h, -box.x0 / w, -box.y0 / h); break;
    }
    const bool upright = turned % 180 == 0;
    placement.box = box;
    placement.width = (upright ? w : h) * unit;
    placement.height = (upright ? h : w) * unit;
    return true;
}

} // namespace

// Writes objects to a sink, streams with a head of their own.
class PdfPageCopies::Impl {
public:
    Impl(PdfObjectSink& target, bool compressed) : sink(target), compress(compressed) {}

    // `entries`: those of the stream's dictionary but /Length. `filtered`: the data is encoded as their /Filter says.
    void Stream(int id, std::string&& entries, std::string_view data, bool filtered) {
        if (filtered || !compress || !Pack(data)) sink.Stream(id, Head(entries, data.size()), data);
        else WritePacked(id, entries);
    }
    // Data that lies in no file, always compressed.
    void OwnStream(int id, std::string&& entries, const std::string& data) {
        if (Pack(data)) WritePacked(id, entries);
        else sink.Object(id, Head(entries, data.size()) + data + "\nendstream");
    }

    PdfObjectSink& sink;
    // By file, the numbers its objects have in the target, and the forms of its pages.
    struct Copied {
        Numbers objects;
        Numbers pages;
    };
    std::unordered_map<const PdfFile*, Copied> copied;

private:
    static std::string Head(const std::string& entries, size_t length) {
        std::string head = "<< " + entries + " /Length ";
        AppendInteger(head, static_cast<int64_t>(length));
        return head + " >>\nstream\n";
    }
    // Whether `data` is smaller compressed, in `packed`.
    bool Pack(std::string_view data) {
        if (data.size() > RayoMd::Flate::kMaxInput) return false;
        packed.resize(RayoMd::Flate::ZlibBound(data.size()));
        packed.resize(RayoMd::Flate::ZlibCompress(data, reinterpret_cast<uint8_t*>(&packed[0]), scratch));
        return packed.size() + 21 < data.size();    // the entry that names the filter
    }
    void WritePacked(int id, const std::string& entries) {
        sink.Object(id, Head(entries + " /Filter /FlateDecode", packed.size()) + packed + "\nendstream");
    }

    const bool compress;
    RayoMd::Flate::Scratch scratch;
    std::string packed;
};

// Copies a page and every object it names, or, without a `target`, only looks at them. `known` holds the numbers the target
// has for objects of the file already.
class PdfPageCopier {
public:
    PdfPageCopier(PdfFile::Impl& source, Numbers& known, PdfPageCopies::Impl* target)
        : file(source), document(*source.document), numbers(known), copies(target), examine(target == nullptr) {}

    int Copy(int page, const Placement& placement);
    // After a look: nothing hidden, nothing the rule refuses, no limit passed.
    bool IsGood() const { return good && !file.budget.Spent(); }
    // The objects that were new to `known`, and the bytes a copy of them takes.
    const std::vector<uint64_t>& Added() const { return added; }
    size_t Bytes() const { return bytes; }

private:
    // An object the target has a number for but not yet its content.
    struct Pending {
        uint32_t source;
        Role role;
        int id;
    };

    // The pictures of a page's annotations: the names they have among the resources, and the operators that draw them.
    struct Appearances {
        std::string resources;
        std::string content;
        int count = 0;
    };

    void AppendValue(std::string& out, const PdfValue& value, int depth, Role role);
    void AppendEntries(std::string& out, const PdfValue& dictionary, int depth, Role role);
    void AppendEntry(std::string& out, const PdfDictEntry& entry, int depth, Role role);
    void AppendResources(std::string& out, const PdfValue& resources);
    int NumberOf(uint32_t source, Role role);
    bool Belongs(const PdfValue& value, Role role) const;
    bool HasOneOf(const PdfValue& dictionary, std::string_view keys) const;
    bool IsEncoded(const PdfValue& stream) const;
    void CopyPending();
    void CopyStream(int id, const PdfValue& stream, Role role);
    void CopyContent(int id, int page, std::string&& entries);
    Appearances CopyAppearances(int page);
    void AppendAppearance(const PdfValue& annotation, Appearances& all);

    bool AsksForArchive() const { return examine && file.rule != PdfPageRule::Any; }
    bool IsArchive(std::string_view content) const {
        return IsArchiveContent(content, file.rule == PdfPageRule::ArchiveTagged);
    }
    void ExamineLayer(const PdfValue* layer);
    void ExamineEntries(const PdfValue& dictionary, Role role);
    void ExamineContent(const PdfValue& stream);
    bool ExamineOperators(std::string& content, StreamStatus status);
    bool IsUnbalanced(const PdfValue& stream) const { return file.unbalanced.count(stream.streamOffset) != 0; }
    void OwnContent(int id, std::string&& entries, const PdfValue& stream);
    // Of a copy, while looking.
    void Count(size_t more) {
        if (!examine) return;
        bytes += more;
        if (bytes > file.account->copies) good = false;
    }
    // False once the file's budget is spent.
    bool Spend(uint64_t units) {
        if (!file.budget.Spend(units)) good = false;
        return good;
    }

    // To the target, when there is one.
    int Reserve() { return copies != nullptr ? copies->sink.Reserve() : ++looked; }
    void Object(int id, std::string&& text) {
        if (copies != nullptr) copies->sink.Object(id, std::move(text));
    }
    void Stream(int id, std::string&& entries, std::string_view data, bool filtered) {
        if (copies != nullptr) copies->Stream(id, std::move(entries), data, filtered);
    }
    void OwnStream(int id, std::string&& entries, const std::string& data) {
        if (copies != nullptr) copies->OwnStream(id, std::move(entries), data);
    }

    PdfFile::Impl& file;
    const Document& document;
    Numbers& numbers;
    PdfPageCopies::Impl* const copies;
    const bool examine;
    int looked = 0;    // numbers given while there is no target
    bool good = true;
    bool decoded = false;    // the stream whose entries are copied is written without its filters
    std::vector<Pending> pending;
    std::vector<uint64_t> added;
    size_t bytes = 0;
};

// The number of the page's form XObject.
int PdfPageCopier::Copy(int page, const Placement& placement) {
    std::string box = "/Type /XObject /Subtype /Form /BBox [";
    AppendReals(box, { placement.box.x0, placement.box.y0, placement.box.x1, placement.box.y1 });
    box += ']';
    std::string matrix = " /Matrix [";
    for (const double value : placement.matrix) AppendReals(matrix, { value });
    matrix += ']';

    const Appearances appearances = CopyAppearances(page);
    const int form = Reserve();
    std::string entries = box;
    if (appearances.count == 0) entries += matrix;
    const PdfValue& group = document.Get(document.PageDict(page), "Group");
    if (group.IsDict()) {
        entries += " /Group ";
        AppendValue(entries, group, 0, Role::Plain);
    }
    AppendResources(entries, document.Resources(page));
    CopyContent(form, page, std::move(entries));

    int shown = form;
    if (appearances.count != 0) {
        // The page and over it what its annotations look like, in the page's own units: a form around both.
        shown = Reserve();
        std::string outer = box + matrix + " /Resources << /XObject << /Page ";
        AppendReference(outer, form);
        outer += appearances.resources + " >> >>";
        OwnStream(shown, std::move(outer), "/Page Do\n" + appearances.content);
    }
    CopyPending();
    return shown;
}

void PdfPageCopier::CopyContent(int id, int page, std::string&& entries) {
    const PdfValue& contents = document.Get(document.PageDict(page), "Contents");
    const PdfSpan<PdfValue> parts = contents.Array();
    const PdfValue& only = parts.size() == 1 ? document.Resolve(parts[0]) : contents;
    if (only.IsStream() && document.Entry(only, "F") == nullptr) {
        // As it lies in the file, unless it has to be balanced.
        if (examine) ExamineContent(only);
        Count(entries.size() + only.streamLength);
        if (IsUnbalanced(only)) {
            OwnContent(id, std::move(entries), only);
            return;
        }
        for (const std::string_view key : { "Filter", "DecodeParms" }) {
            const PdfValue* const value = document.Entry(only, key);
            if (value == nullptr) continue;
            entries += ' ';
            AppendName(entries, key);
            entries += ' ';
            AppendValue(entries, *value, 0, Role::Plain);
        }
        Stream(id, std::move(entries), document.Bytes().substr(only.streamOffset, only.streamLength),
            IsEncoded(only));
        return;
    }
    // Several streams are one content, cut anywhere between two operators. It is written compressed, as the parts are: what
    // counts is their size, not the content's.
    std::string content;
    const StreamStatus status = document.PageContent(page, content);
    if (examine) ExamineOperators(content, status);
    else Balance(content, file.budget);
    size_t packed = entries.size() + contents.streamLength;
    for (const PdfValue& part : parts) packed += document.Resolve(part).streamLength;
    Count(packed);
    OwnStream(id, std::move(entries), content);
}

// What annotations show (form fields, stamps, notes), but not the hidden ones: their normal appearances.
PdfPageCopier::Appearances PdfPageCopier::CopyAppearances(int page) {
    Appearances all;
    for (const PdfValue& annotation : document.Get(document.PageDict(page), "Annots").Array()) {
        const PdfValue& resolved = document.Resolve(annotation);
        if (!Spend(kCopiedObject) || all.count == kMaxAppearances) break;
        AppendAppearance(resolved, all);
    }
    return all;
}

void PdfPageCopier::AppendAppearance(const PdfValue& annotation, Appearances& all) {
    constexpr int64_t kHidden = 2, kNoView = 32;
    if ((document.Get(annotation, "F").Int() & (kHidden | kNoView)) != 0) return;
    if (document.Get(annotation, "Subtype").IsName("Popup")) return;
    if (const PdfValue* const layer = document.Entry(annotation, "OC"); layer != nullptr && file.IsHiddenLayer(*layer)) return;
    // /N is the picture, or a dictionary of one for each state, of which /AS names the current.
    const PdfValue* normal = document.Entry(document.Get(annotation, "AP"), "N");
    if (normal != nullptr && document.Resolve(*normal).type == PdfValue::Type::Dict) {
        normal = document.Entry(document.Resolve(*normal), document.Get(annotation, "AS").Name());
    }
    if (normal == nullptr || !normal->IsRef()) return;
    const PdfValue& picture = document.Resolve(*normal);
    PdfRect place, box;
    if (!picture.IsStream() || !document.Rect(document.Get(annotation, "Rect"), place) ||
        !document.Rect(document.Get(picture, "BBox"), box)) {
        return;
    }
    // ISO 32000-1, 12.5.5, algorithm 8.1: the box as the picture's matrix turns it is moved and scaled into the place.
    double m[6] = { 1.0, 0.0, 0.0, 1.0, 0.0, 0.0 };
    const PdfSpan<PdfValue> given = document.Get(picture, "Matrix").Array();
    if (given.size() == 6) for (size_t i = 0; i < 6; i++) m[i] = document.Resolve(given[i]).Number();
    PdfRect turned{ 1e30, 1e30, -1e30, -1e30 };
    for (const double x : { box.x0, box.x1 }) {
        for (const double y : { box.y0, box.y1 }) {
            const double px = m[0] * x + m[2] * y + m[4];
            const double py = m[1] * x + m[3] * y + m[5];
            turned.x0 = std::min(turned.x0, px), turned.x1 = std::max(turned.x1, px);
            turned.y0 = std::min(turned.y0, py), turned.y1 = std::max(turned.y1, py);
        }
    }
    if (!(turned.Width() > 1e-6 && turned.Height() > 1e-6)) return;
    const double scaleX = place.Width() / turned.Width();
    const double scaleY = place.Height() / turned.Height();

    const int number = NumberOf(normal->refNum, Role::Appearance);
    if (number == 0) return;
    std::string name = "/Look";
    AppendInteger(name, all.count++);
    all.resources += ' ' + name + ' ';
    AppendReference(all.resources, number);
    all.content += "q ";
    AppendReals(all.content, { scaleX, 0.0, 0.0, scaleY, place.x0 - turned.x0 * scaleX, place.y0 - turned.y0 * scaleY });
    all.content += "cm " + name + " Do Q\n";
}

void PdfPageCopier::AppendResources(std::string& out, const PdfValue& resources) {
    out += " /Resources <<";
    AppendEntries(out, resources, 1, Role::Resources);
    out += " >>";
    Spend(kCopiedByte * out.size());
}

void PdfPageCopier::AppendValue(std::string& out, const PdfValue& value, int depth, Role role) {
    if (depth > kMaxDepth) {
        out += "null";
        return;
    }
    switch (value.type) {
    case PdfValue::Type::Null: out += "null"; return;
    case PdfValue::Type::Bool: out += value.boolean ? "true" : "false"; return;
    case PdfValue::Type::Int: AppendInteger(out, value.integer); return;
    case PdfValue::Type::Real: AppendReal(out, value.real); return;
    case PdfValue::Type::String: AppendString(out, value.Text()); return;
    case PdfValue::Type::Name:
        if (AsksForArchive() && IsNameOutsideArchive(value.Text())) good = false;
        AppendName(out, value.Text());
        return;
    case PdfValue::Type::Array:
        out += '[';
        if (!Spend(kCopiedItem * value.Array().size())) return;
        for (const PdfValue& item : value.Array()) {
            AppendValue(out, item, depth + 1, role == Role::FontAndSize ? Role::Font : Role::Plain);
            out += ' ';
        }
        out += ']';
        return;
    case PdfValue::Type::Dict:
    case PdfValue::Type::Stream:
        if (!Belongs(value, role)) {
            out += "null";
            return;
        }
        out += "<<";
        AppendEntries(out, value, depth, role);
        out += " >>";
        return;
    case PdfValue::Type::Ref: {
        const int number = document.Resolve(value).IsNull() ? 0 : NumberOf(value.refNum, role);
        if (number == 0) out += "null";
        else AppendReference(out, number);
        return;
    }
    }
}

void PdfPageCopier::AppendEntries(std::string& out, const PdfValue& dictionary, int depth, Role role) {
    if (!Spend(kCopiedEntry * dictionary.Entries().size())) return;
    if (AsksForArchive()) ExamineEntries(dictionary, role);
    if (examine && !HasChosenKeys(role)) ExamineLayer(document.Entry(dictionary, "OC"));
    for (const PdfDictEntry& entry : dictionary.Entries()) {
        if (file.budget.Spent()) return;
        AppendEntry(out, entry, depth, role);
    }
}

void PdfPageCopier::AppendEntry(std::string& out, const PdfDictEntry& entry, int depth, Role role) {
    const Role held = RoleOf(role, entry.key);
    const std::string_view name = entry.value.Name();
    if (held == Role::PropertyList && examine) ExamineLayer(&entry.value);
    if (held != Role::Plain && !Belongs(document.Resolve(entry.value), held)) return;
    if (!HasChosenKeys(role)) {
        if (decoded && IsOneOf(entry.key, "Filter DecodeParms DP")) return;
        if (!IsOneOf(entry.key, kPaintingKeys) || (role == Role::Resources && !HasChosenKeys(held))) return;
        if (entry.key == "Type" && IsOfDocument(name)) return;
        // The kind of a group or a mask, and of an action.
        if (entry.key == "S" && !IsOneOf(name, "Transparency Alpha Luminosity")) return;
    }
    out += ' ';
    AppendName(out, entry.key);
    out += ' ';
    AppendValue(out, entry.value, depth + 1, held);
}

// Whether a value is what its place holds. This, and the keys in kPaintingKeys, decide what of a file can reach a copy.
bool PdfPageCopier::Belongs(const PdfValue& value, Role role) const {
    const std::string_view type = document.Get(value, "Type").Name();
    const std::string_view kind = document.Get(value, "Subtype").Name();
    const bool dictionary = value.type == PdfValue::Type::Dict;
    const bool stream = value.IsStream() && document.Entry(value, "F") == nullptr;    // its data is not in another file
    if (value.IsNull() || (value.IsStream() && !stream) || (!HasChosenKeys(role) && IsOfDocument(type))) return false;
    switch (role) {
    case Role::Plain: return kind != "PS" || !stream;
    case Role::Font: return dictionary && IsOneOf(kind, "Type0 Type1 MMType1 Type3 TrueType");
    case Role::FontAndSize: return value.IsArray();
    case Role::XObject: return stream && (kind == "Image" || kind == "Form");
    case Role::Appearance: return stream && (kind.empty() || kind == "Form");
    case Role::ColorSpace: {
        const PdfSpan<PdfValue> parts = value.Array();
        const std::string_view family = parts.empty() ? value.Name() : document.Resolve(parts[0]).Name();
        return IsOneOf(family, "DeviceGray DeviceRGB DeviceCMYK Pattern CalGray CalRGB CalCMYK Lab ICCBased Indexed Separation "
                               "DeviceN");
    }
    case Role::Pattern: return document.Get(value, "PatternType").IsNumber();
    case Role::Shading: return document.Get(value, "ShadingType").IsNumber();
    case Role::Glyph: return stream;
    case Role::GraphicsState:
        return dictionary && (type == "ExtGState" ||
            HasOneOf(value, "LW LC LJ ML D RI OP op OPM Font BG BG2 UCR UCR2 TR TR2 HT FL SM SA BM SMask CA ca AIS TK "
                            "UseBlackPtComp"));
    case Role::PropertyList:    // a layer, or what marked content says of itself
        return dictionary && (IsOneOf(type, "OCG OCMD") || HasOneOf(value, "MCID ActualText Alt E Lang"));
    default: return dictionary;
    }
}

bool PdfPageCopier::HasOneOf(const PdfValue& dictionary, std::string_view keys) const {
    const PdfSpan<PdfDictEntry> entries = dictionary.Entries();
    return file.budget.Spend(kCopiedEntry * entries.size()) &&
        std::any_of(entries.begin(), entries.end(), [&](const PdfDictEntry& entry) { return IsOneOf(entry.key, keys); });
}

// The number of object `source` in the target, 0 for one that is not what its place holds. Its content follows (CopyPending).
// What a file names in two roles is looked at and copied in each: what one lets pass, the other may not.
int PdfPageCopier::NumberOf(uint32_t source, Role role) {
    const uint64_t key = uint64_t(source) << 8 | static_cast<uint8_t>(role);
    const auto [known, isNew] = numbers.emplace(key, 0);
    if (isNew) {
        added.push_back(key);
        const PdfValue& value = document.Resolve(document.Object(source));
        if (Spend(kCopiedObject) && Belongs(value, role)) {
            known->second = Reserve();
            const bool layered = role == Role::XObject || role == Role::Appearance;
            const PdfValue* const layer = layered ? document.Entry(value, "OC") : nullptr;
            if (layer != nullptr && file.IsLeftOut(*layer)) {
                Object(known->second, "<< /Type /XObject /Subtype /Form /BBox [0 0 1 1] /Length 0 >>\nstream\n\nendstream");
            } else {
                pending.push_back({ source, role, known->second });
            }
        }
    }
    return known->second;
}

void PdfPageCopier::CopyPending() {
    while (!pending.empty() && good) {
        const Pending next = pending.back();
        pending.pop_back();
        const int id = next.id;
        const PdfValue& value = document.Resolve(document.Object(next.source));
        if (value.IsStream()) {
            CopyStream(id, value, next.role);
            continue;
        }
        std::string text;
        AppendValue(text, value, 0, next.role);
        Count(text.size());
        Spend(kCopiedByte * text.size());
        Object(id, std::move(text));
    }
}

void PdfPageCopier::CopyStream(int id, const PdfValue& stream, Role role) {
    const bool drawn = role == Role::Glyph || role == Role::Appearance || document.Get(stream, "Subtype").IsName("Form") ||
        document.Entry(stream, "PatternType") != nullptr;
    if (examine && drawn) ExamineContent(stream);
    std::string entries;
    decoded = drawn && IsUnbalanced(stream);
    AppendEntries(entries, stream, 0, role);
    const bool named = document.Entry(stream, "Subtype") != nullptr;
    if (role == Role::Appearance && !named) entries += " /Subtype /Form";
    Count(entries.size() + stream.streamLength);
    Spend(kCopiedByte * entries.size());
    if (decoded) OwnContent(id, std::move(entries), stream);
    else Stream(id, std::move(entries), document.Bytes().substr(stream.streamOffset, stream.streamLength), IsEncoded(stream));
    decoded = false;
}

// Whether the entries of a stream tell how its data is encoded: also /DecodeParms alone, which would be read as those of a
// filter that is added.
bool PdfPageCopier::IsEncoded(const PdfValue& stream) const {
    return document.Entry(stream, "Filter") != nullptr || document.Entry(stream, "DecodeParms") != nullptr ||
        document.Entry(stream, "DP") != nullptr;
}

// ---------------------------------------------------------------- the look

// The layer of a picture or form, or one that content names.
void PdfPageCopier::ExamineLayer(const PdfValue* layer) {
    if (layer != nullptr && file.IsHiddenLayer(*layer)) good = false;
}

// What PDF/A forbids in a dictionary, whatever the file says of itself.
void PdfPageCopier::ExamineEntries(const PdfValue& dictionary, Role role) {
    if (HasChosenKeys(role)) return;
    if (role == Role::Font && !file.HasEmbeddedProgram(dictionary)) good = false;
    const PdfValue* const transfer = document.Entry(dictionary, "TR2");
    const bool transfers = document.Entry(dictionary, "TR") != nullptr || document.Entry(dictionary, "HTP") != nullptr ||
        (transfer != nullptr && !document.Resolve(*transfer).IsName("Default"));
    if (transfers || document.Get(dictionary, "Interpolate").Bool()) good = false;
}

// Looks at a stream of operators, for what PDF/A forbids and for what is not balanced.
void PdfPageCopier::ExamineContent(const PdfValue& stream) {
    std::string content;
    const StreamStatus status = document.StreamData(stream, content);
    // Nothing was read, or what stands before a filter that is not for operators.
    if (status == StreamStatus::Corrupt || status == StreamStatus::Unsupported) content.clear();
    if (ExamineOperators(content, status)) file.unbalanced.emplace(stream.streamOffset, 1);
}

// Whether `content` had to be balanced, and is now.
bool PdfPageCopier::ExamineOperators(std::string& content, StreamStatus status) {
    // What cannot be read cannot be vouched for.
    if (status == StreamStatus::TooLarge || (AsksForArchive() && status != StreamStatus::Ok)) good = false;
    if (!good || !Spend((AsksForArchive() ? kArchiveByte : kScannedByte) * content.size())) return false;
    if (AsksForArchive() && !IsArchive(content)) good = false;
    return good && Balance(content, file.budget);
}

// Writes a stream of operators balanced, for which it is decoded once more.
void PdfPageCopier::OwnContent(int id, std::string&& entries, const PdfValue& stream) {
    if (examine) return;
    std::string content;
    document.StreamData(stream, content);
    Balance(content, file.budget);
    OwnStream(id, std::move(entries), content);
}

// ---------------------------------------------------------------- the interface

PdfFile::PdfFile(std::unique_ptr<Impl> state) : impl(std::move(state)) {}
PdfFile::~PdfFile() = default;

std::shared_ptr<PdfFile> PdfFile::Open(std::string&& bytes, PdfPageRule rule, std::shared_ptr<Account> account,
    bool (*cancelled)()) {
    std::unique_ptr<Impl> state(new Impl(std::move(bytes), rule, std::move(account), cancelled));
    if (Document::Open(state->bytes, state->budget, state->document) != RayoPdf::OpenStatus::Ok) return nullptr;
    if (rule != PdfPageRule::Any && !state->DeclaresArchive()) return nullptr;
    state->ReadLayers();
    return state->budget.Spent() ? nullptr : std::shared_ptr<PdfFile>(new PdfFile(std::move(state)));
}

std::shared_ptr<Account> PdfFile::NewAccount() {
    return std::make_shared<Account>(Account{ kMostWork, kMostMemory, kSpareBytes });
}

bool PdfFile::IsSpent() const { return impl->budget.Spent(); }

int PdfFile::PageCount() const { return impl->document->PageCount(); }

bool PdfFile::Look(int page, double& width, double& height) {
    Placement placement;
    if (page < 0 || page >= PageCount() || !PlaceOf(*impl->document, page, placement)) return false;
    PdfPageCopier copier(*impl, impl->good, nullptr);
    copier.Copy(page, placement);
    if (!copier.IsGood()) {
        // What it named may be good or not: another page that names it asks again.
        for (const uint64_t object : copier.Added()) impl->good.erase(object);
        return false;
    }
    impl->account->copies -= copier.Bytes();
    width = placement.width;
    height = placement.height;
    return true;
}

PdfPageCopies::PdfPageCopies(PdfObjectSink& target, bool compress) : impl(new Impl(target, compress)) {}
PdfPageCopies::~PdfPageCopies() = default;

int PdfPageCopies::Add(const PdfPageForm& form) {
    PdfFile& file = *form.file;
    const auto [known, added] = impl->copied.try_emplace(&file);
    if (added) {
        // The pages stayed within the budgets when they were looked at, all they name but once.
        file.impl->budget.Lift();
    }
    int& copy = known->second.pages[static_cast<uint32_t>(form.page)];
    if (copy != 0) return copy;    // shown at another size, or as "a.pdf" and "a.pdf#page=1"
    Placement placement;
    if (!PlaceOf(*file.impl->document, form.page, placement)) return 0;
    PdfPageCopier copier(*file.impl, known->second.objects, impl.get());
    copy = copier.Copy(form.page, placement);
    return copy;
}

PdfFiles::PdfFiles(PdfPageRule asked, bool (*asks)()) : rule(asked), cancelled(asks) {}
PdfFiles::~PdfFiles() = default;

bool PdfFiles::Has(const std::string& name) const {
    return std::any_of(files.begin(), files.end(), [&](const auto& file) { return file.first == name; });
}

void PdfFiles::Open(const std::string& name, std::string_view bytes) {
    if (account == nullptr) account = PdfFile::NewAccount();
    files.emplace_back(name, PdfFile::Open(std::string(bytes), rule, account, cancelled));
}

std::shared_ptr<const PdfPageForm> PdfFiles::Show(const std::string& name, int page) {
    for (auto& [known, file] : files) {
        if (known != name) continue;
        double width = 0.0, height = 0.0;
        if (file == nullptr || !file->Look(page, width, height)) {
            // One that is spent shows no more pages. Without any, its memory is free for the next.
            if (file != nullptr && file->IsSpent() && file.use_count() == 1) file = nullptr;
            return nullptr;
        }
        const auto form = std::make_shared<PdfPageForm>();
        form->pdfPage = true;
        form->file = file;
        form->page = page;
        form->width = width;
        form->height = height;
        return form;
    }
    return nullptr;
}

bool LooksLikePdf(std::string_view bytes) {
    if (bytes.empty() || bytes[0] == '\x89' || bytes[0] == '\xFF') return false;    // a PNG or JPEG, whatever it says
    return bytes.substr(0, 1024).find("%PDF-") != std::string_view::npos;
}

bool ReadPdfPageRange(std::string_view source, PdfPageRange& range) {
    if (source.find('#') == std::string_view::npos) return false;    // most sources, a word at a time
    const size_t mark = source.rfind('#');
    const std::string_view fragment = source.substr(mark + 1);
    range.several = fragment.substr(0, 6) == "pages=";
    if (!range.several && fragment.substr(0, 5) != "page=") return false;
    range.pathLength = mark;
    const char* at = fragment.data() + (range.several ? 6 : 5);
    const char* const end = fragment.data() + fragment.size();
    constexpr uint32_t kMaxPageNumber = 1u << 30;
    const auto number = [&](uint32_t& value) {
        const std::from_chars_result read = std::from_chars(at, end, value);
        at = read.ptr;
        return read.ec == std::errc() && value != 0 && value <= kMaxPageNumber;
    };
    if (!number(range.first)) return false;
    range.last = range.first;
    if (range.several && at != end && *at == '-') {
        at++;
        if (at == end) range.last = PdfPageRange::kToTheEnd;
        else if (!number(range.last)) return false;
    }
    // More may follow, as in "#page=3&zoom=100", which viewers know.
    return range.last >= range.first && (at == end || *at == '&');
}

namespace {

struct RowOfPages {
    const PageRowHost& host;
    std::vector<ImageSource> images;

    bool Add(const ImageSource& source, const std::string& alt);
};

// Adds the pages `source` names, or the image as it is; false when one cannot be shown.
bool RowOfPages::Add(const ImageSource& source, const std::string& alt) {
    PdfPageRange range;
    const bool several = ReadPdfPageRange(source.src, range) && range.several;
    for (uint32_t page = range.first;; page++) {
        ImageSource image = source;
        image.row.clear();
        image.alt = alt;
        if (several) {
            image.src.resize(range.pathLength);
            image.src += "#page=";
            AppendInteger(image.src, page);
        }
        uint32_t pages = 0;
        const std::string utf8 = host.winAnsi ? RayoMd::Text::WinAnsiToUtf8(image.src) : image.src;
        KeepImageBase(image, EmbedImageBase(source));
        const bool can = host.canShow(host.renderer, utf8, image, pages);
        ForgetImageBase(image);
        if (!can) return false;
        if (several && page == range.first) {
            if (range.last == PdfPageRange::kToTheEnd) range.last = pages;
            if (range.last - range.first >= kMaxPdfPagesOfAnImage) return false;
        }
        if (several && range.last != range.first && !alt.empty()) {
            // Each page is a figure of its own to a screen reader.
            image.alt += " (";
            AppendInteger(image.alt, page);
            image.alt += ')';
        }
        images.push_back(std::move(image));
        if (!several || page >= range.last) return true;
    }
}

bool NamesPages(const ImageSource& image) {
    PdfPageRange range;
    return ReadPdfPageRange(image.src, range) && range.several;
}

} // namespace

bool FirstOfPages(const ImageSource& source, ImageSource& first) {
    PdfPageRange range;
    if (!ReadPdfPageRange(source.src, range) || !range.several) return false;
    first = source;
    first.row.clear();
    first.src.resize(range.pathLength);
    first.src += "#page=";
    AppendInteger(first.src, range.first);
    KeepImageBase(first, EmbedImageBase(source));
    return true;
}

bool ShowPagesAsRow(const Block& block, const PageRowHost& host) {
    const std::vector<ImageSource>& others = block.image->row;
    if (!NamesPages(*block.image) && std::none_of(others.begin(), others.end(), NamesPages)) return false;
    RowOfPages pages{ host, {} };
    if (!pages.Add(*block.image, block.text)) return false;
    for (const ImageSource& other : others) if (!pages.Add(other, other.alt)) return false;
    std::vector<ImageSource>& shown = pages.images;
    Block row;
    row.type = block.type;
    row.way = block.way;
    row.align = others.empty() && block.align == 0 ? 2 : block.align;    // centred, as an image alone is
    row.text = shown.front().alt;
    row.image = std::make_unique<ImageSource>(std::move(shown.front()));
    row.image->row.assign(std::make_move_iterator(shown.begin() + 1), std::make_move_iterator(shown.end()));
    // An embedded note's images are found in its folder by their address.
    const uint32_t base = EmbedImageBase(*block.image);
    KeepImageBase(*row.image, base);
    for (const ImageSource& image : row.image->row) KeepImageBase(image, base);
    host.showRow(host.renderer, row);
    ForgetImageBase(*row.image);
    for (const ImageSource& image : row.image->row) ForgetImageBase(image);
    return true;
}

} // namespace TinyPdf::Internal
