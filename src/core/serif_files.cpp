// SPDX-License-Identifier: Apache-2.0

#include "serif_files.h"

#include "../common/file_io.h"

#include <cstdlib>

namespace TinyPdf::Internal {
namespace {

using FamilyNames = const char* const (&)[kFaceStyles];

bool Take(const std::string& folder, FamilyNames names, std::string (&paths)[kFaceStyles]) {
    const auto found = [&folder](const char* name) {
        return RayoMd::File::StampOf(RayoMd::File::PathFromUtf8(folder + name)).size > 0;
    };
    if (!found(names[kRegularFace])) return false;
    for (size_t style = 0; style < kFaceStyles; style++) paths[style] = found(names[style]) ? folder + names[style] : std::string();
    return true;
}

#ifdef _WIN32
constexpr const char* kTimes[kFaceStyles] = { "times.ttf", "timesbd.ttf", "timesi.ttf", "timesbi.ttf" };
constexpr const char* kGeorgia[kFaceStyles] = { "georgia.ttf", "georgiab.ttf", "georgiai.ttf", "georgiaz.ttf" };
#else
constexpr const char* kLiberation[kFaceStyles] = { "LiberationSerif-Regular.ttf", "LiberationSerif-Bold.ttf", "LiberationSerif-Italic.ttf",
                                                   "LiberationSerif-BoldItalic.ttf" };
constexpr const char* kTimes[kFaceStyles] = { "Times New Roman.ttf", "Times New Roman Bold.ttf", "Times New Roman Italic.ttf",
                                              "Times New Roman Bold Italic.ttf" };
constexpr const char* kDejaVu[kFaceStyles] = { "DejaVuSerif.ttf", "DejaVuSerif-Bold.ttf", "DejaVuSerif-Italic.ttf", "DejaVuSerif-BoldItalic.ttf" };
constexpr const char* kNoto[kFaceStyles] = { "NotoSerif-Regular.ttf", "NotoSerif-Bold.ttf", "NotoSerif-Italic.ttf", "NotoSerif-BoldItalic.ttf" };
constexpr const char* kFree[kFaceStyles] = { "FreeSerif.ttf", "FreeSerifBold.ttf", "FreeSerifItalic.ttf", "FreeSerifBoldItalic.ttf" };

constexpr struct {
    const char* folder;
    FamilyNames names;
} kFolders[] = {
    { "/usr/share/fonts/truetype/liberation2/", kLiberation }, { "/usr/share/fonts/truetype/liberation/", kLiberation },
    { "/usr/share/fonts/liberation-serif-fonts/", kLiberation }, { "/usr/share/fonts/liberation-serif/", kLiberation },
    { "/usr/share/fonts/TTF/", kLiberation }, { "/usr/share/fonts/liberation/", kLiberation },
    { "/System/Library/Fonts/Supplemental/", kTimes }, { "/Library/Fonts/", kTimes },
    { "/usr/share/fonts/truetype/dejavu/", kDejaVu }, { "/usr/share/fonts/dejavu-serif-fonts/", kDejaVu },
    { "/usr/share/fonts/TTF/", kDejaVu }, { "/usr/share/fonts/dejavu/", kDejaVu },
    { "/usr/share/fonts/truetype/noto/", kNoto }, { "/usr/share/fonts/noto/", kNoto }, { "/system/fonts/", kNoto },
    { "/usr/share/fonts/truetype/freefont/", kFree },
};
#endif

} // namespace

bool FindSystemSerif(std::string (&paths)[kFaceStyles]) {
#ifdef _WIN32
    const char* const windows = std::getenv("WINDIR");
    const std::string folder = std::string(windows != nullptr && *windows != '\0' ? windows : "C:\\Windows") + "\\Fonts\\";
    return Take(folder, kTimes, paths) || Take(folder, kGeorgia, paths);
#else
    for (const auto& place : kFolders) {
        if (Take(place.folder, place.names, paths)) return true;
    }
    return false;
#endif
}

} // namespace TinyPdf::Internal
