// SPDX-License-Identifier: Apache-2.0

// Mind maps (docs/development/native_mermaid.md, "Mind maps"): the tree by indentation, laid out as
// a tidy tree with the root in the middle and its branches split between its two sides. Included
// by mermaid.cpp inside its anonymous namespace.

constexpr size_t kMaxMindNodes = 1000;
constexpr double kMindRootSize = 16.0;    // the root's text
constexpr double kMindWrap = 200.0;       // text wider than this wraps at spaces, as Mermaid's maxNodeWidth
constexpr double kMindLevelGap = 50.0;    // from a node across to its children
constexpr double kMindBranchGap = 20.0;   // between two branches of the root on one side
constexpr double kMindGap = 10.0;         // between two subtrees further out
constexpr double kMindPlainPadY = 6.0;    // above and below the text of a node without a shape
constexpr double kMindDip = 9.0;          // how far a bang's edges curve in
constexpr double kMindBump = 28.0;        // a cloud's bumps along its top and bottom, about
constexpr double kKappa = 0.5523;         // a quarter circle's control points, as a cubic Bézier

enum MindShape : uint8_t { kMindPlain, kMindRect, kMindRound, kMindCircle, kMindCloud, kMindBang, kMindHexagon };

struct MindNode {
    std::string_view text;
    size_t indent = 0;
    int parent = -1, first = -1, last = -1, next = -1;   // the children as a list
    int depth = 0;
    int branch = 0;                                      // the root's child it is in
    MindShape shape = kMindPlain;
    bool left = false;                                   // on the root's left
    double width = 0.0, height = 0.0;
    double bulgeX = 0.0, bulgeY = 0.0;                   // a cloud's bumps out of its text box
    double band = 0.0, centre = 0.0, shift = 0.0;        // its subtree's height, its centre and its children's top in it
    double top = 0.0;                                    // its subtree's top
    double x = 0.0, y = 0.0;                             // its centre
};

// " C c1 c2 to": a cubic Bézier.
void CubicTo(std::string& out, Point c1, Point c2, Point to) {
    out += " C";
    PointText(out, c1);
    out += ' ';
    PointText(out, c2);
    out += ' ';
    PointText(out, to);
}

// Breaks the lines of a label wider than `limit` at spaces, as Mermaid wraps mind map text; a word
// wider than the limit keeps a line of its own. A label that would pass the line limit stays whole.
void WrapLabel(Label& label, double limit, SvgHost& host) {
    if (label.width <= limit) return;
    const std::string_view text = label.text;
    std::string wrapped;
    double widest = 0.0;
    size_t lines = 0;
    auto emit = [&](size_t start, size_t stop, double width) {
        if (lines++ > 0) wrapped += '\n';
        wrapped.append(text.substr(start, stop - start));
        widest = std::max(widest, width);
    };
    for (size_t begin = 0;;) {
        const size_t end = std::min(text.find('\n', begin), text.size());
        size_t start = begin, stop = begin;   // the line so far
        double width = 0.0;
        while (stop < end) {
            const size_t next = std::min(text.find(' ', stop == start ? start : stop + 1), end);
            const double candidate = host.TextWidth(text.substr(start, next - start), label.size, false);
            if (candidate <= limit || stop == start) {
                stop = next;
                width = candidate;
                continue;
            }
            emit(start, stop, width);
            start = stop = stop + 1;
        }
        emit(start, stop, width);
        if (end == text.size()) break;
        begin = end + 1;
    }
    if (lines > kMaxLabelLines) return;
    label.text = std::move(wrapped);
    label.width = widest;
    label.height = static_cast<double>(lines) * LineHeight(label.size);
}

