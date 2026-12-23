// SPDX-License-Identifier: Apache-2.0

// Needs <filesystem>, <iostream>, <memory>, <string>, <vector>, src/common/base64.h, src/common/file_io.h,
// src/common/file_pieces.h and src/core/zip_writer.h.
// Outputs written in pieces (RayoMd::File::Pieces): the bytes of the same output as one string, with files read as
// they are written, stored in a ZIP and as base64; and what makes the caller build the output again.
// Included inside the anonymous namespace of tests/core_tests.cpp.

namespace pieces_tests {

namespace fs = std::filesystem;
using RayoMd::File::KeptFile;
using RayoMd::File::Pieces;
using RayoMd::File::Written;
using TinyPdf::Internal::ZipWriter;

#ifndef _WIN32
bool Fail(const char* what) {
    std::cerr << "pieces: " << what << "\n";
    return false;
}

bool Check() {
    const fs::path folder = fs::temp_directory_path() / ("rayomd-pieces-" + std::to_string(::getpid()));
    fs::create_directories(folder);
    struct Remove {
        const fs::path& path;
        ~Remove() {
            std::error_code ignored;
            fs::remove_all(path, ignored);
        }
    } remove{ folder };
    const std::string output = (folder / "output").string();
    const auto noise = [](size_t size, uint32_t state) {
        std::string bytes(size, '\0');
        for (char& c : bytes) {
            state = state * 1103515245u + 12345u;
            c = static_cast<char>(state >> 16);
        }
        return bytes;
    };
    // Below, at and above what is read at a time, stored (64 KiB) and as base64 (48 KiB).
    const size_t sizes[] = { 1, 49151, 49152, 49153, 65535, 65536, 65537, 300001 };
    std::vector<std::string> contents;
    std::vector<std::shared_ptr<const KeptFile>> files;
    for (const size_t size : sizes) {
        contents.push_back(noise(size, static_cast<uint32_t>(size)));
        auto file = std::make_shared<KeptFile>();
        file->path = (folder / ("file" + std::to_string(size))).string();
        std::string head;
        if (!RayoMd::File::WriteAll(file->path, contents.back()) || !RayoMd::File::ReadHead(file->path, false, 4096, head, file->identity) ||
            head != contents.back().substr(0, 4096)) {
            return Fail("a file's head");
        }
        files.push_back(std::move(file));
    }
    std::string wholeBytes, ownBytes, read;
    Pieces whole(wholeBytes), pieces(ownBytes, true, true);
    ZipWriter zip(whole), filed(pieces);
    for (size_t index = 0; index < files.size(); index++) {
        const std::string name = "e" + std::to_string(index);
        TinyPdf::Internal::ZipPacked packed;
        if (!ZipWriter::Pack(contents[index], packed) || !zip.AddStored(name, contents[index]) || !filed.Take(name, files[index]) ||
            !zip.AddPacked(name + "p", packed) || !filed.Take(name + "p", std::move(packed)) ||
            !zip.AddStored(name + "s", contents[index]) || !filed.Take(name + "s", std::string(contents[index])) ||
            !zip.AddStored(name + "h", contents[index]) || !filed.Take(name + "h", std::make_shared<const std::string>(contents[index]))) {
            return Fail("an entry in pieces");
        }
    }
    zip.Finish();
    filed.Finish();
    // Onto a longer file, which is cut.
    if (!RayoMd::File::WriteAll(output, noise(wholeBytes.size() + 5000, 1)) || pieces.Size() != wholeBytes.size() ||
        ownBytes.size() > 20000 || RayoMd::File::WriteAll(output, pieces) != Written::Yes ||
        !RayoMd::File::ReadAll(output, SIZE_MAX, read) || read != wholeBytes) {
        return Fail("a ZIP written in pieces");
    }

    std::string page = "<", expected = "<";
    Pieces html(page, true, true);
    page = "<";
    for (size_t index = 0; index < files.size(); index++) {
        Pieces::Piece piece;
        piece.at = page.size();
        piece.file = files[index];
        piece.encode = RayoMd::EncodeBase64;
        html.Add(std::move(piece));
        std::string encoded(RayoMd::Base64Size(contents[index].size()), '\0');
        RayoMd::EncodeBase64(reinterpret_cast<const uint8_t*>(contents[index].data()), contents[index].size(), &encoded[0]);
        expected += encoded;
        // Two files may follow each other.
        if (index % 2 == 0) page += '|', expected += '|';
    }
    if (html.Size() != expected.size() || RayoMd::File::WriteAll(output, html) != Written::Yes ||
        !RayoMd::File::ReadAll(output, SIZE_MAX, read) || read != expected) {
        return Fail("files as base64");
    }

    // The output is one of the files, by another name: nothing is written.
    const std::string& last = files.back()->path;
    fs::create_hard_link(last, folder / "link");
    if (RayoMd::File::WriteAll((folder / "link").string(), html) != Written::Changed ||
        !RayoMd::File::ReadAll(last, SIZE_MAX, read) || read != contents.back()) {
        return Fail("an output that is a piece's file");
    }
    // A file that is no more what it was: shorter, gone.
    if (!RayoMd::File::WriteAll(last, "short") || RayoMd::File::WriteAll(output, html) != Written::Changed || !fs::remove(last) ||
        RayoMd::File::WriteAll(output, html) != Written::Changed) {
        return Fail("a file changed before it was written");
    }
    if (RayoMd::File::WriteAll((folder / "none" / "output").string(), pieces) != Written::No) return Fail("an output in no folder");
    return true;
}
#else
bool Check() { return true; }
#endif

} // namespace pieces_tests
