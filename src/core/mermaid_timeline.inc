// SPDX-License-Identifier: Apache-2.0

// Included by mermaid.cpp inside its anonymous namespace: timelines, periods side by side with
// their events stacked under them, grouped in sections.

constexpr size_t kMaxTimelinePeriods = 256;
constexpr size_t kMaxTimelineEvents = 2000;
constexpr double kTimelineColumn = 150.0;   // a period's box and its events', wider for a long word
constexpr double kTimelineGap = 20.0;       // between columns, and between stacked boxes
constexpr double kTimelinePad = 10.0;       // inside a box

struct TimelinePeriod {
    std::string_view text;
    size_t section = 0;
    size_t firstEvent = 0, events = 0;
    Label label;
};

struct TimelineSection {
    std::string_view name;
    size_t first = 0, periods = 0;
    Label label;
};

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
    std::vector<TimelineSection> sections;
    std::vector<TimelinePeriod> periods;
    std::vector<std::string_view> events;
    while (!cursor.Done()) {
        const std::string_view line = Trim(cursor.Line());
        if (line.empty() || line[0] == '#' || line.substr(0, 2) == "%%" || IsAccessibilityLine(line)) continue;
        Cursor c{ line.data(), line.data() + line.size() };
        if (TakeKeyword(c, "title", false)) {
            titleText = Trim(std::string_view(c.at, static_cast<size_t>(c.end - c.at)));
            continue;
        }
        if (TakeKeyword(c, "section", false)) {
            const std::string_view name = Trim(std::string_view(c.at, static_cast<size_t>(c.end - c.at)));
            if (name.empty() || name.find(':') != std::string_view::npos || (!periods.empty() && sections.empty())) return false;
            sections.emplace_back();
            sections.back().name = name;
            sections.back().first = periods.size();
            continue;
        }
        // "period : event : event", or ": event" for the period before.
        const size_t colon = std::min(line.find(':'), line.size());
        if (colon > 0) {
            if (periods.size() >= kMaxTimelinePeriods || line.substr(0, colon).find('#') != std::string_view::npos) return false;
            periods.emplace_back();
            TimelinePeriod& period = periods.back();
            period.text = Trim(line.substr(0, colon));
            period.section = sections.empty() ? 0 : sections.size() - 1;
            period.firstEvent = events.size();
            if (!sections.empty()) sections.back().periods++;
        }
        if (periods.empty()) return false;
        const size_t before = events.size();
        if (!TimelineEvents(line.substr(colon), events)) return false;
        periods.back().events += events.size() - before;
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
        TimelinePeriod& period = periods[k];
        if (!WrapLabel(period.text, kFontSize, wrap, host, period.label)) return false;
        double column = std::max(kTimelineColumn, period.label.width + 2.0 * kTimelinePad);
        for (size_t e = period.firstEvent; e < period.firstEvent + period.events; e++) {
            if (!WrapLabel(events[e], kEdgeFontSize, wrap, host, eventLabels[e])) return false;
            column = std::max(column, eventLabels[e].width + 2.0 * kTimelinePad);
        }
        periodHeight = std::max(periodHeight, period.label.height + 2.0 * kTimelinePad);
        lefts[k + 1] = lefts[k] + column + kTimelineGap;
    }
    const auto left = [&](size_t k) { return lefts[k]; };
    for (TimelineSection& section : sections) {
        if (section.periods == 0) continue;
        const double span = left(section.first + section.periods) - kTimelineGap - left(section.first);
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
        if (geometry) (node ? geometry->nodes : geometry->clusters).push_back({ x, y, boxWidth, boxHeight, node ? Geometry::kRect : -1 });
    };
    for (size_t s = 0; s < sections.size(); s++) {
        const TimelineSection& section = sections[s];
        if (section.periods == 0) continue;
        box(section.label, left(section.first), sectionTop, left(section.first + section.periods) - kTimelineGap - left(section.first),
            sectionHeight, SeriesColour(pal, s), false);
    }
    // A column a period: a line from its box down through its events, drawn under them.
    for (size_t k = 0; k < periods.size(); k++) {
        const TimelinePeriod& period = periods[k];
        double y = eventTop;
        for (size_t e = period.firstEvent; e < period.firstEvent + period.events; e++) y += eventLabels[e].height + 2.0 * kTimelinePad + kTimelineGap / 2.0;
        if (period.events > 0) y -= kTimelineGap / 2.0;
        height = std::max(height, y + kMargin);
        const double cx = (left(k) + left(k + 1) - kTimelineGap) / 2.0;
        Line(out, { cx, periodTop + periodHeight }, { cx, period.events > 0 ? y : lineY }, pal.line, 1.0, "4 3");
    }
    Line(out, { kMargin, lineY }, { right + kTimelineGap - kArrowLength + 1.0, lineY }, pal.line, 2.0);
    ArrowHead(out, { right + kTimelineGap, lineY }, 1.0, 0.0, pal.line);
    for (size_t k = 0; k < periods.size(); k++) {
        const TimelinePeriod& period = periods[k];
        const uint32_t colour = SeriesColour(pal, sections.empty() ? k : period.section);
        const double column = left(k + 1) - kTimelineGap - left(k);
        box(period.label, left(k), periodTop, column, periodHeight, colour, true);
        double y = eventTop;
        for (size_t e = period.firstEvent; e < period.firstEvent + period.events; e++) {
            const double boxHeight = eventLabels[e].height + 2.0 * kTimelinePad;
            box(eventLabels[e], left(k), y, column, boxHeight, Mix(colour, 0xFFFFFF, 0.6), true);
            y += boxHeight + kTimelineGap / 2.0;
        }
        if (host.Cancelled()) return false;
    }
    return true;
}
