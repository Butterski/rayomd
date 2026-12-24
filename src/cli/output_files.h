// SPDX-License-Identifier: Apache-2.0

#pragma once

// One export, as both command lines run it (RunExport): the build, its error or warnings, and the
// files it writes. A PNG's pages are written as they come (PngFiles), a book's site is a folder of
// files (WriteFiles), everything else one file. Each command line gives how it writes a file and a
// warning.

#include "rayomd/tiny_pdf.h"
#include "messages.h"
#include "output_format.h"
#include "../common/file_io.h"
#include "../common/path.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace RayoMd::Cli {

// Writes one file, "-" to standard output; false with the system's error set (LastSystemError).
using WriteOneFile = bool (*)(const RayoMd::File::Path& path, const std::string& bytes);
// The same of an output in pieces; Changed when it is to be made again without files.
using WritePieces = RayoMd::File::Written (*)(const RayoMd::File::Path& path, RayoMd::File::Pieces& output);

// How a command line writes: files, and texts on standard error.
struct Writers {
    WriteOneFile file;
    WritePieces pieces;
    void (*warn)(const std::string& text);
};

// "-": the output is standard output.
inline bool IsStandardOutput(RayoMd::File::PathView path) {
    return path.size() == 1 && path[0] == '-';
}

// Whether --book can write a site into a folder of this name: it is one, and not standard output's.
inline bool NamesSite(RayoMd::File::PathView folder) {
    return !folder.empty() && !IsStandardOutput(folder);
}

// The file of page `index` of a PNG export of `pages` pages named `output`: that name for one page,
// else "deck-001.png", "deck-002.png", ... (at least three digits).
inline RayoMd::File::Path PageFile(const RayoMd::File::Path& output, size_t index, size_t pages) {
    if (pages == 1) return output;
    std::string number = std::to_string(index + 1);
    if (number.size() < 3) number.insert(0, 3 - number.size(), '0');
    RayoMd::File::Path name(RayoMd::File::StemOf(RayoMd::File::PathView(output)));
    name += RayoMd::File::PathOfAscii("-" + number);
    name += RayoMd::File::ExtensionOf(RayoMd::File::PathView(output));
    RayoMd::File::Path file(RayoMd::File::ParentOf(RayoMd::File::PathView(output)));
    RayoMd::File::AppendPath(file, name);
    return file;
}

// What a batch's PNG exports share of names: "out/deck-002.png" is page 2 of deck.md and the one page
// of deck-002.md.
struct PageNames {
    size_t taken = 0;       // the first page of this document that another one is named as; 0 for none
    bool another = false;   // this document is named as a page of another one
};

// The outputs of a batch by their paths as the system tells them apart (on Windows in lower case), each
// one job's.
class BatchOutputs {
public:
    // Takes `path` for job `index`; false when an earlier job has it.
    bool Take(RayoMd::File::Path path, size_t index) { return jobs.emplace(std::move(path), index).second; }

    // Notes in the `pageNames` of the jobs, whose outputs are PNGs, what they share.
    template <class Job>
    void NotePageNames(std::vector<Job>& all) const {
        for (const auto& [path, index] : jobs) {
            const RayoMd::File::PathView extension = RayoMd::File::ExtensionOf(RayoMd::File::PathView(path));
            const size_t end = path.size() - extension.size();
            size_t digits = end;
            while (digits > 0 && path[digits - 1] >= '0' && path[digits - 1] <= '9') digits--;
            const size_t count = end - digits;
            // As PageFile writes them: three digits, or more without a zero before them.
            if (count < 3 || count > 9 || digits == 0 || path[digits - 1] != '-' || (count > 3 && path[digits] == '0')) continue;
            size_t number = 0;
            for (size_t at = digits; at < end; at++) number = number * 10 + static_cast<size_t>(path[at] - '0');
            const auto whole = jobs.find(path.substr(0, digits - 1) + RayoMd::File::Path(extension));
            if (number == 0 || whole == jobs.end()) continue;
            size_t& taken = all[whole->second].pageNames.taken;
            taken = taken == 0 ? number : std::min(taken, number);
            all[index].pageNames.another = true;
        }
    }

private:
    std::map<RayoMd::File::Path, size_t> jobs;
};

inline std::string SameOutputError(OutputFormat format, const RayoMd::File::Path& output) {
    return std::string("Error: multiple inputs map to the same output ") + FormatName(format) + ": " +
        RayoMd::File::PathToUtf8(output);
}

// The file --skip-unchanged looks at for an export to `output`: a PNG's is the newer of deck.png and
// deck-001.png, one page's name and the first of several (written last, so an export cut short left
// none newer than its Markdown). Where another document of the batch has the name of one of its pages
// that is deck.png alone; empty, and the document is exported, where this one is named as another's page.
inline RayoMd::File::Path CheckedOutput(const RayoMd::File::Path& output, OutputFormat format, const PageNames& names) {
    if (names.another) return RayoMd::File::Path();
    if (format != OutputFormat::Png || names.taken != 0) return output;
    RayoMd::File::Path first = PageFile(output, 0, 2);
    RayoMd::File::FileStatus one, many;
    if (!RayoMd::File::StatusOf(first, many)) return output;
    return RayoMd::File::StatusOf(output, one) && one.modified >= many.modified ? output : first;
}

