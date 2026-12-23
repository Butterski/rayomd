// SPDX-License-Identifier: Apache-2.0

#include "export_parse.h"

#include "export_shared.h"
#include "math_plain.h"
#include "../common/path.h"
#include "../common/process_end.h"

#include <algorithm>
#include <utility>

namespace TinyPdf::Internal {
namespace {

// The entries' formulas as text a line can show, where the PDF's table has their TeX.
void ShowFormulas(std::vector<ContentsEntry>& entries) {
    for (ContentsEntry& entry : entries) {
        if (entry.math) entry.text = PlainText(entry.heading);
    }
}

} // namespace

ExportParse::ExportParse(const PdfOptions& options, bool navigation)
    : options_(options), navigation_(navigation), dialect_(options.dialect, options.hideTags), symbols_(true) {}

// A parse is a string an item and cell: to free those of 160 KB of tables took 8 % of an HTML export's
// instructions, for a process about to end.
ExportParse::~ExportParse() {
    if (!RayoMd::Process::endsAfterBuild) return;
    // Static, so that a leak checker finds them reachable.
    [[maybe_unused]] static const auto* const blocks = new std::vector<Block>(std::move(blocks_));
    [[maybe_unused]] static const auto* const notes = new std::vector<Block>(std::move(notes_.notes));
}

bool ExportParse::Cancelled() const {
    return CancelSet(options_.cancel);
}

void ExportParse::Number(const std::vector<HeadingNumber>& headingNumbers) {
    NumberContents(contents, headingNumbers);
    if (navigation_) NumberContents(nav, headingNumbers);
    for (const HeadingNumber& number : headingNumbers) numbers.emplace(number.heading, number.number);
}

void ExportParse::Describe(const std::string& fallbackTitle) {
    title = HasText(front.title) ? front.title : fallbackTitle;
}

BuildError ExportParse::Read(const std::string& markdown) {
    if (markdown.size() > kMaxPackageSourceBytes) return BuildError::SourceTooLarge;
    if (Cancelled()) return BuildError::Cancelled;
    // Obsidian's note embeds, which the parse splices in and whose images resolve from their notes'
    // folders while they are written.
    if (options_.dialect == MarkdownDialect::Obsidian && MayEmbedNotes(markdown, options_) &&
        ResolveEmbeds(markdown, options_, embeds_)) {
        embedScope_.reset(new EmbedScope(embeds_));
    }
#ifdef RAYOMD_VIEWER
    documentText = &markdown;
#endif
    blocks_ = ParseMarkdown(markdown, &notes_);
    if (options_.pageBreakBeforeLevel > 0) BreakBeforeHeadings(blocks_, options_.pageBreakBeforeLevel);
    contents = PlaceContents(blocks_, options_.toc, options_.tocDepth);
    if (navigation_) nav = ListContents(blocks_, options_.tocDepth);
    ShowFormulas(contents);
    ShowFormulas(nav);
    if (options_.numberHeadings > 0) Number(NumberHeadings(blocks_, options_.numberHeadings));
    if (Cancelled()) return BuildError::Cancelled;
    ParsedFile file;
    file.blocks = &blocks_;
    file.notes = &notes_;
    file.sourceBytes = markdown.size();
    files.push_back(std::move(file));
    front = FrontMatterMetadata(markdown);
    std::string fallbackTitle;
    if (!FirstHeading(blocks_, fallbackTitle)) fallbackTitle = std::string(RayoMd::File::StemOf(options_.sourcePath));
    Describe(fallbackTitle);
    return BuildError::None;
}

BuildError ExportParse::Read(const Book& source) {
    size_t total = 0;
    for (const BookChapter& chapter : source.chapters) total += chapter.markdown.size();
    if (total > kMaxPackageSourceBytes) return BuildError::SourceTooLarge;
    if (Cancelled()) return BuildError::Cancelled;
    book = &source;
    bookOptions_.reset(new PdfOptions(options_));
    bookOptions_->sourceMap = nullptr;
    bookOptions_->embedSource = false;
    bookOptions_->sourcePath = source.directory.empty() ? std::string() : source.directory + '/';
    bookOptions_->vaultRoot.clear();
    const size_t count = source.chapters.size();
    std::vector<std::string> texts;   // with backlinks only: the files' Markdown with theirs
    std::vector<std::string> titles;
    titles.reserve(count);
    for (const BookChapter& chapter : source.chapters) titles.push_back(chapter.title);
    if (options_.backlinks) {
        texts.reserve(count);
        for (const BookChapter& chapter : source.chapters) texts.push_back(chapter.markdown);
        AddBacklinks(source, texts);
    }
    ParseBookFiles(source.chapters, options_.backlinks ? &texts : nullptr, titles, *bookOptions_, bookFiles_);
    if (Cancelled()) return BuildError::Cancelled;
    contents = bookFiles_.contents;
    ShowFormulas(contents);
    if (navigation_ || options_.numberHeadings > 0) {
        std::vector<BookContentsFile> listed(count);
        for (size_t index = 0; index < count; index++) {
            const BookChapter& chapter = source.chapters[index];
            listed[index] = { chapter.part ? nullptr : &bookFiles_.blocks[index], &titles[index], std::max(0, chapter.depth) };
        }
        if (navigation_) nav = !contents.empty() ? contents : BookContents(listed, options_.tocDepth);
        ShowFormulas(nav);
        if (options_.numberHeadings > 0) Number(NumberBookHeadings(listed, options_.numberHeadings));
    }
    contentsPage = options_.toc && !contents.empty();
    bookPaths.resize(count);
    sourceOfBookFile.assign(count, kNoFile);
    bool first = true;
    for (size_t index = 0; index < count; index++) {
        const BookChapter& chapter = source.chapters[index];
        if (chapter.part) continue;
        if (first) front = FrontMatterMetadata(chapter.markdown);
        first = false;
        std::string normal = chapter.path;
        RayoMd::File::Normalize(normal);
        bookPaths[index] = std::move(normal);
        ParsedFile file;
        file.blocks = &bookFiles_.blocks[index];
        file.notes = &bookFiles_.footnotes[index];
        file.path = chapter.path;
        file.bookIndex = index;
        file.sourceBytes = chapter.markdown.size();
        sourceOfBookFile[index] = static_cast<uint32_t>(files.size());
        files.push_back(std::move(file));
    }
    if (!source.title.empty()) front.title = source.title;
    std::string fallbackTitle;
    for (const std::vector<Block>& blocks : bookFiles_.blocks) {
        if (FirstHeading(blocks, fallbackTitle)) break;
    }
    Describe(fallbackTitle);
    return BuildError::None;
}

std::vector<BandPiece> BandPieces(std::string_view field, const ExportParse& parse, size_t limit) {
    std::vector<BandPiece> pieces;
    size_t shown = 0;
    // Appends what fits of `text`, cut before a character; false when it was cut.
    const auto append = [&](std::string_view text) {
        size_t take = std::min(text.size(), limit - std::min(shown, limit));
        if (take < text.size()) {
            while (take > 0 && (static_cast<unsigned char>(text[take]) & 0xC0) == 0x80) take--;
        }
        if (take > 0) {
            if (pieces.empty() || pieces.back().kind != BandPiece::Text) pieces.push_back({ BandPiece::Text, std::string() });
            pieces.back().text.append(text.data(), take);
        }
        shown += take;
        return take == text.size();
    };
    for (size_t at = 0; at < field.size();) {
        const size_t open = field.find('{', at);
        const size_t close = open == std::string_view::npos ? open : field.find('}', open);
        if (close == std::string_view::npos) {
            append(field.substr(at));
            break;
        }
        if (!append(field.substr(at, open - at))) break;
        const std::string_view name = field.substr(open + 1, close - open - 1);
        bool whole = true;
        if (name == "title") whole = append(parse.title);
        else if (name == "author") whole = append(parse.front.author);
        else if (name == "subject") whole = append(parse.front.subject);
        else if (name == "date") whole = append(parse.front.date);
        else if (name == "page" || name == "pages") {
            pieces.push_back({ name == "page" ? BandPiece::Page : BandPiece::Pages, std::string() });
            shown++;
        } else {
            whole = append(field.substr(open, close + 1 - open));
        }
        if (!whole || shown >= limit) break;
        at = close + 1;
    }
    return pieces;
}

} // namespace TinyPdf::Internal
