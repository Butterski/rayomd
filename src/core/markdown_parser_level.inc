// SPDX-License-Identifier: Apache-2.0

// The body of ParseMarkdownImpl (markdown_parser.cpp), one level of a document: included there as
// ParseMarkdownImpl itself with RAYOMD_SESSION_LEVEL 0, and in builds with RAYOMD_BUILD_SESSION a
// second time with 1 as ParseSessionDocument, the document level of a BuildSession's build, whose
// block loop goes on from the last build's (session_parse.h). Hooks in the one copy changed what GCC
// made of the other's (+0.4 to 0.8 % instructions on BuildPdf in the engine library); the copy
// every other parse runs is the same code as without sessions.

#if !RAYOMD_SESSION_LEVEL
    LevelLines level(depth);
    std::vector<LineInfo>& infos = level.infos;
    std::vector<std::string_view>& nested = level.nested;
    infos.clear();
    infos.reserve(lines.size());
    bool hasMathOpeners = false;
    for (std::string_view line : lines) {
        LineInfo& info = infos.emplace_back();
        ClassifyLine(line, info);
        hasMathOpeners = hasMathOpeners || info.kind == LineKind::MathOpen;
    }
    if (hasMathOpeners) ResolveMathOpeners(lines, infos);

    ReferenceDefinitions definitions;
    // Lines that are a link definition (1) or a footnote definition (2), which leave the text.
    std::vector<unsigned char> suppressed;
    if (notes != nullptr && depth == 0) notes->possible = definitionSyntax;
    // Text that may refer to a footnote waits in headings and tables until all are known.
    const bool notesPossible = notes != nullptr && notes->possible;
    const size_t firstNote = notes != nullptr ? notes->found.size() : 0;
    if (definitionSyntax) {
        suppressed.assign(lines.size(), 0);
        std::string_view activeFence;
        for (size_t index = 0; index < lines.size();) {
            if (infos[index].kind == LineKind::Fence) {
                if (activeFence.empty()) activeFence = infos[index].text;
                else if (IsMatchingClosingFence(infos[index], activeFence)) activeFence = {};
                index++;
                continue;
            }
            if (!activeFence.empty()) {
                index++;
                continue;
            }
            std::string_view ignoredIndented;
            if (RemoveIndentLevel(lines[index], ignoredIndented)) {
                index++;
                continue;
            }
            const std::string_view head = infos[index].trimmed;
            if (notes != nullptr && head.size() > 4 && head[0] == '[' && head[1] == '^') {
                const size_t noteLines = ReadFootnoteDefinition(lines, index, IsTextLine, &infos, *notes);
                if (noteLines != 0) {
                    for (size_t offset = 0; offset < noteLines; offset++) suppressed[index + offset] = 2;
                    index += noteLines;
                    continue;
                }
            }
            std::string label;
            ReferenceDefinition definition;
            size_t consumed = 0;
            if (ParseReferenceDefinition(lines, index, label, definition, consumed)) {
                definitions.emplace(std::move(label), std::move(definition));
                for (size_t offset = 0; offset < consumed; offset++) suppressed[index + offset] = 1;
                index += consumed;
                continue;
            }
            index++;
        }
    }
#else
    // The document's lines and classes in the record this parse leaves, those the edit left alone
    // shifted from the last build's (session_parse.cpp's ClassifyInSession).
    ReferenceDefinitions definitions;
    const bool definitionSyntax = DefinitionSyntaxInSession(markdown);
    notes->possible = definitionSyntax;
    const bool notesPossible = notes->possible;
    const size_t firstNote = notes->found.size();
    LineChange change;
    ParseLines& level = ClassifyInSession(markdown, definitionSyntax, definitions, *notes, change);
    std::vector<std::string_view>& lines = level.lines;
    std::vector<LineInfo>& infos = level.infos;
    std::vector<std::string_view> nested;
    std::vector<unsigned char>& suppressed = NextRecord(*tSessionDocument).suppressed;
