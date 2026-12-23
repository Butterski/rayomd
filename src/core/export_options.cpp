// SPDX-License-Identifier: Apache-2.0

#include "export_options.h"
#include "access_policy.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace TinyPdf::Internal {
namespace {

// ASCII only, as the options' words are: std::tolower reads the C locale's table, a page of libc nothing else of a
// short export reads.
std::string Lower(std::string_view value) {
    std::string result(value);
    std::transform(result.begin(), result.end(), result.begin(),
        [](char c) { return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c; });
    return result;
}

PdfStyle StyleFromIndex(int index) {
    if (index <= 0) return PdfStyle::Elegant;
    if (index == 1) return PdfStyle::Modern;
    return PdfStyle::Tech;
}

PdfMargin MarginFromLegacy(int margin) {
    switch (margin) {
    case 0: return PdfMargin::Compact();
    case 1: return PdfMargin::Normal();
    case 2: return PdfMargin::Wide();
    default:
        return margin >= 1000
            ? PdfMargin::CustomPoints((double)(margin - 1000))
            : PdfMargin::Normal();
    }
}

// Points per "mm", "cm", "in" or "pt"; 0 for anything else.
double UnitPoints(std::string_view unit) {
    if (unit == "mm") return 72.0 / 25.4;
    if (unit == "cm") return 72.0 / 2.54;
    if (unit == "in") return 72.0;
    if (unit == "pt") return 1.0;
    return 0.0;
}

bool InPageRange(double side) {
    return side >= kMinPageSide && side <= kMaxPageSide;
}

// The colour of the Rayo palette a theme key names ("--rayo-fg", ..., "--rayo-series-8"), else
// nullptr.
int32_t* PaletteColor(PdfTheme::Palette& palette, std::string_view key) {
    constexpr std::string_view kPrefix = "--rayo-";
    if (key.substr(0, kPrefix.size()) != kPrefix) return nullptr;
    const std::string_view name = key.substr(kPrefix.size());
    if (name.size() == 8 && name.substr(0, 7) == "series-" && name[7] >= '1' && name[7] <= '8') {
        return &palette.series[name[7] - '1'];
    }
    return name == "fg" ? &palette.fg : name == "muted" ? &palette.muted : name == "line" ? &palette.line
        : name == "surface" ? &palette.surface : name == "surface-alt" ? &palette.surfaceAlt
        : name == "border" ? &palette.border : name == "note" ? &palette.note : name == "accent" ? &palette.accent
        : name == "critical" ? &palette.critical : nullptr;
}

} // namespace

bool ParsePdfStyle(std::string_view value, PdfStyle& style) {
    std::string normalized = Lower(value);
    if (normalized == "elegant" || normalized == "0") {
        style = PdfStyle::Elegant;
        return true;
    }
    if (normalized == "modern" || normalized == "1") {
        style = PdfStyle::Modern;
        return true;
    }
    if (normalized == "tech" || normalized == "2") {
        style = PdfStyle::Tech;
        return true;
    }
    return false;
}

bool ParsePdfMargin(std::string_view value, PdfMargin& margin) {
    std::string normalized = Lower(value);
    if (normalized == "compact") {
        margin = PdfMargin::Compact();
        return true;
    }
    if (normalized == "normal") {
        margin = PdfMargin::Normal();
        return true;
    }
    if (normalized == "wide") {
        margin = PdfMargin::Wide();
        return true;
    }
    if (normalized.rfind("margin=", 0) != 0) return false;

    const char* numberStart = normalized.c_str() + 7;
    char* end = nullptr;
    double points = std::strtod(numberStart, &end);
    if (end == numberStart || points <= 0.0) return false;
    const double perUnit = *end == '\0' ? 72.0 : UnitPoints(end);   // a bare number is inches
    if (perUnit == 0.0) return false;
    points *= perUnit;

    margin = PdfMargin::CustomPoints(points);
    return true;
}

