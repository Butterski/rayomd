// SPDX-License-Identifier: Apache-2.0

// Included by mermaid.cpp inside its anonymous namespace: timelines, periods side by side with
// their events stacked under them, grouped in sections.

constexpr size_t kMaxTimelinePeriods = 256;
constexpr size_t kMaxTimelineEvents = 2000;
constexpr double kTimelineColumn = 150.0;   // a period's box and its events', wider for a long word
constexpr double kTimelineGap = 20.0;       // between columns, and between stacked boxes
constexpr double kTimelinePad = 10.0;       // inside a box

// The events of a line from its first ':': each after a ':' and a blank, to the next such ':'
// (a ':' that text follows stays in the event), none empty.
bool TimelineEvents(std::string_view rest, std::vector<std::string_view>& events) {
    size_t at = 0;
    while (at < rest.size()) {
        if (at + 1 < rest.size() && !IsBlank(rest[at + 1])) return false;
        size_t end = at + 1;
        while (end < rest.size() && !(rest[end] == ':' && (end + 1 == rest.size() || IsBlank(rest[end + 1])))) end++;
        const std::string_view event = Trim(rest.substr(at + 1, end - at - 1));
        if (event.empty() || events.size() >= kMaxTimelineEvents) return false;
        events.push_back(event);
        at = end;
    }
    return true;
}

