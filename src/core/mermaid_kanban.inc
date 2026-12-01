// SPDX-License-Identifier: Apache-2.0

// Included by mermaid.cpp inside its anonymous namespace: kanban boards, columns side by side with
// their cards stacked in them.

constexpr size_t kMaxKanbanColumns = 64;
constexpr size_t kMaxKanbanCards = 1000;
constexpr double kKanbanColumn = 200.0;   // a column's width
constexpr double kKanbanGap = 10.0;       // between columns, between cards, and around them
constexpr double kKanbanPad = 8.0;        // inside a card

enum KanbanPriority : uint8_t { kNoPriority, kVeryHigh, kHigh, kLow, kVeryLow };

struct KanbanItem {
    std::string_view text, ticket, assigned;
    KanbanPriority priority = kNoPriority;
    size_t column = 0;   // a card's column
};

// A card's metadata, "ticket: MC-1, assigned: 'Ana', priority: 'High'", read as Mermaid's YAML flow
// mapping reads it: a value in single or double quotes up to its closing quote (a comma allowed in
// it), else up to the next comma (a quote allowed in it); "label" replaces the card's text; each key
// once at most.
bool KanbanMeta(std::string_view meta, KanbanItem& item) {
    bool labelled = false;
    size_t at = 0;
    const auto blanks = [&]() {
        while (at < meta.size() && IsBlank(meta[at])) at++;
    };
    for (;;) {
        blanks();
        if (at == meta.size()) return true;
        const size_t colon = meta.find(':', at);
        if (colon == std::string_view::npos) return false;
        const std::string_view key = Trim(meta.substr(at, colon - at));
        at = colon + 1;
        blanks();
        std::string_view value;
        if (at < meta.size() && (meta[at] == '\'' || meta[at] == '"')) {
            const size_t close = meta.find(meta[at], at + 1);
            if (close == std::string_view::npos) return false;
            value = meta.substr(at + 1, close - at - 1);
            at = close + 1;
            blanks();
            if (at < meta.size() && meta[at] != ',') return false;
        } else {
            const size_t comma = std::min(meta.find(',', at), meta.size());
            value = Trim(meta.substr(at, comma - at));
            at = comma;
        }
        if (at < meta.size()) at++;   // the comma
        if (value.empty()) return false;
        if (key == "ticket" && item.ticket.empty()) {
            item.ticket = value;
        } else if (key == "assigned" && item.assigned.empty()) {
            item.assigned = value;
        } else if (key == "label" && !labelled) {
            item.text = value;
            labelled = true;
        } else if (key == "priority" && item.priority == kNoPriority) {
            item.priority = value == "Very High" ? kVeryHigh : value == "High" ? kHigh : value == "Low" ? kLow
                : value == "Very Low" ? kVeryLow : kNoPriority;
            if (item.priority == kNoPriority) return false;
        } else {
            return false;
        }
    }
}

// A column or card line: "id[Text]", "[Text]" or "Text", a card's optionally followed by
// "@{ ... }" (KanbanMeta).
bool KanbanLine(std::string_view line, bool card, KanbanItem& item) {
    std::string_view meta;
    const size_t at = line.find("@{");
    if (at != std::string_view::npos) {
        if (!card || line.back() != '}') return false;
        meta = line.substr(at + 2, line.size() - at - 3);
        line = Trim(line.substr(0, at));
    }
    const size_t open = line.find('[');
    if (open != std::string_view::npos) {
        if (line.back() != ']' || (open > 0 && !AllIdChars(line.substr(0, open)))) return false;
        item.text = Trim(line.substr(open + 1, line.size() - open - 2));
    } else {
        item.text = line;
    }
    if (item.text.empty() || item.text.find_first_of("[]{}") != std::string_view::npos) return false;
    return meta.empty() || KanbanMeta(meta, item);
}

// Whether a card's ticket and the one it is assigned to go one over the other: both there, and
// too wide to share a line with a gap between them.
bool KanbanStacked(const Label& ticket, const Label& assigned, double width) {
    return !ticket.text.empty() && !assigned.text.empty() && ticket.width + 12.0 + assigned.width > width;
}

