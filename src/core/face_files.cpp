// SPDX-License-Identifier: Apache-2.0
#include "face_files.h"

#include "export_shared.h"

#ifndef _WIN32
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace TinyPdf::Internal {

FaceFile::~FaceFile() {
#ifndef _WIN32
    if (mapped) munmap(const_cast<uint8_t*>(data), size);
#endif
}

std::unique_ptr<FaceFile> OpenFontFile(const std::string& path) {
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
    file->path = path;
    file->stamp = RayoMd::File::StampOf(RayoMd::File::PathFromUtf8(path));
    return file;
}

std::unique_ptr<FaceFile> OpenFaceFile(const std::string& path) {
    std::unique_ptr<FaceFile> file = OpenFontFile(path);
    if (file != nullptr && !file->face.Open(file->data, file->size)) return nullptr;
    return file;
}

std::unique_ptr<FaceFile> OpenSystemFamily(FontKind kind, std::string (&paths)[kFaceStyles]) {
    for (size_t next = 0; NextSystemFamily(kind, next, paths);) {
        if (std::unique_ptr<FaceFile> regular = OpenFaceFile(paths[kRegularFace])) return regular;
    }
    for (std::string& path : paths) path.clear();
    return nullptr;
}

} // namespace TinyPdf::Internal
