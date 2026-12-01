// SPDX-License-Identifier: Apache-2.0

// Included by mermaid.cpp inside its anonymous namespace: quadrant charts, points of two values
// from 0 to 1 over four named quadrants.

constexpr size_t kMaxQuadrantPoints = 1000;
constexpr size_t kMaxQuadrantClasses = 256;
constexpr double kQuadrantSide = 200.0;      // a quadrant's width and height
constexpr double kQuadrantPad = 5.0;         // between texts and the edges they keep to
constexpr double kQuadrantRadius = 5.0;      // a point's radius unless styled
constexpr double kQuadrantMaxRadius = 100.0;
constexpr double kQuadrantTints[4] = { 0.0, 0.25, 0.5, 0.75 };   // towards white, quadrants 1 to 4

// A point's look: its class's, then its own. Unset: empty, below 0.
struct PointStyle {
    std::string_view color, stroke;   // fill and outline
    double radius = -1.0, width = -1.0;
};

struct QuadrantPoint {
    std::string_view name, className;
    double x = 0.0, y = 0.0;   // 0 to 1, y upwards
    PointStyle style;
};

// "radius: 10, color: #ff3300, stroke-color: #310085, stroke-width: 2px", in any order;
// anything else refused.
bool ReadPointStyle(std::string_view text, PointStyle& style) {
    text = Trim(text);
    if (text.empty()) return true;
    for (size_t at = 0;;) {
        size_t end = at;
        int depth = 0;
        while (end < text.size() && (text[end] != ',' || depth > 0)) {
            if (text[end] == '(') depth++;
            else if (text[end] == ')' && depth > 0) depth--;
            end++;
        }
        const std::string_view declaration = text.substr(at, end - at);
        const size_t colon = declaration.find(':');
        if (colon == std::string_view::npos) return false;
        const std::string_view name = Trim(declaration.substr(0, colon)), value = Trim(declaration.substr(colon + 1));
        double number;
        if (name == "color" && IsPaintValue(value)) style.color = value;
        else if (name == "stroke-color" && IsPaintValue(value)) style.stroke = value;
        else if (name == "radius" && ParseLength(value, number) && number > 0.0 && number <= kQuadrantMaxRadius) style.radius = number;
        else if (name == "stroke-width" && ParseLength(value, number) && number <= 20.0) style.width = number;
        else return false;
        if (end == text.size()) return true;
        at = end + 1;
    }
}

// An axis or quadrant text: as written, or in double quotes; no Markdown string.
bool QuadrantText(std::string_view raw, std::string_view& text) {
    raw = Trim(raw);
    if (raw.size() >= 2 && raw.front() == '"' && raw.back() == '"') {
        raw = raw.substr(1, raw.size() - 2);
        if (raw.find('"') != std::string_view::npos || (!raw.empty() && raw.front() == '`')) return false;
    } else if (raw.find('"') != std::string_view::npos) {
        return false;
    }
    text = raw;
    return !text.empty();
}

// "x-axis low --> high", "x-axis low -->" (an arrow after the text, as Mermaid writes it) or
// "x-axis low".
bool QuadrantAxis(std::string_view rest, std::string& low, std::string& high) {
    const size_t arrow = rest.find("-->");
    std::string_view text;
    if (!QuadrantText(rest.substr(0, arrow), text)) return false;
    low.assign(text.data(), text.size());
    high.clear();
    if (arrow == std::string_view::npos) return true;
    if (Trim(rest.substr(arrow + 3)).empty()) {
        low += " \xE2\x9F\xB6";
        return true;
    }
    if (!QuadrantText(rest.substr(arrow + 3), text)) return false;
    high.assign(text.data(), text.size());
    return true;
}