bool ParsePageSize(std::string_view value, PdfPageSize& size) {
    std::string normalized = Lower(value);
    constexpr std::string_view kLandscape = "-landscape";
    const bool landscape = normalized.size() > kLandscape.size() &&
        normalized.compare(normalized.size() - kLandscape.size(), kLandscape.size(), kLandscape) == 0;
    if (landscape) normalized.resize(normalized.size() - kLandscape.size());
    PdfPageSize parsed;
    if (normalized == "a4") parsed = PdfPageSize::A4();
    else if (normalized == "a3") parsed = PdfPageSize::A3();
    else if (normalized == "a5") parsed = PdfPageSize::A5();
    else if (normalized == "letter") parsed = PdfPageSize::Letter();
    else if (normalized == "legal") parsed = PdfPageSize::Legal();
    else {
        if (landscape) return false;  // a custom size states its own orientation
        const char* widthStart = normalized.c_str();
        char* end = nullptr;
        const double width = std::strtod(widthStart, &end);
        if (end == widthStart) return false;
        constexpr std::string_view kAuto = "xauto";
        const std::string_view rest(end);
        if (rest.size() > kAuto.size() && rest.substr(rest.size() - kAuto.size()) == kAuto) {
            // WIDTHxauto: the unit goes with the width.
            const double unit = UnitPoints(rest.substr(0, rest.size() - kAuto.size()));
            parsed.width = width * unit;
            parsed.autoHeight = true;
            if (unit == 0.0 || !InPageRange(parsed.width)) return false;
            parsed.height = NominalPageHeight(parsed.width);
        } else {
            if (*end != 'x') return false;
            const char* heightStart = end + 1;
            const double height = std::strtod(heightStart, &end);
            if (end == heightStart) return false;
            const double unit = UnitPoints(end);
            if (unit == 0.0) return false;
            parsed = { width * unit, height * unit };
            if (!InPageRange(parsed.width) || !InPageRange(parsed.height)) return false;
        }
    }
    if (landscape) std::swap(parsed.width, parsed.height);
    size = parsed;
    return true;
}

const char* PdfStyleName(PdfStyle style) {
    switch (style) {
    case PdfStyle::Elegant: return "elegant";
    case PdfStyle::Modern: return "modern";
    case PdfStyle::Tech: return "tech";
    }
    return "elegant";
}

const char* PdfMarginName(const PdfMargin& margin) {
    switch (margin.preset) {
    case MarginPreset::Compact: return "compact";
    case MarginPreset::Normal: return "normal";
    case MarginPreset::Wide: return "wide";
    case MarginPreset::Custom: return "custom";
    }
    return "normal";
}

double ResolveMarginPoints(const PdfMargin& margin) {
    switch (margin.preset) {
    case MarginPreset::Compact: return 34.0;
    case MarginPreset::Normal: return 54.0;
    case MarginPreset::Wide: return 72.0;
    case MarginPreset::Custom:
        return std::max(18.0, std::min(144.0, margin.customPoints));
    }
    return 54.0;
}

PdfPageSize ResolvePageSize(const PdfPageSize& size) {
    // Not ">=" fails for NaN too, which then gets the smallest side.
    const auto side = [](double points) { return points >= kMinPageSide ? std::min(points, kMaxPageSide) : kMinPageSide; };
    const double width = side(size.width);
    return { width, size.autoHeight ? NominalPageHeight(width) : side(size.height), size.autoHeight };
}

double NominalPageHeight(double width) {
    return std::min(width * 1.4142135623730951, kMaxPageSide);
}

double ResolveMarginPoints(const PdfMargin& margin, const PdfPageSize& page) {
    return std::min(ResolveMarginPoints(margin), (std::min(page.width, page.height) - 72.0) * 0.5);
}

bool ParseColor(std::string_view value, int32_t& rgb) {
    if ((value.size() != 4 && value.size() != 7) || value.front() != '#') return false;
    uint32_t parsed = 0;
    for (size_t index = 1; index < value.size(); index++) {
        const char ch = value[index];
        uint32_t digit = 0;
        if (ch >= '0' && ch <= '9') digit = (uint32_t)(ch - '0');
        else if (ch >= 'a' && ch <= 'f') digit = (uint32_t)(ch - 'a' + 10);
        else if (ch >= 'A' && ch <= 'F') digit = (uint32_t)(ch - 'A' + 10);
        else return false;
        parsed = parsed << 4 | digit;
        if (value.size() == 4) parsed = parsed << 4 | digit;   // "#RGB" doubles each digit
    }
    rgb = (int32_t)parsed;
    return true;
}

