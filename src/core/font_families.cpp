// SPDX-License-Identifier: Apache-2.0

#include "font_families.h"

#include "../common/file_io.h"

#include <cstdlib>
#include <iterator>

namespace TinyPdf::Internal {
namespace {

// A family's file names, by FaceStyle; null for a face it does not have.
using FamilyNames = const char* [kFaceStyles];

struct Place {
    const char* folder;
    const FamilyNames& names;
};

#ifdef _WIN32
// In the fonts' folder, which `folder` is empty for.
constexpr FamilyNames kArial = { "arial.ttf", "arialbd.ttf", "ariali.ttf", "arialbi.ttf" };
constexpr FamilyNames kSegoe = { "segoeui.ttf", "segoeuib.ttf", "segoeuii.ttf", "segoeuiz.ttf" };
constexpr FamilyNames kTahoma = { "tahoma.ttf", "tahomabd.ttf", nullptr, nullptr };
constexpr FamilyNames kTimes = { "times.ttf", "timesbd.ttf", "timesi.ttf", "timesbi.ttf" };
constexpr FamilyNames kGeorgia = { "georgia.ttf", "georgiab.ttf", "georgiai.ttf", "georgiaz.ttf" };
constexpr FamilyNames kCourier = { "cour.ttf" };
constexpr FamilyNames kConsolas = { "consola.ttf" };
constexpr FamilyNames kLucida = { "lucon.ttf" };
constexpr Place kSans[] = { { "", kArial }, { "", kSegoe }, { "", kTahoma } };
constexpr Place kSerif[] = { { "", kTimes }, { "", kGeorgia } };
constexpr Place kMono[] = { { "", kCourier }, { "", kConsolas }, { "", kLucida } };

std::string FontsFolder() {
    const char* const windows = std::getenv("WINDIR");
    return std::string(windows != nullptr && *windows != '\0' ? windows : "C:\\Windows") + "\\Fonts\\";
}
#else
constexpr FamilyNames kLiberation = { "LiberationSans-Regular.ttf", "LiberationSans-Bold.ttf", "LiberationSans-Italic.ttf",
                                      "LiberationSans-BoldItalic.ttf" };
constexpr FamilyNames kArial = { "Arial.ttf", "Arial Bold.ttf", "Arial Italic.ttf", "Arial Bold Italic.ttf" };
constexpr FamilyNames kDejaVu = { "DejaVuSans.ttf", "DejaVuSans-Bold.ttf", "DejaVuSans-Oblique.ttf", "DejaVuSans-BoldOblique.ttf" };
constexpr FamilyNames kNoto = { "NotoSans-Regular.ttf", "NotoSans-Bold.ttf", "NotoSans-Italic.ttf", "NotoSans-BoldItalic.ttf" };
constexpr FamilyNames kFree = { "FreeSans.ttf", "FreeSansBold.ttf", "FreeSansOblique.ttf", "FreeSansBoldOblique.ttf" };
constexpr FamilyNames kRoboto = { "Roboto-Regular.ttf", "Roboto-Bold.ttf", "Roboto-Italic.ttf", "Roboto-BoldItalic.ttf" };
constexpr FamilyNames kLiberationSerif = { "LiberationSerif-Regular.ttf", "LiberationSerif-Bold.ttf", "LiberationSerif-Italic.ttf",
                                           "LiberationSerif-BoldItalic.ttf" };
constexpr FamilyNames kTimes = { "Times New Roman.ttf", "Times New Roman Bold.ttf", "Times New Roman Italic.ttf", "Times New Roman Bold Italic.ttf" };
constexpr FamilyNames kDejaVuSerif = { "DejaVuSerif.ttf", "DejaVuSerif-Bold.ttf", "DejaVuSerif-Italic.ttf", "DejaVuSerif-BoldItalic.ttf" };
constexpr FamilyNames kNotoSerif = { "NotoSerif-Regular.ttf", "NotoSerif-Bold.ttf", "NotoSerif-Italic.ttf", "NotoSerif-BoldItalic.ttf" };
constexpr FamilyNames kFreeSerif = { "FreeSerif.ttf", "FreeSerifBold.ttf", "FreeSerifItalic.ttf", "FreeSerifBoldItalic.ttf" };
constexpr FamilyNames kLiberationMono = { "LiberationMono-Regular.ttf" };
constexpr FamilyNames kCourier = { "Courier New.ttf" };
constexpr FamilyNames kDejaVuMono = { "DejaVuSansMono.ttf" };
constexpr FamilyNames kNotoMono = { "NotoSansMono-Regular.ttf" };
constexpr FamilyNames kFreeMono = { "FreeMono.ttf" };
constexpr FamilyNames kDroidMono = { "DroidSansMono.ttf" };

constexpr Place kSans[] = {
    { "/usr/share/fonts/truetype/liberation2/", kLiberation }, { "/usr/share/fonts/truetype/liberation/", kLiberation },
    { "/usr/share/fonts/liberation-sans-fonts/", kLiberation }, { "/usr/share/fonts/liberation-sans/", kLiberation },
    { "/usr/share/fonts/TTF/", kLiberation }, { "/usr/share/fonts/liberation/", kLiberation },
    { "/System/Library/Fonts/Supplemental/", kArial }, { "/Library/Fonts/", kArial },
    { "/usr/share/fonts/truetype/dejavu/", kDejaVu }, { "/usr/share/fonts/dejavu-sans-fonts/", kDejaVu },
    { "/usr/share/fonts/TTF/", kDejaVu }, { "/usr/share/fonts/dejavu/", kDejaVu },
    { "/usr/share/fonts/truetype/noto/", kNoto }, { "/usr/share/fonts/noto/", kNoto },
    { "/usr/share/fonts/truetype/freefont/", kFree }, { "/system/fonts/", kRoboto },
};
constexpr Place kSerif[] = {
    { "/usr/share/fonts/truetype/liberation2/", kLiberationSerif }, { "/usr/share/fonts/truetype/liberation/", kLiberationSerif },
    { "/usr/share/fonts/liberation-serif-fonts/", kLiberationSerif }, { "/usr/share/fonts/liberation-serif/", kLiberationSerif },
    { "/usr/share/fonts/TTF/", kLiberationSerif }, { "/usr/share/fonts/liberation/", kLiberationSerif },
    { "/System/Library/Fonts/Supplemental/", kTimes }, { "/Library/Fonts/", kTimes },
    { "/usr/share/fonts/truetype/dejavu/", kDejaVuSerif }, { "/usr/share/fonts/dejavu-serif-fonts/", kDejaVuSerif },
    { "/usr/share/fonts/TTF/", kDejaVuSerif }, { "/usr/share/fonts/dejavu/", kDejaVuSerif },
    { "/usr/share/fonts/truetype/noto/", kNotoSerif }, { "/usr/share/fonts/noto/", kNotoSerif }, { "/system/fonts/", kNotoSerif },
    { "/usr/share/fonts/truetype/freefont/", kFreeSerif },
};
constexpr Place kMono[] = {
    { "/usr/share/fonts/truetype/liberation2/", kLiberationMono }, { "/usr/share/fonts/truetype/liberation/", kLiberationMono },
    { "/usr/share/fonts/liberation-mono-fonts/", kLiberationMono }, { "/usr/share/fonts/liberation-mono/", kLiberationMono },
    { "/usr/share/fonts/TTF/", kLiberationMono }, { "/usr/share/fonts/liberation/", kLiberationMono },
    { "/System/Library/Fonts/Supplemental/", kCourier }, { "/Library/Fonts/", kCourier },
    { "/usr/share/fonts/truetype/dejavu/", kDejaVuMono }, { "/usr/share/fonts/dejavu-sans-mono-fonts/", kDejaVuMono },
    { "/usr/share/fonts/TTF/", kDejaVuMono }, { "/usr/share/fonts/dejavu/", kDejaVuMono },
    { "/usr/share/fonts/truetype/noto/", kNotoMono }, { "/usr/share/fonts/noto/", kNotoMono },
    { "/usr/share/fonts/truetype/freefont/", kFreeMono }, { "/system/fonts/", kDroidMono },
};
#endif

} // namespace

bool NextSystemFamily(FontKind kind, size_t& next, std::string (&paths)[kFaceStyles]) {
    const Place* const places = kind == FontKind::Sans ? kSans : kind == FontKind::Serif ? kSerif : kMono;
    const size_t count = kind == FontKind::Sans ? std::size(kSans) : kind == FontKind::Serif ? std::size(kSerif) : std::size(kMono);
    while (next < count) {
        const Place& place = places[next++];
#ifdef _WIN32
        const std::string folder = FontsFolder();
#else
        const std::string folder = place.folder;
#endif
        const auto found = [&folder](const char* name) {
            return name != nullptr && RayoMd::File::StampOf(RayoMd::File::PathFromUtf8(folder + name)).size > 0;
        };
        if (!found(place.names[kRegularFace])) continue;
        for (size_t style = 0; style < kFaceStyles; style++) paths[style] = found(place.names[style]) ? folder + place.names[style] : std::string();
        return true;
    }
    return false;
}

} // namespace TinyPdf::Internal
