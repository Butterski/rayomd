// SPDX-License-Identifier: Apache-2.0
#include "face_files.h"

#include "export_shared.h"

#include <cstdlib>

#ifndef _WIN32
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace TinyPdf::Internal {
namespace {

// A family's file names, by FaceStyle; null for a face it does not have.
using FamilyNames = const char* [kFaceStyles];

#ifdef _WIN32
constexpr FamilyNames kSans[] = {
    { "arial.ttf", "arialbd.ttf", "ariali.ttf", "arialbi.ttf" },
    { "segoeui.ttf", "segoeuib.ttf", "segoeuii.ttf", "segoeuiz.ttf" },
    { "tahoma.ttf", "tahomabd.ttf", nullptr, nullptr },
};
constexpr const char* kMono[] = { "cour.ttf", "consola.ttf", "lucon.ttf" };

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

// The folders of the common systems, each with the family it holds and that family's monospaced face.
constexpr struct {
    const char* folder;
    const FamilyNames& sans;
    const char* mono;
} kFolders[] = {
    { "/usr/share/fonts/truetype/liberation2/", kLiberation, "LiberationMono-Regular.ttf" },
    { "/usr/share/fonts/truetype/liberation/", kLiberation, "LiberationMono-Regular.ttf" },
    { "/usr/share/fonts/liberation-sans-fonts/", kLiberation, "../liberation-mono-fonts/LiberationMono-Regular.ttf" },
    { "/usr/share/fonts/liberation-sans/", kLiberation, "../liberation-mono/LiberationMono-Regular.ttf" },
    { "/usr/share/fonts/TTF/", kLiberation, "LiberationMono-Regular.ttf" },
    { "/usr/share/fonts/liberation/", kLiberation, "LiberationMono-Regular.ttf" },
    { "/System/Library/Fonts/Supplemental/", kArial, "Courier New.ttf" },
    { "/Library/Fonts/", kArial, "Courier New.ttf" },
    { "/usr/share/fonts/truetype/dejavu/", kDejaVu, "DejaVuSansMono.ttf" },
    { "/usr/share/fonts/dejavu-sans-fonts/", kDejaVu, "../dejavu-sans-mono-fonts/DejaVuSansMono.ttf" },
    { "/usr/share/fonts/TTF/", kDejaVu, "DejaVuSansMono.ttf" },
    { "/usr/share/fonts/dejavu/", kDejaVu, "DejaVuSansMono.ttf" },
    { "/usr/share/fonts/truetype/noto/", kNoto, "NotoSansMono-Regular.ttf" },
    { "/usr/share/fonts/noto/", kNoto, "NotoSansMono-Regular.ttf" },
    { "/usr/share/fonts/truetype/freefont/", kFree, "FreeMono.ttf" },
    { "/system/fonts/", kRoboto, "DroidSansMono.ttf" },
};
#endif

} // namespace

FaceFile::~FaceFile() {
#ifndef _WIN32
    if (mapped) munmap(const_cast<uint8_t*>(data), size);
#endif
}

std::unique_ptr<FaceFile> OpenFaceFile(const std::string& path) {
    if (path.empty()) return nullptr;
    std::unique_ptr<FaceFile> file(new FaceFile);
#ifndef _WIN32
    uint64_t length = 0;
    const int descriptor = RayoMd::File::OpenRegular(path, length);   // a regular file, never a FIFO's wait
    if (descriptor < 0) return nullptr;
    if (length > 0 && length <= kMaxFontBytes) {
        void* const mapping = mmap(nullptr, static_cast<size_t>(length), PROT_READ, MAP_PRIVATE, descriptor, 0);
        if (mapping != MAP_FAILED) {
            file->data = static_cast<const uint8_t*>(mapping);
            file->size = static_cast<size_t>(length);
            file->mapped = true;
        }
    }
    close(descriptor);
    if (!file->mapped) return nullptr;
#else
    if (!RayoMd::File::ReadAll(RayoMd::File::PathFromUtf8(path), kMaxFontBytes, file->owned)) return nullptr;
    file->data = reinterpret_cast<const uint8_t*>(file->owned.data());
    file->size = file->owned.size();
#endif
    if (!file->face.Open(file->data, file->size)) return nullptr;
    file->path = path;
    file->stamp = RayoMd::File::StampOf(RayoMd::File::PathFromUtf8(path));
    return file;
}

std::unique_ptr<FaceFile> OpenSystemSans(std::string (&paths)[kFaceStyles]) {
    const auto open = [&paths](const std::string& folder, const FamilyNames& names) {
        std::unique_ptr<FaceFile> regular = OpenFaceFile(folder + names[kRegularFace]);
        if (regular == nullptr) return regular;
        for (size_t style = 0; style < kFaceStyles; style++) {
            if (names[style] != nullptr) paths[style] = folder + names[style];
        }
        return regular;
    };
#ifdef _WIN32
    const std::string folder = FontsFolder();
    for (const FamilyNames& names : kSans) {
        if (std::unique_ptr<FaceFile> regular = open(folder, names)) return regular;
    }
#else
    for (const auto& place : kFolders) {
        if (std::unique_ptr<FaceFile> regular = open(place.folder, place.sans)) return regular;
    }
#endif
    return nullptr;
}

std::unique_ptr<FaceFile> OpenSystemMono() {
#ifdef _WIN32
    const std::string folder = FontsFolder();
    for (const char* const name : kMono) {
        if (std::unique_ptr<FaceFile> mono = OpenFaceFile(folder + name)) return mono;
    }
#else
    for (const auto& place : kFolders) {
        if (std::unique_ptr<FaceFile> mono = OpenFaceFile(std::string(place.folder) + place.mono)) return mono;
    }
#endif
    return nullptr;
}

} // namespace TinyPdf::Internal