// A node's line, its indentation taken off: plain text, or an optional id and a shape around the
// text, as Mermaid reads them.
bool ReadMindNode(std::string_view line, MindNode& node) {
    auto bracket = [](char ch) { return ch == '(' || ch == '[' || ch == '{' || ch == ')' || ch == '}'; };
    size_t at = 0;
    while (at < line.size() && !bracket(line[at])) at++;
    if (at == line.size()) {
        node.text = line;
        return true;
    }
    struct Form {
        const char* open;
        const char* close;
        MindShape shape;
    };
    static const Form kForms[] = { { "((", "))", kMindCircle }, { "))", "((", kMindBang },  { "{{", "}}", kMindHexagon },
                                   { "(", ")", kMindRound },    { ")", "(", kMindCloud },   { "[", "]", kMindRect } };
    std::string_view rest = line.substr(at);
    const Form* form = nullptr;
    for (const Form& candidate : kForms) {
        if (rest.substr(0, std::strlen(candidate.open)) == candidate.open) {
            form = &candidate;
            break;
        }
    }
    if (form == nullptr) return false;
    rest.remove_prefix(std::strlen(form->open));
    size_t end = 0;
    if (!rest.empty() && rest[0] == '"') {
        end = rest.find('"', 1);
        if (end == std::string_view::npos || (rest.size() > 1 && rest[1] == '`')) return false;   // open, or a Markdown string
        node.text = rest.substr(1, end - 1);
        end++;
    } else {
        while (end < rest.size() && rest[end] != ')' && rest[end] != ']' && rest[end] != '(' && rest[end] != '}') end++;
        node.text = rest.substr(0, end);
        if (!node.text.empty() && node.text[0] == '-') return false;   // Mermaid's "(-" and "-)" forms
    }
    node.shape = form->shape;
    return rest.substr(end) == form->close;
}

// The lines after the header: a node per line, its parent the nearest node above it that is less
// indented; class and icon lines read past.
bool ReadMindmap(Cursor cursor, std::vector<MindNode>& nodes, SvgHost& host) {
    cursor.SkipBlanks();
    if (!cursor.AtStatementEnd(false)) return false;
    std::vector<int> chain;   // the last node and its ancestors, from the root
    int branches = 0;
    while (!cursor.Done()) {
        const std::string_view raw = cursor.Line();
        size_t indent = 0;
        while (indent < raw.size() && IsBlank(raw[indent])) indent++;
        const std::string_view line = Trim(raw.substr(indent));
        if (line.empty() || line.substr(0, 2) == "%%") continue;
        if (line.substr(0, 3) == ":::" || line.substr(0, 7) == "::icon(") {
            if (nodes.empty() || (line[2] == 'i' && line.find(')') != line.size() - 1)) return false;
            continue;
        }
        MindNode node;
        if (nodes.size() >= kMaxMindNodes || !ReadMindNode(line, node) || Trim(node.text).empty()) return false;
        node.indent = indent;
        const int index = static_cast<int>(nodes.size());
        if (!nodes.empty()) {
            while (nodes[static_cast<size_t>(chain.back())].indent >= indent) {
                chain.pop_back();
                if (chain.empty()) return false;   // as little indented as the root: a second root
            }
            MindNode& parent = nodes[static_cast<size_t>(chain.back())];
            node.parent = chain.back();
            node.depth = parent.depth + 1;
            node.branch = node.depth == 1 ? branches++ : parent.branch;
            if (parent.last < 0) parent.first = index;
            else nodes[static_cast<size_t>(parent.last)].next = index;
            parent.last = index;
        }
        chain.push_back(index);
        nodes.push_back(node);
        if (host.Cancelled()) return false;
    }
    return !nodes.empty();
}

// Stacks the subtrees of the `count` nodes at `kids` down from 0: their height, and the middle
// between the first and the last one's node, where their parent goes.
void MindStack(const std::vector<MindNode>& nodes, const int* kids, size_t count, double gap, double& height, double& middle) {
    height = 0.0;
    double first = 0.0, last = 0.0;
    for (size_t k = 0; k < count; k++) {
        const MindNode& kid = nodes[static_cast<size_t>(kids[k])];
        if (k > 0) height += gap;
        last = height + kid.centre;
        if (k == 0) first = last;
        height += kid.band;
    }
    middle = (first + last) / 2.0;
}

