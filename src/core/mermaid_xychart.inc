// SPDX-License-Identifier: Apache-2.0

// Included by mermaid.cpp inside its anonymous namespace: XY charts (xychart-beta), bars and lines
// over categories or a number range, upright or on their side.

constexpr size_t kMaxXyCategories = 1000;
constexpr size_t kMaxXySeries = 16;
constexpr size_t kMaxXyValues = 10000;     // of all series together
constexpr double kXyLength = 560.0;        // the plot's width at least (its height on its side)
constexpr double kXyDepth = 320.0;         // the plot's height (its width on its side)
constexpr double kXyGroup = 0.7;           // the bars' share of a category's slot
constexpr double kXyLabelWidth = 160.0;    // category labels beside the plot wrap at this width

struct XySeries {
    bool line = false;
    std::string_view name;
    std::vector<double> values;
    Label legend;
};

struct XyAxis {
    std::string_view title;
    bool range = false;   // min --> max, else categories
    double lo = 0.0, hi = 0.0;
    std::vector<std::string_view> categories;
};

// A quoted text, or a word to a blank or '['.
bool ChartWord(Cursor& c, std::string_view& text) {
    const char* start = c.at;
    if (c.Peek() == '"') {
        do c.at++;
        while (!c.Done() && *c.at != '"');
        if (c.Done()) return false;
        text = std::string_view(start + 1, static_cast<size_t>(c.at++ - start - 1));
    } else {
        while (!c.Done() && !IsBlank(*c.at) && *c.at != '[' && *c.at != '"') c.at++;
        text = std::string_view(start, static_cast<size_t>(c.at - start));
        if (text.empty()) return false;
    }
    c.SkipBlanks();
    return true;
}

// "[a, "b c", d]" to the end of the line: items quoted (where `quotes`) or bare and not empty.
bool ChartList(Cursor& c, std::vector<std::string_view>& items, bool quotes, size_t limit) {
    if (c.Peek() != '[') return false;
    c.at++;
    for (;;) {
        c.SkipBlanks();
        std::string_view item;
        if (c.Peek() == '"') {
            if (!quotes || !ChartWord(c, item)) return false;
        } else {
            const char* start = c.at;
            while (!c.Done() && *c.at != ',' && *c.at != ']' && *c.at != '"') c.at++;
            item = Trim(std::string_view(start, static_cast<size_t>(c.at - start)));
            if (item.empty()) return false;
        }
        if (items.size() >= limit) return false;
        items.push_back(item);
        if (c.Peek() == ']') break;
        if (c.Peek() != ',') return false;
        c.at++;
    }
    c.at++;
    c.SkipBlanks();
    return c.Done();
}

// An axis statement after its keyword: a title, categories (x only) or a range, the title first.
bool ReadXyAxis(Cursor& c, XyAxis& axis, bool categories) {
    const auto range = [&]() {
        const std::string_view rest(c.at, static_cast<size_t>(c.end - c.at));
        const size_t arrow = rest.find("-->");
        double lo, hi;
        if (arrow == std::string_view::npos || !ParseChartNumber(Trim(rest.substr(0, arrow)), lo) ||
            !ParseChartNumber(Trim(rest.substr(arrow + 3)), hi) || !(lo < hi)) {
            return false;
        }
        axis = { axis.title, true, lo, hi, {} };
        return true;
    };
    if (c.Peek() != '[') {
        if (range()) return true;
        if (!ChartWord(c, axis.title)) return false;
        if (c.Done()) return true;
        if (c.Peek() != '[') return range();
    }
    axis.range = false;
    axis.categories.clear();
    return categories && ChartList(c, axis.categories, true, kMaxXyCategories);
}