bool DrawTimeline(Canvas& canvas, Cursor cursor, double& width, double& height) {
    SvgHost& host = canvas.host;
    const Palette& pal = canvas.palette;
    cursor.SkipBlanks();
    TakeKeyword(cursor, "LR", false);
    if (!cursor.AtStatementEnd(false)) return false;
    std::string_view titleText;
    std::vector<ChartGroup> sections, periods;
    std::vector<std::string_view> events;
    std::string_view line;
    while (ChartStatement(cursor, line, titleText)) {
        if (line[0] == '#') continue;   // Mermaid's comment
        Cursor c{ line.data(), line.data() + line.size() };
        if (TakeKeyword(c, "section", false)) {
            const std::string_view name = Trim(std::string_view(c.at, static_cast<size_t>(c.end - c.at)));
            if (name.empty() || name.find(':') != std::string_view::npos || (!periods.empty() && sections.empty())) return false;
            sections.emplace_back();
            sections.back().name = name;
            sections.back().first = periods.size();
            continue;
        }
        // Mermaid's accessible description block, which a period cannot be: refused, not drawn.
        if ((line.substr(0, 8) == "accTitle" || line.substr(0, 8) == "accDescr") && Trim(line.substr(8)).substr(0, 1) == "{") return false;
        // "period : event : event", or ": event" for the period before.
        const size_t colon = std::min(line.find(':'), line.size());
        if (colon > 0) {
            if (periods.size() >= kMaxTimelinePeriods || line.substr(0, colon).find('#') != std::string_view::npos) return false;
            periods.emplace_back();
            ChartGroup& period = periods.back();
            period.name = Trim(line.substr(0, colon));
            period.section = sections.empty() ? 0 : sections.size() - 1;
            period.first = events.size();
            if (!sections.empty()) sections.back().count++;
        }
        if (periods.empty()) return false;
        const size_t before = events.size();
        if (!TimelineEvents(line.substr(colon), events)) return false;
        periods.back().count += events.size() - before;
    }
    if (periods.empty()) return false;

    // Sizes: a column as wide as its widest box needs (a word longer than the wrap), at least
    // kTimelineColumn.
    const double wrap = kTimelineColumn - 2.0 * kTimelinePad;
    Label title;
    std::vector<Label> eventLabels(events.size());
    if (!SetLabel(titleText, kTitleSize, host, title)) return false;
    std::vector<double> lefts(periods.size() + 1, kMargin);
    double periodHeight = 0.0, sectionHeight = 0.0;
    for (size_t k = 0; k < periods.size(); k++) {
        ChartGroup& period = periods[k];
        if (!WrapLabel(period.name, kFontSize, wrap, host, period.label)) return false;
        double column = std::max(kTimelineColumn, period.label.width + 2.0 * kTimelinePad);
        for (size_t e = period.first; e < period.first + period.count; e++) {
            if (!WrapLabel(events[e], kEdgeFontSize, wrap, host, eventLabels[e])) return false;
            column = std::max(column, eventLabels[e].width + 2.0 * kTimelinePad);
        }
        periodHeight = std::max(periodHeight, period.label.height + 2.0 * kTimelinePad);
        lefts[k + 1] = lefts[k] + column + kTimelineGap;
    }
    const auto left = [&](size_t k) { return lefts[k]; };
    for (ChartGroup& section : sections) {
        if (section.count == 0) continue;
        const double span = left(section.first + section.count) - kTimelineGap - left(section.first);
        if (!WrapLabel(section.name, kFontSize, span - 2.0 * kTimelinePad, host, section.label)) return false;
        sectionHeight = std::max(sectionHeight, section.label.height + 2.0 * kTimelinePad);
    }
    const double right = left(periods.size()) - kTimelineGap;
    const double sectionTop = kMargin + (title.text.empty() ? 0.0 : title.height + 10.0);
    const double periodTop = sectionTop + (sectionHeight > 0.0 ? sectionHeight + kTimelineGap / 2.0 : 0.0);
    const double lineY = periodTop + periodHeight + kTimelineGap, eventTop = lineY + kTimelineGap;
    width = std::max(right + kTimelineGap, kMargin + title.width) + kMargin;
    height = lineY + kArrowHalfWidth + kMargin;

    std::string& out = canvas.body;
    canvas.painted = true;   // boxes and the line in palette colours
    LabelLines(canvas, title, width / 2.0, kMargin, kMiddle, pal.text);
    const auto box = [&](const Label& label, double x, double y, double boxWidth, double boxHeight, uint32_t fill, bool node) {
        Rect(out, x, y, boxWidth, boxHeight);
        NumAttr(out, "rx", 5.0);
        PaintAttr(out, "fill", fill);
        PaintAttr(out, "stroke", Mix(fill, pal.text, 0.25));
        out += "/>\n";
        Geometry* geometry = canvas.geometry;
        CentredLabel(canvas, label, x + boxWidth / 2.0, y + boxHeight / 2.0, TextOn(pal, fill), {},
                     node && geometry ? static_cast<int>(geometry->nodes.size()) : -1);
        if (node) AddNode(canvas, x, y, boxWidth, boxHeight, Geometry::kRect);
        else AddCluster(canvas, x, y, boxWidth, boxHeight);
    };
    for (size_t s = 0; s < sections.size(); s++) {
        const ChartGroup& section = sections[s];
        if (section.count == 0) continue;
        box(section.label, left(section.first), sectionTop, left(section.first + section.count) - kTimelineGap - left(section.first),
            sectionHeight, SeriesColour(pal, s), false);
    }
    // A column a period: a line from its box down through its events, drawn under them.
    for (size_t k = 0; k < periods.size(); k++) {
        const ChartGroup& period = periods[k];
        double y = eventTop;
        for (size_t e = period.first; e < period.first + period.count; e++) y += eventLabels[e].height + 2.0 * kTimelinePad + kTimelineGap / 2.0;
        if (period.count > 0) y -= kTimelineGap / 2.0;
        height = std::max(height, y + kMargin);
        const double cx = (left(k) + left(k + 1) - kTimelineGap) / 2.0;
        Line(out, { cx, periodTop + periodHeight }, { cx, period.count > 0 ? y : lineY }, pal.line, 1.0, "4 3");
    }
    Line(out, { kMargin, lineY }, { right + kTimelineGap - kArrowLength + 1.0, lineY }, pal.line, 2.0);
    ArrowHead(out, { right + kTimelineGap, lineY }, 1.0, 0.0, pal.line);
    for (size_t k = 0; k < periods.size(); k++) {
        const ChartGroup& period = periods[k];
        const uint32_t colour = SeriesColour(pal, sections.empty() ? k : period.section);
        const double column = left(k + 1) - kTimelineGap - left(k);
        box(period.label, left(k), periodTop, column, periodHeight, colour, true);
        double y = eventTop;
        for (size_t e = period.first; e < period.first + period.count; e++) {
            const double boxHeight = eventLabels[e].height + 2.0 * kTimelinePad;
            box(eventLabels[e], left(k), y, column, boxHeight, Mix(colour, 0xFFFFFF, 0.6), true);
            y += boxHeight + kTimelineGap / 2.0;
        }
        if (host.Cancelled()) return false;
    }
    return true;
}