bool DrawMindmap(Canvas& canvas, Cursor cursor, double& width, double& height) {
    std::vector<MindNode> nodes;
    SvgHost& host = canvas.host;
    if (!ReadMindmap(cursor, nodes, host)) return false;
    const Palette& pal = canvas.palette;

    // Sizes.
    std::vector<Label> labels(nodes.size());
    for (size_t index = 0; index < nodes.size(); index++) {
        MindNode& n = nodes[index];
        Label& label = labels[index];
        if (!SetLabel(n.text, n.depth == 0 ? kMindRootSize : kFontSize, host, label)) return false;
        WrapLabel(label, kMindWrap, host);
        const double tw = label.width, th = std::max(label.height, LineHeight(label.size));
        switch (n.shape) {
        case kMindCircle:
            n.width = n.height = Sqrt(tw * tw + th * th) + 16.0;
            break;
        case kMindHexagon:
            n.height = th + 2.0 * kNodePadY;
            n.width = tw + 2.0 * kNodePadX + n.height / 2.0;
            break;
        case kMindCloud: {
            // A text box with bumps out of it: along the top and bottom, and one on each side.
            const double iw = tw + 16.0, ih = th + 8.0;
            const double chord = iw / static_cast<double>(std::max(2LL, LlRound(iw / kMindBump)));
            n.bulgeY = 0.35 * chord;
            n.bulgeX = std::max(n.bulgeY, 0.3 * ih);
            n.width = iw + 2.0 * n.bulgeX;
            n.height = ih + 2.0 * n.bulgeY;
            break;
        }
        case kMindBang:
            n.width = tw + 2.0 * (kNodePadX + kMindDip);
            n.height = th + 2.0 * (kNodePadY + kMindDip);
            break;
        case kMindPlain:
            n.width = tw + 2.0 * kNodePadX;
            n.height = th + 2.0 * kMindPlainPadY;
            break;
        default:
            n.width = tw + 2.0 * kNodePadX;
            n.height = th + 2.0 * kNodePadY;
            break;
        }
    }

    // Subtree bands, children before their parents: each node is centred on its children's
    // first and last node, its band whatever holds both.
    std::vector<int> kids;
    auto children = [&](const MindNode& n) {
        kids.clear();
        for (int kid = n.first; kid >= 0; kid = nodes[static_cast<size_t>(kid)].next) kids.push_back(kid);
    };
    for (size_t index = nodes.size(); index-- > 1;) {
        MindNode& n = nodes[index];
        children(n);
        double stack = 0.0, middle = n.height / 2.0;
        if (!kids.empty()) MindStack(nodes, kids.data(), kids.size(), kMindGap, stack, middle);
        const double top = std::min(0.0, middle - n.height / 2.0), bottom = std::max(stack, middle + n.height / 2.0);
        n.band = bottom - top;
        n.centre = middle - top;
        n.shift = -top;
    }

    // The root's branches: the first ones down its right side, the others up its left, split
    // where the two sides' heights come closest.
    MindNode& root = nodes[0];
    children(root);
    const size_t count = kids.size();
    size_t split = count;
    if (count > 1) {
        double total = 0.0;
        for (int kid : kids) total += nodes[static_cast<size_t>(kid)].band;
        total += kMindBranchGap * static_cast<double>(count - 1);
        double right = 0.0, best = 1e300;
        for (size_t k = 1; k <= count; k++) {
            right += nodes[static_cast<size_t>(kids[k - 1])].band + (k > 1 ? kMindBranchGap : 0.0);
            const double left = k < count ? total - right - kMindBranchGap : 0.0;
            if (Abs(right - left) <= best + 1e-9) {   // ties go right
                best = Abs(right - left);
                split = k;
            }
        }
    }
    for (size_t k = split; k < count; k++) nodes[static_cast<size_t>(kids[k])].left = true;
    // The left side goes up from the last branch: its branches reversed in place.
    for (size_t a = split, b = count; a + 1 < b; a++, b--) std::swap(kids[a], kids[b - 1]);
    for (int pass = 0; pass < 2; pass++) {
        const size_t from = pass == 0 ? 0 : split, to = pass == 0 ? split : count;
        double stack, middle;
        MindStack(nodes, kids.data() + from, to - from, kMindBranchGap, stack, middle);
        double top = -middle;
        for (size_t k = from; k < to; k++) {
            MindNode& kid = nodes[static_cast<size_t>(kids[k])];
            kid.top = top;
            top += kid.band + kMindBranchGap;
        }
    }
    // Places, parents before their children.
    for (size_t index = 1; index < nodes.size(); index++) {
        MindNode& n = nodes[index];
        const MindNode& parent = nodes[static_cast<size_t>(n.parent)];
        if (n.depth > 1) n.left = parent.left;
        const double reach = parent.width / 2.0 + kMindLevelGap + n.width / 2.0;
        n.x = parent.x + (n.left ? -reach : reach);
        n.y = n.top + n.centre;
        double top = n.top + n.shift;
        for (int kid = n.first; kid >= 0; kid = nodes[static_cast<size_t>(kid)].next) {
            nodes[static_cast<size_t>(kid)].top = top;
            top += nodes[static_cast<size_t>(kid)].band + kMindGap;
        }
    }
    double minX = 1e300, minY = 1e300, maxX = -1e300, maxY = -1e300;
    for (const MindNode& n : nodes) {
        minX = std::min(minX, n.x - n.width / 2.0);
        maxX = std::max(maxX, n.x + n.width / 2.0);
        minY = std::min(minY, n.y - n.height / 2.0);
        maxY = std::max(maxY, n.y + n.height / 2.0);
    }
    const double dx = kMargin - minX, dy = kMargin - minY;
    width = maxX - minX + 2.0 * kMargin;
    height = maxY - minY + 2.0 * kMargin;
    if (host.Cancelled()) return false;

    // Edges, from a parent's side to its child's, in the branch's colour.
    std::string& out = canvas.body;
    canvas.painted = true;
    for (size_t index = 1; index < nodes.size(); index++) {
        const MindNode& n = nodes[index];
        const MindNode& parent = nodes[static_cast<size_t>(n.parent)];
        const double sign = n.left ? -1.0 : 1.0;
        const Point from{ parent.x + dx + sign * parent.width / 2.0, parent.y + dy };
        const Point to{ n.x + dx - sign * n.width / 2.0, n.y + dy };
        const double half = (to.x - from.x) / 2.0;
        out += "<path d=\"M";
        PointText(out, from);
        CubicTo(out, { from.x + half, from.y }, { to.x - half, to.y }, to);
        out += '"';
        PaintAttr(out, "fill", 0, "none");
        PaintAttr(out, "stroke", SeriesColour(pal, static_cast<size_t>(n.branch)));
        NumAttr(out, "stroke-width", n.depth == 1 ? 3.0 : n.depth == 2 ? 2.0 : 1.5);
        out += "/>\n";
        if (Geometry* geometry = canvas.geometry) {
            geometry->ends.push_back({ from.x, from.y, n.parent });
            geometry->ends.push_back({ to.x, to.y, static_cast<int>(index) });
        }
    }

    // Nodes: the root in the node colours, a branch in its series colour, lighter further out.
    for (size_t index = 0; index < nodes.size(); index++) {
        const MindNode& n = nodes[index];
        const double x = n.x + dx - n.width / 2.0, y = n.y + dy - n.height / 2.0, w = n.width, h = n.height;
        const uint32_t colour = SeriesColour(pal, static_cast<size_t>(n.branch));
        const uint32_t fill = n.depth == 0 ? pal.nodeFill : n.depth == 1 ? colour : Mix(colour, 0xFFFFFF, n.depth == 2 ? 0.45 : 0.7);
        const uint32_t stroke = n.depth == 0 ? pal.nodeStroke : colour;
        int shape = Geometry::kRect;
        switch (n.shape) {
        case kMindCircle:
            shape = Geometry::kCircle;
            out += "<circle";
            NumAttr(out, "cx", x + w / 2.0);
            NumAttr(out, "cy", y + h / 2.0);
            NumAttr(out, "r", w / 2.0);
            break;
        case kMindHexagon: {
            shape = Geometry::kHexagon;
            Point corners[6];
            Corners(Geometry::kHexagon, x, y, w, h, corners);
            out += "<polygon points=\"";
            for (int k = 0; k < 6; k++) {
                if (k > 0) out += ' ';
                PointText(out, corners[k]);
            }
            out += '"';
            break;
        }
        case kMindCloud: {
            shape = Geometry::kCloud;
            const double bx = n.bulgeX, by = n.bulgeY, ix = x + bx, iy = y + by, iw = w - 2.0 * bx, ih = h - 2.0 * by;
            const long long bumps = std::max(2LL, LlRound(iw / kMindBump));
            const double chord = iw / static_cast<double>(bumps), ox = 4.0 / 3.0 * bx, oy = 4.0 / 3.0 * by;
            out += "<path d=\"M";
            PointText(out, { ix, iy });
            for (long long k = 0; k < bumps; k++) {
                const double a = ix + chord * static_cast<double>(k), b = a + chord;
                CubicTo(out, { a, iy - oy }, { b, iy - oy }, { b, iy });
            }
            CubicTo(out, { ix + iw + ox, iy }, { ix + iw + ox, iy + ih }, { ix + iw, iy + ih });
            for (long long k = bumps; k > 0; k--) {
                const double a = ix + chord * static_cast<double>(k), b = a - chord;
                CubicTo(out, { a, iy + ih + oy }, { b, iy + ih + oy }, { b, iy + ih });
            }
            CubicTo(out, { ix - ox, iy + ih }, { ix - ox, iy }, { ix, iy });
            out += " Z\"";
            break;
        }
        case kMindBang: {
            // Points around the box, each edge between two curved in.
            shape = Geometry::kBang;
            const long long across = std::max(2LL, LlRound(w / 24.0));
            out += "<path d=\"M";
            PointText(out, { x, y });
            const double o = 4.0 / 3.0 * kMindDip;
            Point from{ x, y };
            auto edge = [&](Point to, double nx, double ny) {
                CubicTo(out, { from.x + nx * o, from.y + ny * o }, { to.x + nx * o, to.y + ny * o }, to);
                from = to;
            };
            for (long long k = 1; k <= across; k++) edge({ x + w * static_cast<double>(k) / static_cast<double>(across), y }, 0.0, 1.0);
            edge({ x + w, y + h / 2.0 }, -1.0, 0.0);
            edge({ x + w, y + h }, -1.0, 0.0);
            for (long long k = across - 1; k >= 0; k--) edge({ x + w * static_cast<double>(k) / static_cast<double>(across), y + h }, 0.0, -1.0);
            edge({ x, y + h / 2.0 }, 1.0, 0.0);
            edge({ x, y }, 1.0, 0.0);
            out += " Z\"";
            break;
        }
        default:
            if (n.shape != kMindRect) shape = Geometry::kRound;
            Rect(out, x, y, w, h);
            if (n.shape == kMindRound) NumAttr(out, "rx", std::min(h / 2.0, 10.0));
            else if (n.shape == kMindPlain) NumAttr(out, "rx", 5.0);
            break;
        }
        PaintAttr(out, "fill", fill);
        if (n.shape == kMindPlain && n.depth > 0) {
            out += "/>\n";
            Line(out, { x, y + h }, { x + w, y + h }, Mix(colour, pal.text, 0.35), 2.0);
        } else {
            PaintAttr(out, "stroke", stroke);
            NumAttr(out, "stroke-width", n.depth == 0 ? 1.5 : 1.0);
            out += "/>\n";
        }
        CentredLabel(canvas, labels[index], x + w / 2.0, y + h / 2.0, n.depth == 0 ? pal.text : TextOn(pal, fill), {}, static_cast<int>(index));
        if (Geometry* geometry = canvas.geometry) geometry->nodes.push_back({ x, y, w, h, shape });
    }
    return true;
}
