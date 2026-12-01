// SPDX-License-Identifier: Apache-2.0

// State diagrams (stateDiagram-v2, stateDiagram): read into a Flow, laid out by FlowLayout (its
// composite states are subgraphs), drawn in Mermaid's default look. Included by mermaid.cpp inside
// its anonymous namespace; the contract is docs/development/native_mermaid.md, *State diagrams*.

// Limits, each refusing the diagram.
constexpr size_t kMaxStates = 1000;          // states, start and end nodes, forks, joins, choices
constexpr size_t kMaxComposites = 256;       // composite states, nested up to kMaxNesting deep
constexpr size_t kMaxTransitions = 2000;
constexpr size_t kMaxStateNotes = 1000;

// Proportions (px).
constexpr double kStatePadY = 8.0;           // above and below a state's text; kNodePadX across
constexpr double kRuleGap = 4.0;             // between a rule and the text above or below it
constexpr double kStartSize = 14.0;          // start and end circles
constexpr double kBarLength = 70.0;          // fork and join bars, across the flow
constexpr double kBarThickness = 7.0;
constexpr double kChoiceSize = 28.0;
constexpr double kNotePadX = 10.0;
constexpr double kNotePadY = 6.0;

enum StateKind : uint8_t { kStateBox, kStateStart, kStateEnd, kStateFork, kStateJoin, kStateChoice };

// What a state diagram adds to a vertex.
struct StateItem {
    StateKind kind = kStateBox;
    std::string descriptions;   // as written, "<br>" between them
    int descriptionCount = 0;
    std::string notes[2];       // left of, right of: their lines as written, "<br>" between them
    int start = -1, end = -1;   // a composite's [*] nodes
    Label title, body, note[2];
};

// Appends a line to a text of lines joined by <br>.
void AppendLine(std::string& text, std::string_view line) {
    if (!text.empty()) text += "<br>";
    text += line;
}

// A rule across a box at `y`, in the box's stroke.
void Rule(std::string& out, double x0, double x1, double y, uint32_t rgb, const Style& style) {
    out += "<path d=\"M";
    PointText(out, { x0, y });
    out += " L";
    PointText(out, { x1, y });
    out += '"';
    PaintAttr(out, "fill", 0, "none");
    PaintAttr(out, "stroke", rgb, style.stroke);
    NumAttr(out, "stroke-width", style.width >= 0.0 ? style.width : 1.0);
    out += "/>\n";
}

class StateReader {
public:
    StateReader(Flow& flow, std::vector<StateItem>& items, Cursor cursor) : f_(flow), items_(items), c_(cursor) {}

    bool Read() {
        for (;;) {
            c_.SkipBlanks();
            if (c_.Done()) break;
            if (*c_.at == '\n') {
                c_.at++;
                continue;
            }
            if (c_.StartsWith("%%")) {
                c_.Line();
                continue;
            }
            if (!Statement()) return false;
            c_.SkipBlanks();
            if (!c_.AtStatementEnd(false)) return false;
        }
        return open_.empty() && !f_.vertices.empty();
    }

private:
    bool Statement() {
        if (c_.Peek() == '}') {
            if (open_.empty()) return false;
            open_.pop_back();
            c_.at++;
            return true;
        }
        if (TakeKeyword(c_, "direction", false)) {
            Dir dir;
            const std::string_view word = c_.Word();
            if (!ParseDir(word, dir)) return false;
            c_.at += word.size();
            if (open_.empty()) {
                f_.dir = dir;
            } else {
                Vertex& v = f_.vertices[static_cast<size_t>(open_.back())];
                v.dir = dir;
                v.dirSet = true;
            }
            return true;
        }
        if (TakeKeyword(c_, "state", false)) return State();
        if (TakeKeyword(c_, "note", false)) return Note();
        if (TakeKeyword(c_, "classDef", false)) return ClassDef(c_, f_, false);
        if (TakeKeyword(c_, "class", false)) return Class();
        if (c_.StartsWith("accTitle") || c_.StartsWith("accDescr")) return SkipAccessible(c_);
        return Transition();
    }

    // A state's id: letters, digits, '_', bytes past ASCII, and '-' or '.' between them.
    bool Name(int& vertex) {
        const char* start = c_.at;
        while (!c_.Done() && (IsIdChar(*c_.at) || ((*c_.at == '-' || *c_.at == '.') && c_.at > start && IsIdChar(c_.Peek(1))))) c_.at++;
        const std::string_view id(start, static_cast<size_t>(c_.at - start));
        if (id.empty()) return false;
        const auto found = f_.names.find(id);
        if (found != f_.names.end()) {
            vertex = found->second;
        } else {
            if (!NewVertex(kStateBox, vertex)) return false;
            f_.vertices[static_cast<size_t>(vertex)].id = id;
            f_.names.emplace(id, vertex);
        }
        // A state belongs to the first composite it is mentioned in.
        Vertex& v = f_.vertices[static_cast<size_t>(vertex)];
        if (!open_.empty() && !v.placed && !v.cluster) {
            v.parent = open_.back();
            v.placed = true;
        }
        return true;
    }