// A point statement: "Name: [x, y]" or "Name:::class: [x, y]", either with styles after the ']'.
bool QuadrantPointLine(std::string_view line, QuadrantPoint& point) {
    size_t colon;
    for (size_t from = 0;; from = colon + 1) {
        colon = line.find(':', from);
        if (colon == std::string_view::npos) return false;
        if (Trim(line.substr(colon + 1)).substr(0, 1) == "[") break;
    }
    std::string_view name = line.substr(0, colon);
    const size_t marker = name.find(":::");
    if (marker != std::string_view::npos) {
        point.className = Trim(name.substr(marker + 3));
        if (!AllIdChars(point.className)) return false;
        name = name.substr(0, marker);
    }
    if (!QuadrantText(name, point.name)) return false;
    const std::string_view rest = Trim(line.substr(colon + 1));
    const size_t close = rest.find(']');
    if (close == std::string_view::npos) return false;
    const std::string_view values = rest.substr(1, close - 1);
    const size_t comma = values.find(',');
    if (comma == std::string_view::npos || !ParseChartNumber(Trim(values.substr(0, comma)), point.x) ||
        !ParseChartNumber(Trim(values.substr(comma + 1)), point.y)) {
        return false;
    }
    if (!(point.x >= 0.0 && point.x <= 1.0 && point.y >= 0.0 && point.y <= 1.0)) return false;
    return ReadPointStyle(rest.substr(close + 1), point.style);
}

// The lines of a label turned a quarter to the left about (cx, cy), reading upwards: centred
// there or (`start`) beginning there. The turn is written as its matrix, which the converter
// takes without a sine (a rotate() would load libm). Their boxes go into the geometry turned.
void TurnedLabel(Canvas& canvas, const Label& label, double cx, double cy, bool start, uint32_t rgb) {
    const double lineHeight = LineHeight(label.size);
    double baseline = cy - label.height / 2.0 + (lineHeight - label.size) / 2.0 + 0.8 * label.size;
    std::string& out = canvas.body;
    canvas.painted = true;
    for (size_t begin = 0;;) {
        const size_t end = std::min(label.text.find('\n', begin), label.text.size());
        const std::string_view line = std::string_view(label.text).substr(begin, end - begin);
        if (!line.empty()) {
            canvas.textBytes += line.size();
            char buffer[96 + 5 * kNumRoom];
            char* at = Put(buffer, "<text x=\"");
            at = WriteNum(at, cx);
            at = Put(at, "\" y=\"");
            at = WriteNum(at, baseline);
            at = Put(at, "\" font-size=\"");
            at = WriteNum(at, label.size);
            at = start ? Put(at, "\" transform=\"matrix(0 -1 1 0 ") : Put(at, "\" text-anchor=\"middle\" transform=\"matrix(0 -1 1 0 ");
            at = WritePoint(at, { cx - cy, cx + cy });
            at = Put(at, ")\"");
            out.append(buffer, static_cast<size_t>(at - buffer));
            PaintAttr(out, "fill", rgb);
            out += '>';
            Escaped(out, line);
            out.append("</text>\n", 8);
            if (Geometry* geometry = canvas.geometry) {
                const double width = canvas.host.TextWidth(line, label.size, false);
                geometry->texts.push_back({ cx + (baseline - 0.8 * label.size - cy), start ? cy - width : cy - width / 2.0,
                                            label.size, width, -1 });
                geometry->textNode.push_back(-1);
            }
        }
        if (end >= label.text.size()) break;
        begin = end + 1;
        baseline += lineHeight;
    }
}