bool ParseTheme(std::string_view text, std::string_view directory, PdfTheme& theme, std::string& error) {
    const auto trim = [](std::string_view value) {
        while (!value.empty() && std::isspace((unsigned char)value.front())) value.remove_prefix(1);
        while (!value.empty() && std::isspace((unsigned char)value.back())) value.remove_suffix(1);
        return value;
    };
    // A relative path is the theme file's: joined to its folder.
    const auto path = [directory](std::string_view value) {
        const bool absolute = !value.empty() && (value.front() == '/' || value.front() == '\\' ||
            (value.size() > 1 && value[1] == ':'));
        std::string joined;
        if (!absolute && !directory.empty() && !value.empty()) {
            joined = directory;
            if (joined.back() != '/' && joined.back() != '\\') joined += '/';
        }
        joined += value;
        return joined;
    };
    if (text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.remove_prefix(3);
    size_t lineNumber = 0;
    for (size_t at = 0; at < text.size();) {
        size_t end = text.find('\n', at);
        if (end == std::string_view::npos) end = text.size();
        const std::string_view line = trim(text.substr(at, end - at));
        at = end + 1;
        lineNumber++;
        if (line.empty() || line.front() == '#' || line.front() == ';') continue;
        const std::string where = "line " + std::to_string(lineNumber) + ": ";
        const size_t equals = line.find('=');
        if (equals == std::string_view::npos) {
            error = where + "expected key = value";
            return false;
        }
        const std::string key = Lower(trim(line.substr(0, equals)));
        std::string_view value = trim(line.substr(equals + 1));
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"') value = value.substr(1, value.size() - 2);
        int32_t* color = key == "heading-color" ? &theme.headingColor : key == "link-color" ? &theme.linkColor
            : key == "accent-color" ? &theme.accentColor : PaletteColor(theme.palette, key);
        std::string* field = key == "header-left" ? &theme.headerLeft : key == "header-center" ? &theme.headerCenter
            : key == "header-right" ? &theme.headerRight : key == "footer-left" ? &theme.footerLeft
            : key == "footer-center" ? &theme.footerCenter : key == "footer-right" ? &theme.footerRight : nullptr;
        if (color) {
            if (!ParseColor(value, *color)) {
                error = where + key + " must be a colour such as #0B3D91";
                return false;
            }
        } else if (field) {
            *field = value;
        } else if (key == "font" || key == "logo") {
            (key == "font" ? theme.fontPath : theme.logoPath) = path(value);
        } else if (key == "font-bold" || key == "font-italic" || key == "font-bold-italic") {
            (key == "font-bold" ? theme.fontBoldPath : key == "font-italic" ? theme.fontItalicPath
                : theme.fontBoldItalicPath) = path(value);
        } else if (key == "cover") {
            const std::string flag = Lower(value);
            if (flag != "yes" && flag != "no" && flag != "true" && flag != "false") {
                error = where + "cover must be yes or no";
                return false;
            }
            theme.cover = flag == "yes" || flag == "true";
        } else {
            error = where + "unknown key '" + key + "'";
            return false;
        }
    }
    if (theme.fontPath.empty() &&
        (!theme.fontBoldPath.empty() || !theme.fontItalicPath.empty() || !theme.fontBoldItalicPath.empty())) {
        error = "font-bold, font-italic and font-bold-italic need font";
        return false;
    }
#ifdef _WIN32
    // Theme assets are local files: never a share (an SMB or WebDAV connection on every build,
    // with the user's credentials), a device, or a path on whichever drive is current.
    for (const auto& [name, value] : { std::pair<const char*, const std::string*>{ "font", &theme.fontPath },
             { "font-bold", &theme.fontBoldPath }, { "font-italic", &theme.fontItalicPath },
             { "font-bold-italic", &theme.fontBoldItalicPath }, { "logo", &theme.logoPath } }) {
        if (IsNetworkOrDevicePath(*value)) {
            error = std::string(name) + " must be a file on a local drive, not a network, device or drive-relative path: " +
                *value;
            return false;
        }
    }
#endif
    return true;
}

PdfStyle PdfStyleFromLegacyIndex(int index) {
    return StyleFromIndex(index);
}

PdfMargin PdfMarginFromLegacySetting(int setting) {
    return MarginFromLegacy(setting);
}

PdfOptions PdfOptionsFromLegacy(const BuildOptions& options) {
    PdfOptions result;
    result.style = PdfStyleFromLegacyIndex(options.styleIdx);
    result.margin = PdfMarginFromLegacySetting(options.marginIdx);
    result.sourcePath = options.sourcePath;
    result.enableUrlImages = options.enableUrlImages;
    result.allowUnsafeLocalImages = options.allowUnsafeLocalImages;
    result.embedSource = options.embedSource;
    return result;
}

} // namespace TinyPdf::Internal