// The bytes of an export of `input` to `output` that is up to date by its file `checked`: of several
// pages those that follow each other and are no older than the Markdown.
inline uint64_t CheckedBytes(const RayoMd::File::Path& input, const RayoMd::File::Path& output, const RayoMd::File::Path& checked) {
    RayoMd::File::FileStatus status, source;
    RayoMd::File::StatusOf(checked, status);
    uint64_t bytes = status.size;
    if (checked == output || !RayoMd::File::StatusOf(input, source)) return bytes;
    for (size_t index = 1; RayoMd::File::StatusOf(PageFile(output, index, 2), status) && status.modified >= source.modified; index++) {
        bytes += status.size;
    }
    return bytes;
}

#if RAYOMD_FORMAT_PNG
// Writes each page of a PNG export to its file (PageFile). The first failure stops the export; files
// of a longer earlier export stay. An export with a page named as another document of its batch
// (PageNames::taken) writes none.
class PngFiles final : public TinyPdf::PngPages {
public:
    PngFiles(const RayoMd::File::Path& outputPath, WriteOneFile writeFile, size_t takenPage)
        : output(outputPath), write(writeFile), taken(takenPage) {}

    bool Page(size_t index, size_t pages, const std::string& png) override {
        if (stopped.load(std::memory_order_relaxed)) return false;
        if (pages > 1 && IsStandardOutput(output)) {
            Fail(2, "Error: " + std::to_string(pages) + " pages do not fit standard output: name an output file.");
            return false;
        }
        if (pages > 1 && taken != 0 && taken <= pages) {
            Fail(12, SameOutputError(OutputFormat::Png, PageFile(output, taken - 1, pages)));
            return false;
        }
        RayoMd::File::Path file = PageFile(output, index, pages);
        if (!write(file, png)) {
            const int systemError = LastSystemError();
            Fail(12, WriteError(OutputFileWord(OutputFormat::Png).c_str(), file, systemError));
            return false;
        }
        bytes.fetch_add(png.size(), std::memory_order_relaxed);
        if (index == 0) first = std::move(file);
        return true;
    }

    // The exit code and message of the failure that stopped the export; 0 without one.
    int Code() const { return code; }
    const std::string& Error() const { return error; }
    // The first page's file, and the bytes of all.
    const RayoMd::File::Path& First() const { return first; }
    uint64_t Bytes() const { return bytes.load(std::memory_order_relaxed); }

private:
    void Fail(int exitCode, std::string message) {
        std::lock_guard<std::mutex> lock(mutex);
        if (code == 0) {
            code = exitCode;
            error = std::move(message);
        }
        stopped.store(true, std::memory_order_relaxed);
    }

    const RayoMd::File::Path& output;
    const WriteOneFile write;
    const size_t taken;
    std::mutex mutex;
    std::atomic<bool> stopped{ false };
    std::atomic<uint64_t> bytes{ 0 };
    RayoMd::File::Path first;
    std::string error;
    int code = 0;
};
#endif

// The files of a site into `folder`, which it makes with the subfolders their names have. No, with the `error` of
// the first that could not be written, or Changed, when an image is not what it was (WritePieces).
inline RayoMd::File::Written WriteFiles(const RayoMd::File::Path& folder, const std::vector<TinyPdf::SiteFile>& files,
    const Writers& writers, std::string& error) {
    using RayoMd::File::Written;
    RayoMd::File::Path made;
    for (const TinyPdf::SiteFile& file : files) {
        RayoMd::File::Path path = folder;
        RayoMd::File::AppendPath(path, RayoMd::File::PathFromUtf8(file.name));
        const RayoMd::File::PathView parent = RayoMd::File::ParentOf(RayoMd::File::PathView(path));
        if (parent != made) {
            made = RayoMd::File::Path(parent);
            const std::string why = MakeFolder(made);
            if (!why.empty()) {
                error = "Error: could not create output folder: " + RayoMd::File::PathToUtf8(made) + Reason(why);
                return Written::No;
            }
        }
        Written written = Written::No;
        if (file.file) {
            std::string none;
            RayoMd::File::Pieces image(none, true, true);
            RayoMd::File::Pieces::Piece piece;
            piece.file = file.file;
            image.Add(std::move(piece));
            written = writers.pieces(path, image);
            if (written == Written::Changed) return written;
        } else if (writers.file(path, file.bytes)) {
            written = Written::Yes;
        }
        if (written == Written::No) {
            const int systemError = LastSystemError();
            error = WriteError(OutputFileWord(OutputFormat::Html).c_str(), path, systemError);
            return written;
        }
    }
    return Written::Yes;
}

