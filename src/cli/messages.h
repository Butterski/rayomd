// SPDX-License-Identifier: Apache-2.0

#pragma once

// What both command lines say of an export, in the same words on Linux and Windows: the error of
// a build that failed, the warning of characters no font could show, why a file could not be read
// or written and why a folder cannot be read or made. Each command line writes these on standard
// error.

#include "rayomd/tiny_pdf.h"
#include "../common/file_io.h"
#include "../common/path.h"

#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

#ifdef _WIN32
#include <windows.h>
#endif

namespace RayoMd::Cli {

// " (why)" after a message, or nothing.
inline std::string Reason(const std::string& why) {
    return why.empty() ? std::string() : " (" + why + ")";
}

// What RAYOMD_FONT, RAYOMD_FALLBACK_FONT and RAYOMD_EMOJI_FONT name and nobody can read (defined below).
inline std::string UnreadableFontVariables();
// The same, and a RAYOMD_EMOJI_FONT that is no font for emoji where a document has some.
inline std::string FontVariableProblems(const TinyPdf::BuildResult& result);

// "Error: native PDF export failed for <label> (code N)." and what the code means; no line break.
// `format`: "PDF" or "EPUB".
inline std::string ExportFailure(const TinyPdf::BuildResult& result, const std::string& inputLabel,
    const TinyPdf::PdfTheme& theme, const char* format) {
    std::string message = std::string("Error: native ") + format + " export failed";
    if (!inputLabel.empty()) message += " for " + inputLabel;
    message += " (code " + std::to_string(10 + static_cast<int>(result.error)) + ").";
    if (result.error == TinyPdf::BuildError::ThemeFontUnavailable) {
        std::string paths;
        for (const std::string* path : { &theme.fontPath, &theme.fontBoldPath, &theme.fontItalicPath,
                 &theme.fontBoldItalicPath }) {
            if (path->empty()) continue;
            if (!paths.empty()) paths += ", ";
            paths += *path;
        }
        message += " The theme's fonts cannot be read, are no TrueType/OpenType fonts or have no Latin letters: " + paths;
    }
    if (result.error == TinyPdf::BuildError::PdfaFontUnavailable) {
        message += " PDF/A embeds every font, but no TrueType/OpenType font was found; set RAYOMD_FONT to one." +
            UnreadableFontVariables();
    }
    if (result.error == TinyPdf::BuildError::FontUnavailable) {
        message += " No TrueType font was found to draw the text with; install one (Liberation Sans, DejaVu Sans)"
            " or set RAYOMD_FONT to one." + UnreadableFontVariables();
    }
    if (result.error == TinyPdf::BuildError::OutputTooLarge) {
        message += std::string_view(format) == "PNG" ? " A page's pixels do not fit in memory; a lower --dpi makes them fewer."
                                                     : std::string(" The ") + format + " would pass 1 GiB.";
    }
    return message;
}

// A warning, not an error: the PDF is written. With its line break, so a batch worker writes it
// in one piece.
inline std::string MissingCharactersWarning(const std::string& inputLabel, const TinyPdf::BuildResult& result) {
    std::string message = "Warning: ";
    message += inputLabel.empty() ? std::string("the document") : inputLabel;
    message += ": ";
    message += std::to_string(result.missingCharacters);
    message += " character(s) have no glyph in the fonts found and are shown as a base letter or '?'."
        " Install a font that has them (DejaVu Sans or Noto Sans for most alphabets, DejaVu Sans or Noto"
        " Naskh Arabic for Persian and Arabic, Noto Sans CJK or WenQuanYi Micro Hei for Chinese, Japanese"
        " and Korean), or set RAYOMD_FONT or RAYOMD_FALLBACK_FONT"
        " to a .ttf, .otf or .ttc file.";
    if (result.lacksEmojiFont) {
        message += " Emoji are shown by a font of their own: install Noto Color Emoji (the package fonts-noto-color-emoji of Debian"
            " and Ubuntu), or set RAYOMD_EMOJI_FONT.";
    }
    message += FontVariableProblems(result);
    message += '\n';
    return message;
}

// A warning about names of figures, tables and others (TinyPdf::ReferenceFaults): `fault`, the names, `effect`.
inline std::string ReferencesWarning(const std::string& inputLabel, std::string_view fault,
    const std::vector<std::string>& names, std::string_view effect) {
    std::string message = "Warning: ";
    message += inputLabel.empty() ? std::string("the document") : inputLabel;
    message += ": ";
    message += fault;
    for (size_t index = 0; index < names.size(); index++) {
        message += index == 0 ? " \"" : ", \"";
        message += names[index];
        message += '"';
    }
    message += "; ";
    message += effect;
    message += ".\n";
    return message;
}

// Of a document whose emoji the standard fonts have words for ("[OK]"), so that no character is missing: that RAYOMD_EMOJI_FONT names
// no font for them; empty when it does not say one.
inline std::string EmojiFontWarning(const std::string& inputLabel, const TinyPdf::BuildResult& result) {
    const std::string problems = result.lacksEmojiFont ? FontVariableProblems(result) : std::string();
    if (problems.find(" RAYOMD_EMOJI_FONT") == std::string::npos) return {};
    return "Warning: " + (inputLabel.empty() ? std::string("the document") : inputLabel) + ": its emoji are not in colour." + problems + "\n";
}

// Photos in the output as their files are (BuildResult::photosLeft).
inline std::string PhotosLeftWarning(const std::string& inputLabel, uint32_t count) {
    return "Warning: " + (inputLabel.empty() ? std::string("the document") : inputLabel) + ": " + std::to_string(count) +
        " photo(s) are in it as their files are, on their side or larger than --image-dpi asks: of a kind that cannot be turned,"
        " or with more pixels than one export decodes.\n";
}

// A warning, not an error: the PDF is written, each image that could not be shown standing as its
// alt text. With its line break. `urlImages` and `unsafeLocalImages` are the export's options,
// which tell what may have kept an image out.
inline std::string FailedImagesWarning(const std::string& inputLabel, uint32_t count, bool urlImages,
    bool unsafeLocalImages) {
    std::string message = "Warning: ";
    message += inputLabel.empty() ? std::string("the document") : inputLabel;
    message += ": " + std::to_string(count) + " image(s) could not be shown and stand as their alt text:"
        " a file that is missing, unreadable or in no format RayoMD reads (a page of a PDF file is shown in a PDF only,"
        " with --pdfa or --pdfua where the file is PDF/A-1, -2 or -3)";
    if (!unsafeLocalImages) message += ", one outside the Markdown's folder (--allow-unsafe-local-images)";
#if defined(_WIN32) || defined(RAYOMD_USE_CURL)
    message += urlImages ? ", a URL that could not be fetched" : ", a URL (--allow-url-images)";
#else
    static_cast<void>(urlImages);
    message += ", a URL (this build fetches none)";
#endif
    message += ".\n";
    return message;
}

// The warning when standard input held nothing: the PDF (or EPUB) is blank.
inline std::string EmptyInputWarning(const char* format) {
    return std::string("Warning: standard input was empty, so the ") + format + " is blank.\n";
}

// Whether `markdown` is a deck of Slidev's by what only it writes: a front matter after the first with a
// `layout` or `transition`, or a line "::right::", outside of code. Not for a deck of Marp's ("marp:" in its
// first front matter). Its first 16 KiB tell: every export as pages asks.
inline bool LooksLikeSlidev(std::string_view markdown) {
    markdown = markdown.substr(0, size_t(16) << 10);
    constexpr size_t kNone = std::string_view::npos;
    const auto lineAt = [markdown](size_t at) {
        std::string_view line = markdown.substr(at, std::min(markdown.find('\n', at), markdown.size()) - at);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.remove_suffix(1);
        return line;
    };
    const auto lineBefore = [markdown](size_t at) { return at < 2 ? 0 : markdown.rfind('\n', at - 2) + 1; };   // npos + 1 is 0
    const auto isEntry = [](std::string_view line) { return !line.empty() && (line[0] == ' ' || line[0] == '#' || line.find(':') != kNone); };
    // Whether the entry at `at` is in a front matter that is not the first: rules above and below entries only.
    const auto inFrontMatter = [&](size_t at) {
        constexpr int kMostLines = 64;
        size_t up = at;
        for (int lines = 0; up > 0 && lines < kMostLines; lines++) {
            up = lineBefore(up);
            const std::string_view line = lineAt(up);
            if (line == "---") break;
            if (up == 0 || !isEntry(line)) return false;
        }
        if (up == 0 || lineAt(up) != "---") return false;
        size_t down = at;
        for (int lines = 0; lines < kMostLines; lines++) {
            const size_t end = markdown.find('\n', down);
            if (end == kNone) return false;
            down = end + 1;
            const std::string_view line = lineAt(down);
            if (line == "---") return true;
            if (!isEntry(line)) return false;
        }
        return false;
    };
    // Each of them has a colon, of which a text has few.
    for (size_t colon = markdown.find(':'); colon != kNone; colon = markdown.find(':', colon + 1)) {
        if (colon + 1 < markdown.size() && markdown[colon + 1] != ':' && (colon < 7 || (markdown[colon - 1] != 't' && markdown[colon - 1] != 'n'))) continue;
        size_t at = kNone;   // where the line begins that this colon makes Slidev's
        for (const std::string_view word : { std::string_view("layout"), std::string_view("transition") }) {
            if (colon > word.size() && markdown.substr(colon - word.size(), word.size()) == word && markdown[colon - word.size() - 1] == '\n' &&
                inFrontMatter(colon - word.size())) {
                at = colon - word.size();
            }
        }
        if (markdown.substr(colon, 9) == "::right::" && (colon == 0 || markdown[colon - 1] == '\n') && lineAt(colon) == "::right::") at = colon;
        if (at == kNone) continue;
        // In code, or in Marp's?
        bool fenced = false;
        for (size_t line = 0; line < at; line = markdown.find('\n', line) + 1) {
            const std::string_view text = markdown.substr(line, 5);
            fenced ^= text.substr(0, 3) == "```" || text.substr(0, 3) == "~~~";
            if (line < 4096 && text == "marp:") return false;
        }
        if (!fenced) return true;
    }
    return false;
}

// The note for such a document exported as pages; with its line break.
inline std::string SlidevNote(const std::string& inputLabel) {
    return "Note: " + (inputLabel.empty() ? std::string("standard input") : inputLabel) +
        " looks like a Slidev deck; --slides makes slides of it.\n";
}

// The warning of a batch whose folder holds no Markdown file; with its line break.
inline std::string NoMarkdownWarning(const std::string& folder, bool recursive) {
    return "Warning: " + folder + " holds no Markdown files (.md, .markdown)" +
        (recursive ? std::string(".\n") : std::string("; --recursive reads its subfolders too.\n"));
}

// The note --stdin, --stdin-batch and --serve write when standard input is a terminal, where they
// would seem to hang: what they read there, and how it ends.
inline std::string TerminalInputNote(const char* what) {
#ifdef _WIN32
    return std::string("Reading ") + what + " from the console; Ctrl+Z and Enter end it.\n";
#else
    return std::string("Reading ") + what + " from the terminal; Ctrl+D ends it.\n";
#endif
}

// The error of the last system call that failed: errno, or GetLastError's code on Windows.
inline int LastSystemError() {
#ifdef _WIN32
    return static_cast<int>(GetLastError());
#else
    return errno;
#endif
}

// What the system says of `error` (LastSystemError): strerror's text, on Windows FormatMessage's,
// in English where Windows has it, else in its own language; without a final period.
inline std::string SystemErrorText(int error) {
#ifdef _WIN32
    const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    wchar_t* text = nullptr;
    DWORD length = FormatMessageW(flags, nullptr, static_cast<DWORD>(error), MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US),
        reinterpret_cast<LPWSTR>(&text), 0, nullptr);
    if (length == 0) {
        length = FormatMessageW(flags, nullptr, static_cast<DWORD>(error), 0, reinterpret_cast<LPWSTR>(&text), 0, nullptr);
    }
    while (length != 0 && (text[length - 1] == L'\r' || text[length - 1] == L'\n' || text[length - 1] == L' ' ||
                              text[length - 1] == L'.')) {
        length--;
    }
    std::string message;
    if (length != 0) {
        const int bytes = WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), nullptr, 0, nullptr, nullptr);
        message.resize(bytes > 0 ? static_cast<size_t>(bytes) : 0);
        if (bytes > 0) WideCharToMultiByte(CP_UTF8, 0, text, static_cast<int>(length), &message[0], bytes, nullptr, nullptr);
    }
    if (text) LocalFree(text);
    return message.empty() ? "system error " + std::to_string(error) : message;