    bool NewVertex(StateKind kind, int& vertex) {
        if (f_.vertices.size() >= kMaxStates) return false;
        vertex = static_cast<int>(f_.vertices.size());
        f_.vertices.emplace_back();
        f_.vertices.back().parent = open_.empty() ? -1 : open_.back();
        f_.vertices.back().placed = !open_.empty();
        items_.emplace_back();
        items_.back().kind = kind;
        return true;
    }

    // The open composite's [*] node: its start where it is a source, else its end.
    int& Slot(bool source) {
        if (open_.empty()) return source ? start_ : end_;
        StateItem& item = items_[static_cast<size_t>(open_.back())];
        return source ? item.start : item.end;
    }

    bool Pseudo(bool source, int& vertex) {
        if (Slot(source) < 0) {
            if (!NewVertex(source ? kStateStart : kStateEnd, vertex)) return false;
            Slot(source) = vertex;   // asked again: NewVertex may have moved items_
        }
        vertex = Slot(source);
        return true;
    }

    // A transition's end: "[*]" or a state, with an optional ":::class".
    bool Endpoint(bool source, int& vertex) {
        if (c_.StartsWith("[*]")) {
            c_.at += 3;
            return Pseudo(source, vertex);
        }
        if (!Name(vertex)) return false;
        if (c_.StartsWith(":::")) {
            c_.at += 3;
            const std::string_view name = c_.Word();
            if (name.empty()) return false;
            c_.at += name.size();
            f_.classUses.emplace_back(vertex, name);
        }
        return true;
    }

    // "a --> b", "a --> b : text"; "a" alone, "a : description".
    bool Transition() {
        const bool pseudo = c_.StartsWith("[*]");
        int from;
        if (!Endpoint(true, from)) return false;
        c_.SkipBlanks();
        if (!c_.StartsWith("-->")) {
            if (pseudo) return false;
            if (c_.Peek() != ':') return true;
            c_.at++;
            const std::string_view text = StatementRest(c_, false);
            if (text.empty()) return false;
            StateItem& item = items_[static_cast<size_t>(from)];
            AppendLine(item.descriptions, text);
            item.descriptionCount++;
            return true;
        }
        c_.at += 3;
        c_.SkipBlanks();
        Edge edge;
        edge.from = from;
        if (!Endpoint(false, edge.to)) return false;
        edge.endHead = kArrowHead;
        c_.SkipBlanks();
        if (c_.Peek() == ':') {
            c_.at++;
            edge.text = StatementRest(c_, false);
            edge.hasText = !edge.text.empty();
        }
        if (f_.edges.size() >= kMaxTransitions) return false;
        f_.edges.push_back(edge);
        return true;
    }

    // "state id", "state "text" as id", "state id <<choice>>" (fork, join), "state id {".
    bool State() {
        std::string_view text;
        if (c_.Peek() == '"') {
            const char* start = c_.at + 1;
            const char* close = start;
            while (close < c_.end && *close != '"' && *close != '\n') close++;
            if (close >= c_.end || *close != '"') return false;
            text = Trim(std::string_view(start, static_cast<size_t>(close - start)));
            c_.at = close + 1;
            c_.SkipBlanks();
            if (text.empty() || !TakeKeyword(c_, "as", false)) return false;
        }
        int vertex;
        if (!Name(vertex)) return false;
        StateItem& item = items_[static_cast<size_t>(vertex)];
        if (!text.empty()) {
            AppendLine(item.descriptions, text);
            item.descriptionCount++;
        }
        c_.SkipBlanks();
        Vertex& v = f_.vertices[static_cast<size_t>(vertex)];
        if (c_.StartsWith("<<")) {
            static const char* const kKinds[] = { "<<fork>>", "<<join>>", "<<choice>>" };
            for (int k = 0; k < 3; k++) {
                if (!c_.StartsWith(kKinds[k])) continue;
                if (v.cluster) return false;
                c_.at += std::strlen(kKinds[k]);
                item.kind = static_cast<StateKind>(kStateFork + k);
                return true;
            }
            return false;
        }
        if (c_.Peek() != '{') return true;
        // A composite: once, a state of its own kind, at most kMaxNesting deep.
        c_.at++;
        if (v.cluster || item.kind != kStateBox || f_.subgraphs++ >= kMaxComposites || open_.size() >= kMaxNesting) return false;
        v.cluster = true;
        v.placed = true;
        v.parent = open_.empty() ? -1 : open_.back();
        open_.push_back(vertex);
        return true;
    }