#endif
    // The footnotes defined at this level, parsed once its link definitions are known.
    if (notes != nullptr && notes->found.size() > firstNote) DefineFootnotes(firstNote, definitions, depth, *notes);
    auto isSuppressed = [&](size_t index) {
        return !suppressed.empty() && suppressed[index] != 0;
    };

    std::vector<Block> blocks;
#if !RAYOMD_SESSION_LEVEL
    blocks.reserve(std::min(lines.size(), std::max<size_t>(8, lines.size() / 2)));
#endif
    size_t i = 0;
    // The HTML elements HTML blocks left open at this level, and where each HTML block's blocks
    // are with the alignment those elements give the blocks after it (Html::ApplyAlignments).
    Html::HtmlState htmlState;
    std::vector<Html::Alignment> alignments;

    if (!infos.empty() && infos[0].trimmed == "---") {
        size_t frontMatterEnd = 1;
        while (frontMatterEnd < infos.size() &&
            infos[frontMatterEnd].trimmed != "---" &&
            infos[frontMatterEnd].trimmed != "...") {
            frontMatterEnd++;
        }
        if (frontMatterEnd < infos.size()) i = frontMatterEnd + 1;
    }
#if RAYOMD_SESSION_LEVEL
    i = BeginInSession(lines, suppressed, definitions, definitionSyntax, i, change, notes);
    // A parse that does not go on from the last one's makes all of the document's blocks.
    if (!ParseReuses(*tSessionDocument)) blocks.reserve(std::min(lines.size(), std::max<size_t>(8, lines.size() / 2)));