// What to export: a document (`markdown`) or a `book`, in `format` (resolved: ResolveFormat), to
// `output`, "-" for standard output, or with `site` a folder. `label` names the input in messages.
struct ExportJob {
    const std::string* markdown = nullptr;
    const TinyPdf::Book* book = nullptr;
    OutputFormat format = OutputFormat::Unset;
    const RayoMd::File::Path& output;
    bool site = false;
    std::string label;
    size_t takenPage = 0;   // PageNames::taken
};

// What an export made: its result, the file it wrote (a PNG's first page) and the bytes of all.
struct Exported {
    TinyPdf::BuildResult result;
    RayoMd::File::Path output;
    uint64_t bytes = 0;
};

// Runs `job` with `options`: 0 with `exported`, or the exit code with its message in `error`.
// Characters no font could show and images that could not be are said through `writers.warn`, a text at a
// time. `buffer` is the output's, kept from export to export.
inline int RunExport(const ExportJob& job, TinyPdf::PdfOptions options, const Writers& writers,
    std::string& buffer, Exported& exported, std::string& error) {
    TinyPdf::ReferenceFaults faults;
    options.referenceFaults = &faults;
    exported.output = job.output;
    TinyPdf::BuildResult& result = exported.result;
    const auto build = [&](RayoMd::File::Pieces& into) {
        return job.book != nullptr ? BuildBook(*job.book, options, job.format, into)
                                   : BuildDocument(*job.markdown, options, job.format, into);
    };
    const auto failed = [&]() {
        error = ExportFailure(result, job.label, options.theme, FormatName(job.format));
        return 10 + static_cast<int>(result.error);
    };
    // What a pipe has taken cannot be written again, should an image have changed meanwhile.
    RayoMd::File::Pieces output(buffer, true, !IsStandardOutput(job.output));
    bool written = false;   // the build wrote its files as it made them
#if RAYOMD_FORMAT_HTML
    std::vector<TinyPdf::SiteFile> files;
    if (job.site) {
        result = TinyPdf::BuildBookSite(*job.book, options, files, true);
    } else
#endif
#if RAYOMD_FORMAT_PNG
    if (job.format == OutputFormat::Png) {
        PngFiles pages(job.output, writers.file, job.takenPage);
        result = job.book != nullptr ? TinyPdf::BuildBookPng(*job.book, options, pages)
                                     : TinyPdf::BuildPng(*job.markdown, options, pages);
        if (pages.Code() != 0) {
            error = pages.Error();
            return pages.Code();
        }
        exported.output = pages.First();
        exported.bytes = pages.Bytes();
        written = true;
    } else
#endif
        result = build(output);
    if (!result) return failed();
    if (!faults.unknown.empty()) {
        writers.warn(ReferencesWarning(job.label, "nothing is named", faults.unknown, "the references stay as typed"));
    }
    if (!faults.repeated.empty()) {
        writers.warn(ReferencesWarning(job.label, "named more than once:", faults.repeated, "references go to the first"));
    }
    if (result.missingCharacters != 0) {
        const bool emoji = RAYOMD_EMOJI && options.emoji == TinyPdf::EmojiStyle::Text &&
            (job.format == OutputFormat::Pdf || job.format == OutputFormat::Png);
        writers.warn(MissingCharactersWarning(job.label, result.missingCharacters, emoji));
    }
#if RAYOMD_EMOJI
    if (result.lacksEmojiFont) writers.warn(EmojiFontWarning(job.label));
#endif
    if (result.failedImages != 0) {
        writers.warn(FailedImagesWarning(job.label, result.failedImages, options.enableUrlImages, options.allowUnsafeLocalImages));
    }
    if (result.photosLeft != 0) writers.warn(PhotosLeftWarning(job.label, result.photosLeft));
    if (job.markdown != nullptr && (job.format == OutputFormat::Pdf || job.format == OutputFormat::Png) &&
        options.slides == TinyPdf::SlideSyntax::Auto && !options.pdfua && LooksLikeSlidev(*job.markdown)) {
        writers.warn(SlidevNote(job.label));
    }
    if (written) return 0;
#if RAYOMD_FORMAT_HTML
    if (job.site) {
        RayoMd::File::Written done = WriteFiles(job.output, files, writers, error);
        if (done == RayoMd::File::Written::Changed) {
            result = TinyPdf::BuildBookSite(*job.book, options, files, false);
            if (!result) return failed();
            done = WriteFiles(job.output, files, writers, error);
        }
        for (const TinyPdf::SiteFile& file : files) exported.bytes += file.Size();
        return done == RayoMd::File::Written::Yes ? 0 : 12;
    }
#endif
    exported.bytes = output.Size();
    RayoMd::File::Written done = writers.pieces(job.output, output);
    if (done == RayoMd::File::Written::Changed) {
        // An image is not what it was, or the output is no plain file: again with the images read first.
        RayoMd::File::Pieces again(buffer, true);
        result = build(again);
        if (!result) return failed();
        exported.bytes = again.Size();
        done = writers.pieces(job.output, again);
    }
    if (done == RayoMd::File::Written::Yes) return 0;
    const int systemError = LastSystemError();
    error = WriteError(OutputFileWord(job.format).c_str(), job.output, systemError);
    return 12;
}

} // namespace RayoMd::Cli