    // "note left of id : text", or "note right of id" and lines up to "end note".
    bool Note() {
        int side;
        if (TakeKeyword(c_, "left", false)) side = 0;
        else if (TakeKeyword(c_, "right", false)) side = 1;
        else return false;
        int vertex;
        if (!TakeKeyword(c_, "of", false) || !Name(vertex) || ++notes_ > kMaxStateNotes) return false;
        std::string& note = items_[static_cast<size_t>(vertex)].notes[side];
        c_.SkipBlanks();
        if (c_.Peek() == ':') {
            c_.at++;
            const std::string_view text = StatementRest(c_, false);
            if (text.empty()) return false;
            AppendLine(note, text);
            return true;
        }
        if (!c_.AtStatementEnd(false)) return false;
        const size_t before = note.size();
        for (;;) {
            if (c_.Done()) return false;
            c_.at++;   // the line feed
            const char* start = c_.at;
            while (!c_.Done() && *c_.at != '\n') c_.at++;
            const std::string_view line = Trim(std::string_view(start, static_cast<size_t>(c_.at - start)));
            if (line == "end note") return note.size() > before;
            if (!line.empty()) AppendLine(note, line);
        }
    }

    // "class a,b name".
    bool Class() {
        std::vector<int> targets;
        for (;;) {
            int vertex;
            if (!Name(vertex)) return false;
            targets.push_back(vertex);
            c_.SkipBlanks();
            if (c_.Peek() != ',') break;
            c_.at++;
            c_.SkipBlanks();
        }
        const std::string_view name = c_.Word();
        if (name.empty()) return false;
        c_.at += name.size();
        for (int vertex : targets) f_.classUses.emplace_back(vertex, name);
        return true;
    }

    Flow& f_;
    std::vector<StateItem>& items_;
    Cursor c_;
    std::vector<int> open_;        // the composites open, innermost last
    int start_ = -1, end_ = -1;    // the top level's [*] nodes
    size_t notes_ = 0;
};

// Draws a state node (not a composite) and records it in the geometry.
void DrawStateNode(Canvas& canvas, const Vertex& v, const StateItem& item, int index) {
    std::string& out = canvas.body;
    const Palette& p = canvas.palette;
    const double x = v.ax, y = v.ay, w = v.width, h = v.height, cx = x + w / 2.0, cy = y + h / 2.0;
    switch (item.kind) {
    case kStateStart:
    case kStateEnd:
        out += "<circle";
        NumAttr(out, "cx", cx);
        NumAttr(out, "cy", cy);
        if (item.kind == kStateStart) {
            NumAttr(out, "r", w / 2.0);
            PaintAttr(out, "fill", p.line);
        } else {
            NumAttr(out, "r", w / 2.0 - 0.75);
            PaintAttr(out, "fill", 0, "none");
            PaintAttr(out, "stroke", p.line);
            out += " stroke-width=\"1.5\"/>\n<circle";
            NumAttr(out, "cx", cx);
            NumAttr(out, "cy", cy);
            NumAttr(out, "r", w / 2.0 - 3.0);
            PaintAttr(out, "fill", p.line);
        }
        out += "/>\n";
        canvas.painted = true;
        break;
    case kStateFork:
    case kStateJoin:
        Rect(out, x, y, w, h);
        ShapePaint(canvas, p.line, p.line, 1.0, v.style);
        out += "/>\n";
        break;
    case kStateChoice: {
        Point corners[6];
        Corners(Geometry::kRhombus, x, y, w, h, corners);
        out += "<polygon points=\"";
        for (int k = 0; k < 4; k++) {
            if (k > 0) out += ' ';
            PointText(out, corners[k]);
        }
        out += '"';
        ShapePaint(canvas, p.nodeFill, p.nodeStroke, 1.0, v.style);
        out += "/>\n";
        break;
    }
    default:
        Rect(out, x, y, w, h);
        NumAttr(out, "rx", 5.0);
        ShapePaint(canvas, p.nodeFill, p.nodeStroke, 1.0, v.style);
        out += "/>\n";
        if (item.descriptionCount < 2) {
            CentredLabel(canvas, v.label, cx, cy, p.text, v.style.color, index);
        } else {
            // The name, a rule across, the descriptions.
            LabelLines(canvas, item.title, cx, y + kStatePadY, kMiddle, p.text, v.style.color, index);
            const double rule = y + kStatePadY + item.title.height + kRuleGap;
            Rule(out, x, x + w, rule, p.nodeStroke, v.style);
            LabelLines(canvas, item.body, cx, rule + kRuleGap, kMiddle, p.text, v.style.color, index);
        }
        break;
    }
    if (canvas.geometry) canvas.geometry->nodes.push_back({ x, y, w, h, v.shape });
}