bool DrawQuadrant(Canvas& canvas, Cursor cursor, double& width, double& height) {
    SvgHost& host = canvas.host;
    const Palette& pal = canvas.palette;
    cursor.SkipBlanks();
    if (!cursor.AtStatementEnd(false)) return false;
    std::string_view titleText, quadrantText[4];
    std::string axisText[4];   // x left, x right, y bottom, y top
    std::vector<QuadrantPoint> points;
    std::vector<std::pair<std::string_view, PointStyle>> classes;
    std::string_view line;
    static const char kQuadrantWords[4][11] = { "quadrant-1", "quadrant-2", "quadrant-3", "quadrant-4" };
    while (ChartStatement(cursor, line, titleText)) {
        Cursor c{ line.data(), line.data() + line.size() };
        const bool x = TakeKeyword(c, "x-axis", false);
        if (x || TakeKeyword(c, "y-axis", false)) {
            if (!QuadrantAxis(std::string_view(c.at, static_cast<size_t>(c.end - c.at)), axisText[x ? 0 : 2], axisText[x ? 1 : 3])) return false;
            continue;
        }
        int quadrant = -1;
        for (int k = 0; k < 4 && quadrant < 0; k++) {
            if (TakeKeyword(c, kQuadrantWords[k], false)) quadrant = k;
        }
        if (quadrant >= 0) {
            if (!QuadrantText(std::string_view(c.at, static_cast<size_t>(c.end - c.at)), quadrantText[quadrant])) return false;
            continue;
        }
        if (TakeKeyword(c, "classDef", false)) {
            const char* start = c.at;
            while (!c.Done() && !IsBlank(*c.at)) c.at++;
            const std::string_view name(start, static_cast<size_t>(c.at - start));
            PointStyle style;
            if (!AllIdChars(name) || classes.size() >= kMaxQuadrantClasses ||
                !ReadPointStyle(std::string_view(c.at, static_cast<size_t>(c.end - c.at)), style)) {
                return false;
            }
            classes.emplace_back(name, style);
            continue;
        }
        QuadrantPoint point;
        if (points.size() >= kMaxQuadrantPoints || !QuadrantPointLine(line, point)) return false;
        points.push_back(point);
    }
    // A point's own styles over its class's (the last classDef of the name).
    for (QuadrantPoint& point : points) {
        if (point.className.empty()) continue;
        const PointStyle* found = nullptr;
        for (const auto& [name, style] : classes) {
            if (name == point.className) found = &style;
        }
        if (found == nullptr) return false;
        PointStyle style = *found;
        if (!point.style.color.empty()) style.color = point.style.color;
        if (!point.style.stroke.empty()) style.stroke = point.style.stroke;
        if (point.style.radius >= 0.0) style.radius = point.style.radius;
        if (point.style.width >= 0.0) style.width = point.style.width;
        point.style = style;
    }
    bool drawsText = false;
    for (int k = 0; k < 4; k++) drawsText = drawsText || !quadrantText[k].empty() || !axisText[k].empty();
    if (points.empty() && !drawsText) return false;

    // Sizes, in a frame whose origin is the quadrants' top left corner.
    const double side = 2.0 * kQuadrantSide, wrap = kQuadrantSide - 2.0 * kQuadrantPad;
    Label title, quadrantLabels[4], axisLabels[4];
    std::vector<Label> pointLabels(points.size());
    if (!SetLabel(titleText, kTitleSize, host, title)) return false;
    for (int k = 0; k < 4; k++) {
        if (!WrapLabel(quadrantText[k], kFontSize, wrap, host, quadrantLabels[k]) ||
            !WrapLabel(axisText[k], kFontSize, wrap, host, axisLabels[k])) {
            return false;
        }
    }
    double left = 0.0, top = 0.0, right = side, bottom = side;
    for (size_t k = 0; k < points.size(); k++) {
        const QuadrantPoint& point = points[k];
        if (!SetLabel(point.name, kEdgeFontSize, host, pointLabels[k])) return false;
        const double r = point.style.radius >= 0.0 ? point.style.radius : kQuadrantRadius;
        const double px = point.x * side, py = (1.0 - point.y) * side, half = std::max(r, pointLabels[k].width / 2.0);
        left = std::min(left, px - half);
        right = std::max(right, px + half);
        top = std::min(top, py - r);
        bottom = std::max(bottom, py + r + kQuadrantPad + pointLabels[k].height);
    }
    // The x-axis texts under the points, or over the quadrants where there are none (Mermaid's
    // default); the y-axis texts left of everything, the title over it all.
    const double xRow = std::max(axisLabels[0].height, axisLabels[1].height);
    const double yColumn = std::max(axisLabels[2].height, axisLabels[3].height);
    const double xTop = points.empty() ? top - kQuadrantPad - xRow : bottom + kQuadrantPad;
    if (xRow > 0.0) {
        if (points.empty()) top = xTop;
        else bottom = xTop + xRow;
    }
    const double yLeft = left - kQuadrantPad - yColumn;
    if (yColumn > 0.0) left = yLeft;
    if (!title.text.empty()) top -= title.height + 10.0;
    const double ox = kMargin - left, oy = kMargin - top;
    width = std::max(right - left, title.width) + 2.0 * kMargin;
    height = bottom - top + 2.0 * kMargin;
    if (!title.text.empty()) LabelLines(canvas, title, width / 2.0, kMargin, kMiddle, pal.text);

    // The quadrants (1 top right, 2 top left, 3 bottom left, 4 bottom right), their borders and
    // texts: at the top of each with points, else in the middle.
    std::string& out = canvas.body;
    canvas.painted = true;
    for (int k = 0; k < 4; k++) {
        const double qx = ox + (k == 1 || k == 2 ? 0.0 : kQuadrantSide), qy = oy + (k < 2 ? 0.0 : kQuadrantSide);
        FilledRect(out, qx, qy, kQuadrantSide, kQuadrantSide, Mix(pal.nodeFill, 0xFFFFFF, kQuadrantTints[k]));
        AddCluster(canvas, qx, qy, kQuadrantSide, kQuadrantSide);
    }
    Line(out, { ox + kQuadrantSide, oy }, { ox + kQuadrantSide, oy + side }, pal.nodeStroke, 1.0);
    Line(out, { ox, oy + kQuadrantSide }, { ox + side, oy + kQuadrantSide }, pal.nodeStroke, 1.0);
    Rect(out, ox, oy, side, side);
    LinePaint(out, pal.nodeStroke, 2.0);
    for (int k = 0; k < 4; k++) {
        const Label& label = quadrantLabels[k];
        if (label.text.empty()) continue;
        const double qx = ox + (k == 1 || k == 2 ? 0.0 : kQuadrantSide), qy = oy + (k < 2 ? 0.0 : kQuadrantSide);
        const double labelTop = points.empty() ? qy + (kQuadrantSide - label.height) / 2.0 : qy + kQuadrantPad;
        LabelLines(canvas, label, qx + kQuadrantSide / 2.0, labelTop, kMiddle, TextOn(pal, Mix(pal.nodeFill, 0xFFFFFF, kQuadrantTints[k])));
    }
    // The axis texts: from the left (x) or the bottom (y) of each half with points, else centred.
    for (int k = 0; k < 2; k++) {
        const Label& label = axisLabels[k];
        if (label.text.empty()) continue;
        const double half = ox + k * kQuadrantSide;
        if (points.empty()) LabelLines(canvas, label, half + kQuadrantSide / 2.0, oy + xTop, kMiddle, pal.text);
        else LabelLines(canvas, label, half + kQuadrantPad, oy + xTop, kStart, pal.text);
    }
    for (int k = 2; k < 4; k++) {
        const Label& label = axisLabels[k];
        if (label.text.empty()) continue;
        const double cx = ox + yLeft + yColumn / 2.0, halfTop = oy + (k == 2 ? kQuadrantSide : 0.0);
        if (points.empty()) TurnedLabel(canvas, label, cx, halfTop + kQuadrantSide / 2.0, false, pal.text);
        else TurnedLabel(canvas, label, cx, halfTop + kQuadrantSide - kQuadrantPad, true, pal.text);
    }
    // The points, each with its name under it.
    for (size_t k = 0; k < points.size(); k++) {
        const QuadrantPoint& point = points[k];
        const PointStyle& style = point.style;
        const double r = style.radius >= 0.0 ? style.radius : kQuadrantRadius;
        const double px = ox + point.x * side, py = oy + (1.0 - point.y) * side;
        Circle(out, px, py, r);
        PaintAttr(out, "fill", pal.accent, style.color);
        if (style.width > 0.0) {
            PaintAttr(out, "stroke", pal.nodeStroke, style.stroke);
            NumAttr(out, "stroke-width", style.width);
        }
        out.append("/>\n", 3);
        AddNode(canvas, px - r, py - r, 2.0 * r, 2.0 * r, Geometry::kCircle);
        LabelLines(canvas, pointLabels[k], px, py + r + kQuadrantPad, kMiddle, pal.text);
        if ((k & 63) == 63 && host.Cancelled()) return false;
    }
    return true;
}