#else
    return std::strerror(error);
#endif
}

// Whether `code` (LastSystemError, or what StatusOf gives) says there is nothing at a path.
inline bool IsMissing(int code) {
#ifdef _WIN32
    return code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND;
#else
    return code == ENOENT || code == ENOTDIR;
#endif
}

// Why the file at `path` could not be read, of at most `maximum` bytes, after a read failed with
// `error` (LastSystemError): what is there now (nothing, a folder, no regular file, a larger
// file), else what the system says of `error`.
inline std::string ReadFailure(const RayoMd::File::Path& path, uint64_t maximum, int error) {
    RayoMd::File::FileStatus status;
    int code = 0;
    if (!RayoMd::File::StatusOf(path, status, &code)) return SystemErrorText(code);
    if (status.type == RayoMd::File::FileType::Directory) return "a folder, not a file";
    if (status.type != RayoMd::File::FileType::Regular) return "not a regular file";
    if (status.size > maximum) return "larger than " + std::to_string(maximum >> 20) + " MiB";
    return error != 0 ? SystemErrorText(error) : std::string();
}

// " RAYOMD_FONT=path cannot be read (why)." for each of these variables that
// names a file nobody can open, which the export passes over in silence; empty otherwise.
inline std::string UnreadableFontVariables() {
    std::string said;
#ifdef _WIN32
    for (const wchar_t* name : { L"RAYOMD_FONT", L"RAYOMD_FALLBACK_FONT", L"RAYOMD_EMOJI_FONT" }) {
        const wchar_t* value = _wgetenv(name);
#else
    for (const char* name : { "RAYOMD_FONT", "RAYOMD_FALLBACK_FONT", "RAYOMD_EMOJI_FONT" }) {
        const char* value = std::getenv(name);
#endif
        if (value == nullptr || *value == 0) continue;
        const RayoMd::File::Path path(value);
        if (std::FILE* file = RayoMd::File::Open(path, "rb")) {
            std::fclose(file);
            continue;
        }
        const int error = LastSystemError();
        said += std::string(" ") + RayoMd::File::PathToUtf8(name) + "=" + RayoMd::File::PathToUtf8(path) +
            " cannot be read" + Reason(ReadFailure(path, UINT64_MAX, error)) + ".";
    }
    return said;
}

inline std::string FontVariableProblems(const TinyPdf::BuildResult& result) {
    std::string said = UnreadableFontVariables();
#ifdef _WIN32
    const wchar_t* const value = _wgetenv(L"RAYOMD_EMOJI_FONT");
#else
    const char* const value = std::getenv("RAYOMD_EMOJI_FONT");
#endif
    if (result.lacksEmojiFont && value != nullptr && *value != 0 && said.find(" RAYOMD_EMOJI_FONT=") == std::string::npos) {
        said += " RAYOMD_EMOJI_FONT names no font with emoji that can be drawn in colour.";
    }
    return said;
}

// Why the file `path` could not be written, after the write failed with `error`
// (LastSystemError). A folder of its path that is missing or no folder is said as such: the
// system's "No such file or directory" reads as if the file itself were missing.
inline std::string WriteFailure(const RayoMd::File::Path& path, int error) {
    const RayoMd::File::Path folder(RayoMd::File::ParentOf(RayoMd::File::PathView(path)));
    RayoMd::File::FileStatus status;
    int code = 0;
    if (!folder.empty() && !RayoMd::File::StatusOf(folder, status, &code)) {
        if (IsMissing(code)) return "its folder does not exist";
    } else if (!folder.empty() && status.type != RayoMd::File::FileType::Directory) {
        return "its folder is a file";
    }
    return error != 0 ? SystemErrorText(error) : std::string();
}

// "Error: could not read <what>: <path> (why)", after a read of at most `maximum` bytes failed
// with `error` (LastSystemError); no line break.
inline std::string ReadError(const char* what, const RayoMd::File::Path& path, uint64_t maximum, int error) {
    return std::string("Error: could not read ") + what + ": " + RayoMd::File::PathToUtf8(path) +
        Reason(ReadFailure(path, maximum, error));
}

// "Error: could not write <what>: <path> (why)", after the write failed with `error`; no line
// break.
inline std::string WriteError(const char* what, const RayoMd::File::Path& path, int error) {
    return std::string("Error: could not write ") + what + ": " + RayoMd::File::PathToUtf8(path) +
        Reason(WriteFailure(path, error));
}

// Whether a document's bytes are a PDF's: read as Markdown they would make a PDF of PDF syntax,
// and `--export report.pdf report.pdf` replaced the PDF with that.
inline bool IsPdf(std::string_view bytes) {
    return bytes.size() >= 5 && std::memcmp(bytes.data(), "%PDF-", 5) == 0;
}

// The error for such a document, a file's or (no label) standard input's; no line break.
inline std::string PdfGivenAsMarkdown(const std::string& inputLabel) {
    if (inputLabel.empty()) return "Error: standard input is a PDF, not Markdown";
    return "Error: " + inputLabel + " is a PDF, not Markdown (input and output the other way round?)";
}

// The argument error for "-" as the output while standard output is a terminal, where a PDF's
// bytes would only scramble the screen. `format`: its name ("PDF"), `extension` its ".pdf".
inline std::string TerminalOutput(const char* format, const char* extension) {
    const bool vowel = format[0] == 'E' || format[0] == 'H' || format[0] == 'O';   // an EPUB, an HTML, an ODT
    return std::string(vowel ? "an " : "a ") + format + " is not written to a terminal: redirect standard " +
        "output (> out" + extension + ") or name a file.";
}

// Why `path` is no folder to read files from: empty when it is one.
inline std::string NotAFolder(const RayoMd::File::Path& path) {
    RayoMd::File::FileStatus status;
    int code = 0;
    if (!RayoMd::File::StatusOf(path, status, &code)) return IsMissing(code) ? "does not exist" : SystemErrorText(code);
    return status.type == RayoMd::File::FileType::Directory ? std::string() : std::string("not a directory");
}

// Makes the folder `path` and the folders above it that are missing: empty when it is a folder
// then, else why not.
inline std::string MakeFolder(const RayoMd::File::Path& path) {
    int code = 0;
    if (!RayoMd::File::CreateDirectories(path, &code)) return SystemErrorText(code);
    return NotAFolder(path);
}

} // namespace RayoMd::Cli