bool DrawState(Canvas& canvas, Cursor cursor, double& width, double& height) {
    cursor.SkipBlanks();
    if (!cursor.AtStatementEnd(false)) return false;
    Flow f;
    std::vector<StateItem> items;
    if (!StateReader(f, items, cursor).Read()) return false;
    ResolveStyles(f);
    SvgHost& host = canvas.host;

    // Sizes: a state's box fits its name, its one description, or its name over its descriptions.
    for (size_t index = 0; index < f.vertices.size(); index++) {
        Vertex& v = f.vertices[index];
        StateItem& item = items[index];
        const std::string_view name = item.descriptionCount == 1 ? std::string_view(item.descriptions) : v.id;
        for (int s = 0; s < 2; s++) {
            if (item.notes[s].empty()) continue;
            if (!SetLabel(item.notes[s], kFontSize, host, item.note[s])) return false;
            v.sideWidth[s] = item.note[s].width + 2.0 * kNotePadX;
            v.sideHeight[s] = item.note[s].height + 2.0 * kNotePadY;
        }
        switch (item.kind) {
        case kStateStart:
        case kStateEnd:
            v.shape = Geometry::kCircle;
            v.width = v.height = kStartSize;
            continue;
        case kStateFork:
        case kStateJoin:
            v.width = kBarLength;
            v.height = kBarThickness;
            v.acrossFlow = true;
            continue;
        case kStateChoice:
            v.shape = Geometry::kRhombus;
            v.width = v.height = kChoiceSize;
            continue;
        default:
            break;
        }
        if (!SetLabel(name, kFontSize, host, v.label)) return false;
        if (v.cluster) continue;
        v.shape = Geometry::kRound;
        double textWidth = v.label.width, textHeight = std::max(v.label.height, LineHeight(kFontSize));
        if (item.descriptionCount >= 2) {
            if (!SetLabel(v.id, kFontSize, host, item.title) || !SetLabel(item.descriptions, kFontSize, host, item.body)) return false;
            textWidth = std::max(item.title.width, item.body.width);
            textHeight = item.title.height + 2.0 * kRuleGap + item.body.height;
        }
        v.width = textWidth + 2.0 * kNodePadX;
        v.height = textHeight + 2.0 * kStatePadY;
    }
    for (Edge& edge : f.edges) {
        if (edge.hasText && !SetLabel(edge.text, kEdgeFontSize, host, edge.label)) return false;
    }
    if (!LayOutFlow(canvas, f, width, height)) return false;

    // Composites, outer ones first: a rounded box, the name at the top over a rule.
    const Palette& p = canvas.palette;
    std::string& out = canvas.body;
    for (int index : f.clusterOrder) {
        const Vertex& v = f.vertices[static_cast<size_t>(index)];
        Rect(out, v.ax, v.ay, v.width, v.height);
        NumAttr(out, "rx", 5.0);
        ShapePaint(canvas, p.clusterFill, p.clusterStroke, 1.0, v.style);
        out += "/>\n";
        const double top = v.ay + kClusterPad / 2.0 + 2.0;
        LabelLines(canvas, v.label, v.ax + v.width / 2.0, top, kMiddle, p.text, v.style.color);
        const double rule = top + v.label.height + 3.0;
        Rule(out, v.ax, v.ax + v.width, rule, p.clusterStroke, v.style);
        if (canvas.geometry) canvas.geometry->clusters.push_back({ v.ax, v.ay, v.width, v.height, -1 });
    }
    DrawFlowEdges(canvas, f);
    for (size_t index = 0; index < f.vertices.size(); index++) {
        if (!f.vertices[index].cluster) DrawStateNode(canvas, f.vertices[index], items[index], f.nodeIndex[index]);
    }
    // Notes beside their states.
    int node = static_cast<int>(f.vertices.size() - f.clusterOrder.size());
    for (size_t index = 0; index < f.vertices.size(); index++) {
        const Vertex& v = f.vertices[index];
        for (int s = 0; s < 2; s++) {
            if (!(v.sideWidth[s] > 0.0)) continue;
            const double x = v.ax - v.x + v.side[s].x, y = v.ay - v.y + v.side[s].y;
            Rect(out, x, y, v.sideWidth[s], v.sideHeight[s]);
            PaintAttr(out, "fill", p.noteFill);
            PaintAttr(out, "stroke", p.clusterStroke);
            out += " stroke-width=\"1\"/>\n";
            CentredLabel(canvas, items[index].note[s], x + v.sideWidth[s] / 2.0, y + v.sideHeight[s] / 2.0, p.text, {}, node++);
            if (canvas.geometry) canvas.geometry->nodes.push_back({ x, y, v.sideWidth[s], v.sideHeight[s], Geometry::kRect });
        }
    }
    return true;
}