#endif

    const bool stampLines = depth == 0;
    size_t stamped = 0;
    size_t passStart = i;
    // Line i is a '-' alone that ended the list item before it: an empty item, no text or heading.
    bool emptyItem = false;
    while (i < lines.size()) {
        if (stampLines) {
            if (blocks.size() > stamped) StampSourceLines(blocks, stamped, passStart, i);
            passStart = i;
        }
#if RAYOMD_SESSION_LEVEL
        if (DocumentPass(*tSessionDocument, i, blocks.size(), htmlState.depth == 0 && !emptyItem)) break;
#endif
        if (isSuppressed(i)) {
            i++;
            continue;
        }
        const LineInfo& info = infos[i];
        std::string_view line = lines[i];
        std::string_view trimmed = info.trimmed;
        if (info.kind == LineKind::Empty) {
            i++;
            continue;
        }

        int setextLevel = 0;
        if (info.kind == LineKind::Plain && !emptyItem && i + 1 < lines.size() && !isSuppressed(i + 1) &&
            ParseSetextUnderline(lines[i + 1], setextLevel)) {
            if (notesPossible && trimmed.find("[^") != std::string_view::npos) {
                AppendPendingHeading(blocks, setextLevel, trimmed, definitions, *notes);
                i += 2;
                continue;
            }
            bool headingHasMath = false;
            std::string heading = definitions.empty() || trimmed.find('[') == std::string_view::npos ?
                StripInlineMarkdownKeepMath(trimmed, headingHasMath) :
                StripInlineMarkdownKeepMath(ResolveReferenceLinks(trimmed, definitions), headingHasMath);
            Block& block = AppendBlock(blocks, BlockType::Heading);
            block.level = setextLevel;
            block.text = std::move(heading);
            block.hasMath = headingHasMath;
            if (trimmed.back() == '}') NoteHeading(block, trimmed);
            i += 2;
            continue;
        }

        std::string_view indentedContent;
        if (RemoveIndentLevel(line, indentedContent)) {
            std::vector<std::string_view> codeLines;
            while (i < lines.size()) {
                std::string_view content;
                if (RemoveIndentLevel(lines[i], content)) {
                    codeLines.push_back(content);
                    i++;
                    continue;
                }
                if (infos[i].kind == LineKind::Empty) {
                    codeLines.push_back({});
                    i++;
                    continue;
                }
                break;
            }
            while (!codeLines.empty() && codeLines.back().empty()) codeLines.pop_back();
            std::string text;
            for (size_t codeIndex = 0; codeIndex < codeLines.size(); codeIndex++) {
                if (codeIndex) text.push_back('\n');
                text.append(codeLines[codeIndex]);
            }
            AppendBlock(blocks, BlockType::Code).text = std::move(text);
            continue;
        }

        if (!definitions.empty() && line.find("![") != std::string_view::npos) {
            std::string resolvedLine = ResolveReferenceLinks(line, definitions);
            ImageSyntax resolvedImage;
            if (ParseStandaloneImage(resolvedLine, &resolvedImage)) {
                blocks.push_back(ImageBlock(std::move(resolvedImage)));
                i++;
                continue;
            }
        }

        if (info.kind == LineKind::Fence) {
            std::string_view fence = info.text;
            const std::string_view infoString = trimmed.substr(fence.size());
            const bool mathFence = IsMathFenceInfo(infoString);
            const size_t firstContent = i + 1;
            i++;
            while (i < lines.size() && !IsMatchingClosingFence(infos[i], fence)) i++;
            const size_t contentEnd = i;
            const bool closed = i < lines.size();
            if (i < lines.size()) i++;
            if (mathFence && closed) {
                // ```math ... ``` is display math. An unterminated or empty math
                // fence stays the code block it has always been.
                std::string tex = JoinTrimmedLines(infos, firstContent, contentEnd);
                if (!tex.empty()) {
                    AppendBlock(blocks, BlockType::MathBlock).text = std::move(tex);
                    continue;
                }
            }
            Block& code = AppendBlock(blocks, BlockType::Code);
            FenceText(lines, firstContent, contentEnd, code.text);
            if (!infoString.empty()) {
                code.codeLanguage = FenceLanguage(infoString);
                if (infoString.back() == '}') NoteListing(blocks, infoString);
            }
            continue;
        }

        if (info.kind == LineKind::Math) {
            AppendBlock(blocks, BlockType::MathBlock).text = ToString(info.text);
            i++;
            continue;
        }

        if (info.kind == LineKind::MathOpen) {
            std::string_view lastContent;
            size_t close = FindMathBlockClose(infos, i, lastContent);
            if (close != std::string_view::npos) {
                std::string text = ToString(info.text);
                std::string body = JoinTrimmedLines(infos, i + 1, close);
                if (!body.empty()) {
                    if (!text.empty()) text += "\n";
                    text += body;
                }
                if (!lastContent.empty()) {
                    if (!text.empty()) text += "\n";
                    text.append(lastContent.data(), lastContent.size());
                }
                Block& formula = AppendBlock(blocks, BlockType::MathBlock);
                formula.text = std::move(text);
                if (infos[close].trimmed.back() == '}') NoteFormula(formula, infos[close].trimmed);
                i = close + 1;
                continue;
            }
            // Only an opener that ResolveMathOpeners skipped can get here without a
            // closing line (it follows a fence marker that turned out to be indented
            // code). Keep the line as paragraph text.
            infos[i].kind = LineKind::Plain;
        }

        std::vector<int> aligns;
        if (IsTableStart(lines, i, &aligns)) {
            // The rows go into the table in place: nothing else is appended to `blocks` meanwhile.
            TableRows& rows = AppendBlock(blocks, BlockType::Table).rows;
            rows = TableRows(lines[i], std::move(aligns));
            std::vector<TableRows::Special> special;
            // A table that may refer to a footnote, one with a "[^" in a line it takes, keeps its
            // cells as Markdown, formulas included, until all footnotes are known; its formulas are
            // then found once its rows are read. (A look for "[^" up to the next block, past the
            // rows a spent ParseBudget leaves out, made tables in one run of lines quadratic.)
            const size_t start = i;
            bool notesPending = notesPossible && (LineMayReferToNote(lines[i]) || LineMayReferToNote(lines[i + 1]));
            // Reference links resolve cell by cell, so a link target cannot split a row.
            const auto finishRow = [&](std::string_view rowLine) {
                const size_t row = rows.size() - 1;
                if (!definitions.empty() && rowLine.find('[') != std::string_view::npos) {
                    for (size_t column = 0; column < rows.Columns(); column++) {
                        const std::string_view cell = rows[row][column];
                        if (cell.find('[') != std::string_view::npos) rows.Set(row, column, ResolveReferenceLinks(cell, definitions));
                    }
                }
                if (!notesPossible) FindTableMath(rowLine, row, rows, special);
                else if (!notesPending) notesPending = LineMayReferToNote(rowLine);
            };
            finishRow(lines[i]);
            i += 2;

            // As in GFM, the rows go on up to a blank line or the start of another block, and
            // every row has the cells of the header: missing ones are empty, extra ones dropped.
            // The empty cells come from the document's budget (ParseBudget); a row that would
            // pass it ends the table, and the lines from it on are text, as in cmark-gfm.
            ParseBudget* const budget = ParseBudget::Current();
            size_t ownCells = ParseBudget::kPaddedCells;
            size_t& cellsLeft = budget != nullptr ? budget->paddedCells : ownCells;
            while (i < lines.size() && infos[i].kind == LineKind::Plain && !isSuppressed(i)) {
                if (!rows.AddLine(lines[i], cellsLeft)) break;
                finishRow(lines[i]);
                i++;
            }
            if (notesPossible && !notesPending) FindTableMathAfterRows(lines, start, rows, special);

            if (notesPending) {
                blocks.back().notesPending = 1;
                notes->pending = true;
            } else if (!special.empty()) {
                // A table with formulas shows its other cells as plain text.
                rows.ShowPlain(special);
                blocks.back().hasMath = true;
            }
            continue;
        }

        if (info.kind == LineKind::Heading) {
            if (notesPossible && info.text.find("[^") != std::string_view::npos) {
                AppendPendingHeading(blocks, info.level, info.text, definitions, *notes);
                i++;
                continue;
            }
            bool headingHasMath = false;
            std::string heading = definitions.empty() || info.text.find('[') == std::string_view::npos ?
                StripInlineMarkdownKeepMath(info.text, headingHasMath) :
                StripInlineMarkdownKeepMath(ResolveReferenceLinks(info.text, definitions), headingHasMath);
            Block& block = AppendBlock(blocks, BlockType::Heading);
            block.level = info.level;
            block.text = std::move(heading);
            block.hasMath = headingHasMath;
            if (!info.text.empty() && info.text.back() == '}') NoteHeading(block, info.text);
            i++;
            continue;
        }

        if (info.kind == LineKind::Rule) {
            AppendBlock(blocks, BlockType::Rule);
            i++;
            continue;
        }

        if (info.kind == LineKind::PageBreak) {
            AppendBlock(blocks, BlockType::PageBreak);
            i++;
            continue;
        }

        if (info.kind == LineKind::HtmlComment) {
            // Not shown: everything up to the "-->" that closes it, or to the end of the
            // document when none does, as in CommonMark. Text after "-->" on that line is.
            size_t end = i;
            size_t close = std::string_view::npos;
            for (; end < lines.size(); end++) {
                const std::string_view text = lines[end];
                close = text.find("-->", end == i ? text.find("<!--") + 2 : 0);
                if (close != std::string_view::npos) break;
            }
            if (end < lines.size()) {
                const std::string_view rest = TrimView(lines[end].substr(close + 3));
                if (!rest.empty()) {
                    AppendBlock(blocks, BlockType::Paragraph).text = ToString(rest);
                    NoteText(rest);
                }
            }
            i = end + 1;
            continue;
        }

        if (info.kind == LineKind::HtmlBlock) {
            i = Html::MapBlockLines(lines, i, info.level, htmlState, blocks, alignments);
            continue;
        }

        if (info.kind == LineKind::Image) {
            ImageSyntax image;
            ParseStandaloneImage(line, &image);
            blocks.push_back(ImageBlock(std::move(image)));
            i++;
            continue;
        }

        if (emptyItem || info.kind == LineKind::Bullet || info.kind == LineKind::Numbered) {
            // Built in place: nothing else is appended to `blocks` while `item` is in use.
            Block& item = AppendBlock(blocks, info.kind == LineKind::Numbered ? BlockType::Numbered : BlockType::Bullet);
            item.level = emptyItem ? std::min(4, CountIndent(line) / 4) : info.level;
            emptyItem = false;
            item.number = info.number;
            int baseIndent = LeadingColumns(line);
            const int contentColumn = ListItemContentColumn(line, info.kind != LineKind::Numbered);
            // "[ ]", "[x]" or "[X]" and white space before the text make a task list item.
            std::string_view first = info.text;
            if (first.size() >= 4 && first[0] == '[' && first[2] == ']' && (first[3] == ' ' || first[3] == '\t') &&
                (first[1] == ' ' || first[1] == 'x' || first[1] == 'X')) {
                item.task = first[1] == ' ' ? 1 : 2;
                first = LTrimView(first.substr(4));
            }
            nested.assign(1, first);
            bool sawBlank = false;
            i++;
            while (i < lines.size()) {
                if (isSuppressed(i)) {
                    i++;
                    continue;
                }
                if (infos[i].kind == LineKind::Empty) {
                    nested.insert(nested.end(), 2, std::string_view(""));
                    sawBlank = true;
                    i++;
                    continue;
                }
                const int continuationIndent = LeadingColumns(lines[i]);
                // A list item that does not reach this item's content column is a sibling or
                // belongs to an outer list; one that does is nested in this item.
                if ((infos[i].kind == LineKind::Bullet || infos[i].kind == LineKind::Numbered) &&
                    continuationIndent < contentColumn) break;
                emptyItem = infos[i].trimmed == "-" && continuationIndent < std::min(contentColumn, 4);
                if (emptyItem) break;
                bool indented = continuationIndent > baseIndent;
                if (!indented && (sawBlank || IsBlockStart(infos[i]))) break;
                std::string_view continuation = indented ?
                    StripLeadingColumns(lines[i], contentColumn) : infos[i].trimmed;
                // Into the line that blank lines, or a marker with nothing after it, left empty.
                if (nested.back().empty()) nested.back() = continuation;
                else nested.push_back(continuation);
                sawBlank = false;
                i++;
            }
            std::string resolved;
            const bool rewrite = !definitions.empty() && AnyLineHas(nested, "[");
            if (rewrite) {
                resolved = ResolveReferenceLinks(JoinLines(nested), definitions);
                SplitLineViews(resolved, nested);
            }
            if (depth < 8) {
                // Blank lines after the item's only line are skipped by the nested parse.
                size_t count = nested.size();
                while (count > 1 && nested[count - 1].empty()) count--;
                if (count == 1 && IsSingleParagraphLine(nested[0])) {
                    item.text.assign(nested[0].data(), nested[0].size());
                    NoteText(nested[0]);
                } else {
                    if (!rewrite && SplitsOtherwise(nested)) {
                        resolved = JoinLines(nested);
                        SplitLineViews(resolved, nested);
                    }
                    item.children = ParseMarkdownImpl(nested, definitionSyntax && AnyLineHas(nested, "]:"), depth + 1, notes);
                }
            } else {
                item.text = StripInlineMarkdown(rewrite ? resolved : JoinLines(nested));
            }
            if (!item.children.empty() && item.children.front().type == BlockType::Paragraph) {
                item.text = std::move(item.children.front().text);
                item.children.erase(item.children.begin());
            }
            continue;
        }

        if (info.kind == LineKind::Quote) {
            nested.clear();
            bool allowLazyContinuation = true;
            while (i < lines.size()) {
                if (infos[i].kind == LineKind::Quote) {
                    std::string_view quoted = StripQuoteMarker(lines[i]);
                    if (nested.size() == 1 && nested[0].empty()) nested[0] = quoted;    // blank lines at its start
                    else nested.push_back(quoted);
                    allowLazyContinuation = !TrimView(quoted).empty();
                    i++;
                    continue;
                }
                // A footnote definition starts a block of its own, which no lazy line can go into.
                if (allowLazyContinuation && infos[i].kind == LineKind::Plain && (suppressed.empty() || suppressed[i] != 2)) {
                    nested.push_back(lines[i]);
                    i++;
                    continue;
                }
                break;
            }
            // The marker on the first line: in Obsidian's dialect a callout at any level that parses its
            // content, else a GitHub alert at the top level, which names itself before references
            // resolve: its marker looks like one.
            std::string calloutTitle;
            std::string rewritten;
            uint8_t alert = 0;
            bool rewrite = false;
            if (ObsidianDialect()) {
                rewrite = depth < 8;
                if (rewrite) {
                    rewritten = JoinLines(nested);
                    alert = TakeCallout(rewritten, calloutTitle);
                }
            } else if (depth == 0) {
                alert = TakeAlertMarker(nested);
            }
            if (!definitions.empty() && (rewrite || AnyLineHas(nested, "["))) {
                rewritten = ResolveReferenceLinks(rewrite ? rewritten : JoinLines(nested), definitions);
                rewrite = true;
            }
            if (rewrite) SplitLineViews(rewritten, nested);
            Block& quote = AppendBlock(blocks, BlockType::Quote);
            quote.alert = alert;
            if (depth < 8) {
                if (nested.size() == 1 && IsSingleParagraphLine(nested[0])) {
                    AppendBlock(quote.children, BlockType::Paragraph).text.assign(nested[0].data(), nested[0].size());
                    NoteText(nested[0]);
                } else {
                    if (!rewrite && SplitsOtherwise(nested)) {
                        rewritten = JoinLines(nested);
                        SplitLineViews(rewritten, nested);
                        rewrite = true;
                    }
                    quote.children = ParseMarkdownImpl(nested, definitionSyntax && AnyLineHas(nested, "]:"), depth + 1, notes);
                }
            }
            if (quote.children.empty()) quote.text = StripInlineMarkdown(rewrite ? rewritten : JoinLines(nested));
            if (!calloutTitle.empty()) quote.text = std::move(calloutTitle);
            continue;
        }

        std::string paragraph;
        // Line i was checked above and starts no table; only the lines after it can.
        const size_t paragraphStart = i;
        while (i < lines.size() && !isSuppressed(i) && !IsBlockStart(infos[i]) &&
            (i == paragraphStart || !IsTableStart(lines, i))) {
            i++;
        }
        if (i != paragraphStart) {
            JoinParagraph(lines, infos, paragraphStart, i, paragraph);
        } else {
            paragraph = ToString(trimmed);
            NoteText(trimmed);
            i++;
        }
        if (!definitions.empty() && paragraph.find('[') != std::string::npos) paragraph = ResolveReferenceLinks(paragraph, definitions);
        // A paragraph of only images (a row of them) or only an <a id>: html.cpp's.
        if ((paragraph[0] == '<' || paragraph[0] == '!' || paragraph[0] == '[') && Html::MapParagraph(paragraph, blocks)) {
            continue;
        }
        AppendBlock(blocks, BlockType::Paragraph).text = std::move(paragraph);
    }
    if (stampLines && blocks.size() > stamped) StampSourceLines(blocks, stamped, passStart, i);
    if (!alignments.empty()) Html::ApplyAlignments(blocks, alignments);
#if RAYOMD_SESSION_LEVEL
    EndInSession(blocks, i, definitions, notes);
#endif

    return blocks;