bool DrawKanban(Canvas& canvas, Cursor cursor, double& width, double& height) {
    SvgHost& host = canvas.host;
    const Palette& pal = canvas.palette;
    cursor.SkipBlanks();
    if (!cursor.AtStatementEnd(false)) return false;
    // A column a line as little indented as the first; the lines indented more its cards.
    std::vector<KanbanItem> columns, cards;
    size_t columnIndent = 0;
    while (!cursor.Done()) {
        const std::string_view raw = cursor.Line();
        size_t indent = 0;
        while (indent < raw.size() && (raw[indent] == ' ' || raw[indent] == '\t')) indent++;
        const std::string_view line = Trim(raw);
        if (line.empty() || line.substr(0, 2) == "%%") continue;
        if ((line.substr(0, 8) == "accTitle" || line.substr(0, 8) == "accDescr") && Trim(line.substr(8)).substr(0, 1) == ":") continue;
        KanbanItem item;
        const bool card = !columns.empty() && indent > columnIndent;
        if (!KanbanLine(line, card, item)) return false;
        if (card) {
            if (cards.size() >= kMaxKanbanCards) return false;
            item.column = columns.size() - 1;
            cards.push_back(item);
        } else {
            if (columns.size() >= kMaxKanbanColumns) return false;
            if (columns.empty()) columnIndent = indent;
            columns.push_back(item);
        }
    }
    if (columns.empty()) return false;

    // Sizes: every column as tall as the tallest, its cards stacked under its name.
    const double cardWidth = kKanbanColumn - 2.0 * kKanbanGap, inner = cardWidth - 2.0 * kKanbanPad;
    std::vector<Label> columnLabels(columns.size()), cardLabels(cards.size()), metaLabels(2 * cards.size());
    double headerHeight = 0.0;
    for (size_t k = 0; k < columns.size(); k++) {
        if (!WrapLabel(columns[k].text, kFontSize, kKanbanColumn - 2.0 * kKanbanGap, host, columnLabels[k])) return false;
        headerHeight = std::max(headerHeight, columnLabels[k].height);
    }
    std::vector<double> cardHeights(cards.size()), columnFill(columns.size(), 0.0);
    for (size_t k = 0; k < cards.size(); k++) {
        const KanbanItem& card = cards[k];
        Label& ticket = metaLabels[2 * k];
        Label& assigned = metaLabels[2 * k + 1];
        if (!WrapLabel(card.text, kFontSize, inner, host, cardLabels[k]) || !WrapLabel(card.ticket, kEdgeFontSize, inner, host, ticket) ||
            !WrapLabel(card.assigned, kEdgeFontSize, inner, host, assigned)) {
            return false;
        }
        const double meta = KanbanStacked(ticket, assigned, inner) ? ticket.height + assigned.height : std::max(ticket.height, assigned.height);
        cardHeights[k] = cardLabels[k].height + (meta > 0.0 ? meta + 4.0 : 0.0) + 2.0 * kKanbanPad;
        columnFill[card.column] += cardHeights[k] + kKanbanGap;
    }
    double tallest = 20.0;
    for (double fill : columnFill) tallest = std::max(tallest, fill);
    const double cardsTop = kMargin + kKanbanGap + headerHeight + kKanbanGap;
    const double columnHeight = cardsTop - kMargin + tallest;
    width = kMargin + static_cast<double>(columns.size()) * (kKanbanColumn + kKanbanGap) - kKanbanGap + kMargin;
    height = kMargin + columnHeight + kMargin;

    std::string& out = canvas.body;
    canvas.painted = true;
    for (size_t k = 0; k < columns.size(); k++) {
        const double x = kMargin + static_cast<double>(k) * (kKanbanColumn + kKanbanGap);
        const uint32_t colour = SeriesColour(pal, k), fill = Mix(colour, 0xFFFFFF, 0.75);
        Rect(out, x, kMargin, kKanbanColumn, columnHeight);
        NumAttr(out, "rx", 5.0);
        PaintAttr(out, "fill", fill);
        PaintAttr(out, "stroke", colour);
        out.append("/>\n", 3);
        AddCluster(canvas, x, kMargin, kKanbanColumn, columnHeight);
        LabelLines(canvas, columnLabels[k], x + kKanbanColumn / 2.0, kMargin + kKanbanGap, kMiddle, TextOn(pal, fill));
    }
    // Cards: a box each, a bar on its left edge in its priority's colour, its ticket and the one
    // it is assigned to under its text.
    const uint32_t cardFill = Mix(pal.nodeFill, 0xFFFFFF, 0.7);
    std::vector<double> next(columns.size(), cardsTop);
    for (size_t k = 0; k < cards.size(); k++) {
        const KanbanItem& card = cards[k];
        const double x = kMargin + static_cast<double>(card.column) * (kKanbanColumn + kKanbanGap) + kKanbanGap;
        const double y = next[card.column], h = cardHeights[k];
        next[card.column] += h + kKanbanGap;
        Rect(out, x, y, cardWidth, h);
        NumAttr(out, "rx", 3.0);
        PaintAttr(out, "fill", cardFill);
        PaintAttr(out, "stroke", pal.nodeStroke);
        out.append("/>\n", 3);
        if (card.priority != kNoPriority) {
            const uint32_t bar = card.priority == kVeryHigh ? pal.critical : card.priority == kHigh ? Mix(pal.critical, 0xFFFFFF, 0.45)
                : card.priority == kLow ? Mix(pal.accent, 0xFFFFFF, 0.35) : Mix(pal.muted, 0xFFFFFF, 0.5);
            FilledRect(out, x, y, 4.0, h, bar);
        }
        Geometry* geometry = canvas.geometry;
        const int node = geometry ? static_cast<int>(geometry->nodes.size()) : -1;
        const Label& ticket = metaLabels[2 * k];
        const Label& assigned = metaLabels[2 * k + 1];
        LabelLines(canvas, cardLabels[k], x + kKanbanPad, y + kKanbanPad, kStart, TextOn(pal, cardFill), {}, node);
        const double metaTop = y + kKanbanPad + cardLabels[k].height + 4.0;
        LabelLines(canvas, ticket, x + kKanbanPad, metaTop, kStart, pal.muted, {}, node);
        LabelLines(canvas, assigned, x + cardWidth - kKanbanPad, metaTop + (KanbanStacked(ticket, assigned, inner) ? ticket.height : 0.0),
                   kEnd, pal.muted, {}, node);
        AddNode(canvas, x, y, cardWidth, h, Geometry::kRect);
        if ((k & 63) == 63 && host.Cancelled()) return false;
    }
    return true;
}