bool DrawXyChart(Canvas& canvas, Cursor cursor, double& width, double& height) {
    SvgHost& host = canvas.host;
    const Palette& pal = canvas.palette;
    cursor.SkipBlanks();
    const bool across = TakeKeyword(cursor, "horizontal", false);   // categories down the left side
    if (!across) TakeKeyword(cursor, "vertical", false);
    if (!cursor.AtStatementEnd(false)) return false;
    std::string_view titleText;
    XyAxis xAxis, yAxis;
    XySeries series[kMaxXySeries];
    size_t seriesCount = 0, values = 0, bars = 0;
    while (!cursor.Done()) {
        const std::string_view line = Trim(cursor.Line());
        if (line.empty() || line.substr(0, 2) == "%%" || IsAccessibilityLine(line)) continue;
        Cursor c{ line.data(), line.data() + line.size() };
        bool x = false;
        if (TakeKeyword(c, "title", false)) {
            titleText = ChartTitle(c);
        } else if ((x = TakeKeyword(c, "x-axis", false)) || TakeKeyword(c, "y-axis", false)) {
            if (!ReadXyAxis(c, x ? xAxis : yAxis, x)) return false;
        } else {
            if (seriesCount >= kMaxXySeries) return false;
            XySeries& s = series[seriesCount];
            s.line = TakeKeyword(c, "line", false);
            std::vector<std::string_view> items;
            if ((!s.line && !TakeKeyword(c, "bar", false)) || (c.Peek() != '[' && !ChartWord(c, s.name)) ||
                !ChartList(c, items, false, kMaxXyValues - values)) {
                return false;
            }
            values += items.size();
            s.values.resize(items.size());
            for (size_t k = 0; k < items.size(); k++) {
                if (!ParseChartNumber(items[k], s.values[k])) return false;
            }
            bars += !s.line;
            seriesCount++;
        }
    }
    if (seriesCount == 0) return false;
    // Without an x-axis, the values are numbered from 1.
    const size_t slots = series[0].values.size();
    std::vector<std::string> numbers;
    if (!xAxis.range && xAxis.categories.empty()) {
        numbers.reserve(slots);
        for (size_t k = 1; k <= slots; k++) {
            numbers.push_back(TickText(NumberTicks(), static_cast<long long>(k)));
            const std::string_view number = numbers.back();
            xAxis.categories.push_back(number);
        }
    }
    double lo = 1e300, hi = -1e300;
    for (size_t k = 0; k < seriesCount; k++) {
        const XySeries& s = series[k];
        if (s.values.size() != (xAxis.range ? slots : xAxis.categories.size())) return false;
        for (double v : s.values) {
            lo = std::min(lo, v);
            hi = std::max(hi, v);
        }
    }
    // The value axis: as given, else the data's and 0 where there are bars, out to nice ticks.
    if (yAxis.range) {
        lo = yAxis.lo;
        hi = yAxis.hi;
    } else {
        if (bars > 0) {
            lo = std::min(lo, 0.0);
            hi = std::max(hi, 0.0);
        }
        if (!(hi > lo)) {
            lo -= 1.0;
            hi += 1.0;
        }
    }

    // Category slots wide enough for their labels; along a number range, as many as values.
    const double length = across ? kXyDepth : kXyLength, depth = across ? kXyLength : kXyDepth;
    double slot = length / static_cast<double>(slots), widest = 0.0, tallest = 0.0;
    std::vector<Label> categoryLabels(xAxis.categories.size());
    for (size_t k = 0; k < categoryLabels.size(); k++) {
        Label& label = categoryLabels[k];
        if (!WrapLabel(xAxis.categories[k], kAxisFontSize, across ? kXyLabelWidth : std::max(slot - 8.0, 48.0), host, label)) return false;
        widest = std::max(widest, label.width);
        tallest = std::max(tallest, label.height);
    }
    if (!xAxis.range) slot = std::max(slot, across ? tallest + 6.0 : widest + 8.0);
    const double span = xAxis.range ? length : slot * static_cast<double>(slots);
    const double pad = xAxis.range && bars > 0 ? slot / 2.0 : 0.0;
    NumberTicks xTicks, yTicks;
    std::vector<Label> xLabels, yLabels;
    if ((xAxis.range && !AxisTicks(host, xAxis.lo, xAxis.hi, span - 2.0 * pad, !across, false, xTicks, xLabels)) ||
        !AxisTicks(host, lo, hi, depth, across, !yAxis.range, yTicks, yLabels)) {
        return false;
    }
    // Where slot k and value v are: along the category axis from its start, and along the value
    // axis from its origin (the plot's left or bottom side).
    const auto slotAt = [&](size_t k) {
        if (!xAxis.range) return (static_cast<double>(k) + 0.5) * slot;
        return slots == 1 ? pad : pad + static_cast<double>(k) * (span - 2.0 * pad) / static_cast<double>(slots - 1);
    };
    const auto valueAt = [&](double v) { return (std::min(std::max(v, lo), hi) - lo) / (hi - lo) * depth; };

    // The labels beside the axes: offsets from the plot's top (left side) or left (bottom side).
    struct Mark {
        const Label* label;
        double at;
        uint32_t rgb;
    };
    std::vector<Mark> categoryMarks(categoryLabels.size() + xLabels.size()), valueMarks(yLabels.size());
    for (size_t k = 0; k < categoryLabels.size(); k++) categoryMarks[k] = { &categoryLabels[k], slotAt(k), pal.text };
    for (size_t k = 0; k < xLabels.size(); k++) {
        const double v = xTicks.At(xTicks.first + static_cast<long long>(k));
        categoryMarks[categoryLabels.size() + k] = { &xLabels[k], pad + (v - xAxis.lo) / (xAxis.hi - xAxis.lo) * (span - 2.0 * pad), pal.muted };
    }
    for (size_t k = 0; k < yLabels.size(); k++) {
        const double at = valueAt(yTicks.At(yTicks.first + static_cast<long long>(k)));
        valueMarks[k] = { &yLabels[k], across ? at : depth - at, pal.muted };
    }
    const std::vector<Mark>& left = across ? categoryMarks : valueMarks;
    const std::vector<Mark>& bottom = across ? valueMarks : categoryMarks;
    const double plotWidth = across ? depth : span, plotHeight = across ? span : depth;

    Label title, leftTitle, bottomTitle;
    if (!SetLabel(titleText, kTitleSize, host, title) || !SetLabel(across ? xAxis.title : yAxis.title, kFontSize, host, leftTitle) ||
        !SetLabel(across ? yAxis.title : xAxis.title, kFontSize, host, bottomTitle)) {
        return false;
    }
    double legendWidth = 0.0;
    for (size_t k = 0; k < seriesCount; k++) {
        XySeries& s = series[k];
        if (s.name.empty()) continue;
        if (!SetLabel(s.name, kAxisFontSize, host, s.legend)) return false;
        legendWidth += 16.0 + s.legend.width + 16.0;
    }
    double leftWidth = 0.0, bottomHeight = 0.0;
    for (const Mark& mark : left) leftWidth = std::max(leftWidth, mark.label->width + kTickLength + 4.0);
    for (const Mark& mark : bottom) bottomHeight = std::max(bottomHeight, mark.label->height);
    double top = kMargin;
    if (!title.text.empty()) top += title.height + 10.0;
    const double legendTop = top;
    if (legendWidth > 0.0) top += 24.0;
    const double leftTitleTop = top;
    if (!leftTitle.text.empty()) top += leftTitle.height + 8.0;
    // The plot's left side, so that labels under it stay right of the margin.
    double px = kMargin + leftWidth;
    for (const Mark& mark : bottom) px = std::max(px, kMargin + mark.label->width / 2.0 - mark.at);
    px = std::max(px, kMargin + bottomTitle.width / 2.0 - plotWidth / 2.0);
    double right = std::max({ px + plotWidth, px + legendWidth, kMargin + leftTitle.width, px + plotWidth / 2.0 + bottomTitle.width / 2.0 });
    for (const Mark& mark : bottom) right = std::max(right, px + mark.at + mark.label->width / 2.0);
    const double py = top, labelsTop = py + plotHeight + kTickLength + 4.0;
    const double bottomTitleTop = labelsTop + bottomHeight + 6.0;
    width = std::max(right + kMargin, title.width + 2.0 * kMargin);
    height = (bottomTitle.text.empty() ? labelsTop + bottomHeight : bottomTitleTop + bottomTitle.height) + kMargin;

    std::string& out = canvas.body;
    canvas.painted = true;   // axes, bars and lines in palette colours
    LabelLines(canvas, title, width / 2.0, kMargin, kMiddle, pal.text);
    double legendX = px;
    for (size_t k = 0; k < seriesCount; k++) {
        const XySeries& s = series[k];
        if (s.name.empty()) continue;
        Rect(out, legendX, legendTop + 3.0, 12.0, 12.0);
        PaintAttr(out, "fill", SeriesColour(pal, k));
        out += "/>\n";
        LabelLines(canvas, s.legend, legendX + 16.0, legendTop + 9.0 - s.legend.height / 2.0, kStart, pal.text);
        legendX += 32.0 + s.legend.width;
    }
    LabelLines(canvas, leftTitle, kMargin, leftTitleTop, kStart, pal.text);
    LabelLines(canvas, bottomTitle, px + plotWidth / 2.0, bottomTitleTop, kMiddle, pal.text);
    for (const Mark& mark : valueMarks) {
        if (across) Line(out, { px + mark.at, py }, { px + mark.at, py + plotHeight }, GridColour(pal), 1.0);
        else Line(out, { px, py + mark.at }, { px + plotWidth, py + mark.at }, GridColour(pal), 1.0);
    }
    if (canvas.geometry) canvas.geometry->clusters.push_back({ px, py, plotWidth, plotHeight, -1 });
    // Bars side by side in each slot, from 0 (or the axis's end nearer to it); then the lines.
    const double barWidth = bars > 0 ? kXyGroup * slot / static_cast<double>(bars) : 0.0;
    const double base = valueAt(0.0);
    size_t bar = 0;
    for (size_t k = 0; k < seriesCount; k++) {
        const XySeries& s = series[k];
        const uint32_t colour = SeriesColour(pal, k);
        if (!s.line) {
            for (size_t i = 0; i < s.values.size(); i++) {
                const double from = slotAt(i) - kXyGroup * slot / 2.0 + static_cast<double>(bar) * barWidth;
                const double v = valueAt(s.values[i]), low = std::min(v, base), size = Abs(v - base);
                Geometry::Box box = across ? Geometry::Box{ px + low, py + from, size, barWidth, Geometry::kRect }
                                           : Geometry::Box{ px + from, py + depth - low - size, barWidth, size, Geometry::kRect };
                Rect(out, box.x, box.y, box.width, box.height);
                PaintAttr(out, "fill", colour);
                out += "/>\n";
                if (canvas.geometry) canvas.geometry->nodes.push_back(std::move(box));
            }
            bar++;
            continue;
        }
        std::vector<Point> points(s.values.size());
        for (size_t i = 0; i < s.values.size(); i++) {
            const double v = valueAt(s.values[i]);
            points[i] = across ? Point{ px + v, py + slotAt(i) } : Point{ px + slotAt(i), py + depth - v };
        }
        if (points.size() == 1) {
            out += "<circle";
            NumAttr(out, "cx", points[0].x);
            NumAttr(out, "cy", points[0].y);
            NumAttr(out, "r", 3.0);
            PaintAttr(out, "fill", colour);
            out += "/>\n";
            continue;
        }
        out += "<path d=\"M";
        for (size_t i = 0; i < points.size(); i++) {
            if (i > 0) out += " L";
            PointText(out, points[i]);
        }
        out += '"';
        PaintAttr(out, "fill", 0, "none");
        PaintAttr(out, "stroke", colour);
        out += " stroke-width=\"2\"/>\n";
    }
    // The axes, their ticks and labels.
    Line(out, { px, py }, { px, py + plotHeight }, pal.line, 1.0);
    Line(out, { px, py + plotHeight }, { px + plotWidth, py + plotHeight }, pal.line, 1.0);
    for (const Mark& mark : left) {
        Line(out, { px - kTickLength, py + mark.at }, { px, py + mark.at }, pal.line, 1.0);
        LabelLines(canvas, *mark.label, px - kTickLength - 4.0, py + mark.at - mark.label->height / 2.0, kEnd, mark.rgb);
    }
    for (const Mark& mark : bottom) {
        Line(out, { px + mark.at, py + plotHeight }, { px + mark.at, py + plotHeight + kTickLength }, pal.line, 1.0);
        LabelLines(canvas, *mark.label, px + mark.at, labelsTop, kMiddle, mark.rgb);
    }
    return true;
}
