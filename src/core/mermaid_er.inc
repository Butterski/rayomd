// SPDX-License-Identifier: Apache-2.0

// Entity relationship diagrams (erDiagram): read into a Flow, laid out by FlowLayout, entities drawn
// as tables, relationships with crow's feet, bars and rings at their ends. Included by mermaid.cpp
// inside its anonymous namespace, after mermaid_class.inc (RelationLine); the contract is
// docs/development/native_mermaid.md, *ER diagrams*.

// Limits, each refusing the diagram.
constexpr size_t kMaxEntities = 1000;
constexpr size_t kMaxErRelations = 2000;
constexpr size_t kMaxAttributes = 4000;       // attribute rows of all entities

// Proportions (px).
constexpr double kEntityPadX = 15.0;          // beside the name
constexpr double kEntityPadY = 8.0;           // above and below the name
constexpr double kMinEntityWidth = 100.0;
constexpr double kMinEntityHeight = 75.0;     // an entity without attributes
constexpr double kCellPadX = 8.0;
constexpr double kCellPadY = 4.0;
constexpr double kErRankGap = 36.0;           // room for the marks at both ends of a relationship
constexpr double kErLoopReach = 54.0;         // self relationships: room for the marks at both ends
constexpr double kFootSpread = 8.0;           // half the width of a crow's foot and of a bar
constexpr double kRingRadius = 5.0;

// A relationship's end: its maximum (next to the entity: a bar for one, a crow's foot for many)
// and its minimum (further out: a bar for one, a ring for zero), as flags.
enum : int { kEndMany = 1, kEndZero = 2 };

struct Attribute {
    std::string_view text[4];   // type, name, keys, comment
};

// What an ER diagram adds to a vertex.
struct Entity {
    std::string_view name;      // the alias where given
    std::vector<Attribute> attributes;
    size_t firstCell = 0;                         // its attributes' cells among the diagram's, four a row
    double column[4] = { 0.0, 0.0, 0.0, 0.0 };   // the columns' widths, 0 for an empty one
    double header = 0.0;                          // the name's row
    double row = 0.0;                             // each attribute's row
};

class ErReader {
public:
    ErReader(Flow& flow, std::vector<Entity>& entities, std::vector<int>& ends, Cursor cursor)
        : f_(flow), entities_(entities), ends_(ends), c_(cursor) {}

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
            if (!(block_ >= 0 ? AttributeLine() : Statement())) return false;
            c_.SkipBlanks();
            if (!c_.AtStatementEnd(false)) return false;
        }
        return block_ < 0 && !f_.vertices.empty();
    }

private:
    bool Statement() {
        if (TakeKeyword(c_, "direction", false)) {
            const std::string_view word = c_.Word();
            if (!ParseDir(word, f_.dir)) return false;
            c_.at += word.size();
            return true;
        }
        if (TakeKeyword(c_, "classDef", false)) return ClassDef(c_, f_, false);
        if (TakeKeyword(c_, "class", false)) {
            std::vector<int> targets;
            if (!Names(targets)) return false;
            c_.SkipBlanks();
            return Classes(targets.data(), targets.size());
        }
        if (TakeKeyword(c_, "style", false)) {
            std::vector<int> targets;
            if (!Names(targets)) return false;
            c_.SkipBlanks();
            const std::string_view props = StatementRest(c_, false);
            for (int vertex : targets) ParseStyle(props, f_.vertices[static_cast<size_t>(vertex)].style);
            return true;
        }
        if (c_.StartsWith("accTitle") || c_.StartsWith("accDescr")) return SkipAccessible(c_);
        int from;
        if (!EntityRef(from)) return false;
        c_.SkipBlanks();
        if (c_.Peek() == '{') {
            c_.at++;
            c_.SkipBlanks();
            if (c_.Peek() == '}') c_.at++;
            else block_ = from;
            return true;
        }
        if (c_.AtStatementEnd(false)) return true;
        return Relationship(from);
    }

    // An entity's name: letters, digits, '-', '_' and bytes past ASCII. Made when it is new.
    bool Name(int& vertex) {
        const char* start = c_.at;
        while (!c_.Done() && (IsIdChar(*c_.at) || *c_.at == '-')) c_.at++;
        std::string_view id(start, static_cast<size_t>(c_.at - start));
        if (id.empty()) return false;
        const auto found = f_.names.find(id);
        if (found != f_.names.end()) {
            vertex = found->second;
            return true;
        }
        if (f_.vertices.size() >= kMaxEntities) return false;
        vertex = static_cast<int>(f_.vertices.size());
        f_.vertices.emplace_back();
        f_.vertices.back().id = id;
        f_.names.emplace(id, vertex);
        entities_.emplace_back();
        entities_.back().name = id;
        return true;
    }

    // "a,b".
    bool Names(std::vector<int>& targets) {
        for (;;) {
            int vertex;
            if (!Name(vertex)) return false;
            targets.push_back(vertex);
            if (c_.Peek() != ',') return true;
            c_.at++;
            c_.SkipBlanks();
        }
    }

    // "c1,c2" for each of the `count` vertices at `targets`.
    bool Classes(const int* targets, size_t count) {
        for (;;) {
            const std::string_view name = c_.Word();
            if (name.empty()) return false;
            c_.at += name.size();
            for (size_t k = 0; k < count; k++) {
                int vertex = targets[k];
                f_.classUses.emplace_back(vertex, name);
            }
            if (c_.Peek() != ',') return true;
            c_.at++;
        }
    }

    // A name with an optional alias ("[text]" or "["text"]") and ":::classes".
    bool EntityRef(int& vertex) {
        if (!Name(vertex)) return false;
        if (c_.Peek() == '[') {
            const char* start = c_.at + 1;
            const char* close = start;
            while (close < c_.end && *close != ']' && *close != '\n') close++;
            if (close >= c_.end || *close != ']') return false;
            std::string_view alias = Trim(std::string_view(start, static_cast<size_t>(close - start)));
            if (alias.size() >= 2 && alias.front() == '"' && alias.back() == '"') alias = alias.substr(1, alias.size() - 2);
            if (alias.empty()) return false;
            entities_[static_cast<size_t>(vertex)].name = alias;
            c_.at = close + 1;
        }
        if (c_.StartsWith(":::")) {
            c_.at += 3;
            return Classes(&vertex, 1);
        }
        return true;
    }

    // A cardinality: "|o" or "o|" zero or one, "||" exactly one, "}o" or "o{" zero or more, "}|"
    // or "|{" one or more.
    bool Cardinality(int& end) {
        static const char kForms[][3] = { "|o", "o|", "||", "}o", "o{", "}|", "|{" };
        for (int k = 0; k < 7; k++) {
            if (!c_.StartsWith(kForms[k])) continue;
            end = (k >= 3 ? kEndMany : 0) | (k < 2 || k == 3 || k == 4 ? kEndZero : 0);
            c_.at += 2;
            return true;
        }
        return false;
    }

    // "A ||--o{ B : label", the label a word or quoted.
    bool Relationship(int from) {
        int ends[2];
        Edge edge;
        if (!Cardinality(ends[0])) return false;
        if (c_.StartsWith("--")) edge.line = kSolid;
        else if (c_.StartsWith("..")) edge.line = kDotted;
        else return false;
        c_.at += 2;
        if (!Cardinality(ends[1])) return false;
        c_.SkipBlanks();
        edge.from = from;
        if (!EntityRef(edge.to)) return false;
        c_.SkipBlanks();
        if (c_.Peek() != ':') return false;
        c_.at++;
        c_.SkipBlanks();
        const char* start = c_.at;
        if (c_.Peek() == '"') {
            start++;
            const char* close = start;
            while (close < c_.end && *close != '"' && *close != '\n') close++;
            if (close >= c_.end || *close != '"') return false;
            edge.text = std::string_view(start, static_cast<size_t>(close - start));
            c_.at = close + 1;
        } else {
            while (!c_.Done() && !IsBlank(*c_.at) && *c_.at != '\n' && *c_.at != '"') c_.at++;
            edge.text = std::string_view(start, static_cast<size_t>(c_.at - start));
            if (edge.text.empty()) return false;
        }
        edge.hasText = !Trim(edge.text).empty();
        if (f_.edges.size() >= kMaxErRelations) return false;
        f_.edges.push_back(edge);
        ends_.push_back(ends[0]);
        ends_.push_back(ends[1]);
        return true;
    }

    // A run of a type's or a name's characters: letters, digits, '-', '_', brackets, parentheses,
    // bytes past ASCII; a type may end with '?'.
    std::string_view Token() {
        const char* start = c_.at;
        while (!c_.Done()) {
            const char ch = *c_.at;
            if (!(IsIdChar(ch) || ch == '-' || ch == '[' || ch == ']' || ch == '(' || ch == ')' || ch == '?' || ch == '*' || ch == ',')) break;
            c_.at++;
        }
        return std::string_view(start, static_cast<size_t>(c_.at - start));
    }

    // "}" or "type name [PK, FK, UK] ["comment"]".
    bool AttributeLine() {
        if (c_.Peek() == '}') {
            block_ = -1;
            c_.at++;
            return true;
        }
        if (++attributes_ > kMaxAttributes) return false;
        Attribute attribute;
        const std::string_view type = Token();
        c_.SkipBlanks();
        const std::string_view name = Token();
        if (type.empty() || !IsAlpha(type.front()) || name.empty() || !(IsAlpha(name.front()) || name.front() == '*' || name.front() == '_')) {
            return false;
        }
        attribute.text[0] = type;
        attribute.text[1] = name;
        c_.SkipBlanks();
        // Keys: PK, FK and UK, separated by commas.
        const char* keys = c_.at;
        while (c_.StartsWith("PK") || c_.StartsWith("FK") || c_.StartsWith("UK")) {
            c_.at += 2;
            c_.SkipBlanks();
            if (c_.Peek() != ',') break;
            c_.at++;
            c_.SkipBlanks();
        }
        attribute.text[2] = Trim(std::string_view(keys, static_cast<size_t>(c_.at - keys)));
        if (!attribute.text[2].empty() && attribute.text[2].back() == ',') return false;
        if (c_.Peek() == '"') {
            const char* start = c_.at + 1;
            const char* close = start;
            while (close < c_.end && *close != '"' && *close != '\n') close++;
            if (close >= c_.end || *close != '"') return false;
            attribute.text[3] = std::string_view(start, static_cast<size_t>(close - start));
            c_.at = close + 1;
        }
        entities_[static_cast<size_t>(block_)].attributes.push_back(attribute);
        return true;
    }

    Flow& f_;
    std::vector<Entity>& entities_;
    std::vector<int>& ends_;     // two per relationship
    Cursor c_;
    int block_ = -1;             // the entity whose attribute block is open
    size_t attributes_ = 0;
};

// A short line across or along a relationship, from `a` to `b`.
void MarkLine(std::string& out, Point a, Point b, uint32_t rgb) {
    out += "<path d=\"M";
    PointText(out, a);
    out += " L";
    PointText(out, b);
    out += '"';
    PaintAttr(out, "fill", 0, "none");
    PaintAttr(out, "stroke", rgb);
    NumAttr(out, "stroke-width", kRelationWidth);
    out += "/>\n";
}

// Where the minimum's mark is centred, measured from the entity along the line.
double MinimumAt(int end) {
    return end & kEndZero ? (end & kEndMany ? 16.0 : 8.0) + 5.0 + kRingRadius : end & kEndMany ? 22.0 : 14.0;
}

// How far back the line stops for an end's marks: before a ring, which stays hollow.
double ErCut(int end) {
    return end & kEndZero ? MinimumAt(end) + kRingRadius : 0.0;
}

// The marks at an end touching the entity at `tip`, the line coming in along (ux, uy).
void DrawErEnd(std::string& out, int end, Point tip, double ux, double uy, uint32_t rgb) {
    const double nx = -uy, ny = ux;
    auto at = [&](double back, double side) { return Point{ tip.x - ux * back + nx * side, tip.y - uy * back + ny * side }; };
    if (end & kEndMany) {
        MarkLine(out, at(0.0, kFootSpread), at(16.0, 0.0), rgb);
        MarkLine(out, at(0.0, -kFootSpread), at(16.0, 0.0), rgb);
    } else {
        MarkLine(out, at(8.0, kFootSpread), at(8.0, -kFootSpread), rgb);
    }
    const double minimum = MinimumAt(end);
    if (end & kEndZero) {
        out += "<circle";
        NumAttr(out, "cx", at(minimum, 0.0).x);
        NumAttr(out, "cy", at(minimum, 0.0).y);
        NumAttr(out, "r", kRingRadius);
        PaintAttr(out, "fill", 0, "none");
        PaintAttr(out, "stroke", rgb);
        NumAttr(out, "stroke-width", kRelationWidth);
        out += "/>\n";
        // The line on from the ring to the entity.
        MarkLine(out, at(minimum - kRingRadius, 0.0), tip, rgb);
    } else {
        MarkLine(out, at(minimum, kFootSpread), at(minimum, -kFootSpread), rgb);
    }
}

void DrawEntity(Canvas& canvas, const Vertex& v, const Entity& entity, const Label* cells, int index) {
    std::string& out = canvas.body;
    const Palette& p = canvas.palette;
    const double x = v.ax, y = v.ay, w = v.width;
    Rect(out, x, y, w, v.height);
    ShapePaint(canvas, p.nodeFill, p.nodeStroke, 1.0, v.style);
    out += "/>\n";
    CentredLabel(canvas, v.label, x + w / 2.0, y + entity.header / 2.0, p.text, v.style.color, index);
    // Rows alternating two tints of the node fill, the cells' texts left-aligned.
    double top = y + entity.header;
    // The last column takes what the box has more than the columns: no divider after it.
    int last = 0;
    for (int c = 0; c < 4; c++) {
        if (entity.column[c] > 0.0) last = c;
    }
    for (size_t k = 0; k < entity.attributes.size(); k++) {
        Rect(out, x, top, w, entity.row);
        PaintAttr(out, "fill", Mix(p.nodeFill, 0xFFFFFF, k % 2 == 0 ? 0.6 : 0.85));
        PaintAttr(out, "stroke", p.nodeStroke, v.style.stroke);
        out += " stroke-width=\"1\"/>\n";
        double left = x;
        for (int c = 0; c <= last; c++) {
            if (entity.column[c] <= 0.0) continue;
            LabelLines(canvas, cells[4 * k + static_cast<size_t>(c)], left + kCellPadX, top + kCellPadY, kStart, p.text, v.style.color, index);
            left += entity.column[c];
            if (c < last) Line(out, { left, top }, { left, top + entity.row }, p.nodeStroke, 1.0);
        }
        top += entity.row;
    }
    if (canvas.geometry) canvas.geometry->nodes.push_back({ x, y, w, v.height, Geometry::kRect });
}

bool DrawEr(Canvas& canvas, Cursor cursor, double& width, double& height) {
    cursor.SkipBlanks();
    if (!cursor.AtStatementEnd(false)) return false;
    Flow f;
    std::vector<Entity> entities;
    std::vector<int> ends;
    if (!ErReader(f, entities, ends, cursor).Read()) return false;
    ResolveStyles(f);
    SvgHost& host = canvas.host;
    f.rankGap = kErRankGap;
    f.loopReach = kErLoopReach;

    // Tables: the name's row, then a row per attribute with its columns as wide as their widest
    // cell; empty columns left out.
    size_t rows = 0;
    for (Entity& entity : entities) {
        entity.firstCell = 4 * rows;
        rows += entity.attributes.size();
    }
    std::vector<Label> cells(4 * rows);
    for (size_t index = 0; index < f.vertices.size(); index++) {
        Vertex& v = f.vertices[index];
        Entity& entity = entities[index];
        if (!SetLabel(entity.name, kFontSize, host, v.label)) return false;
        entity.header = std::max(v.label.height, LineHeight(kFontSize)) + 2.0 * kEntityPadY;
        double lines = 1.0;
        Label* cell = cells.data() + entity.firstCell;
        for (const Attribute& attribute : entity.attributes) {
            for (int c = 0; c < 4; c++, cell++) {
                if (!SetLabel(attribute.text[c], kEdgeFontSize, host, *cell)) return false;
                if (!cell->text.empty()) entity.column[c] = std::max(entity.column[c], cell->width + 2.0 * kCellPadX);
                lines = std::max(lines, cell->height / LineHeight(kEdgeFontSize));
            }
        }
        entity.row = lines * LineHeight(kEdgeFontSize) + 2.0 * kCellPadY;
        const double columns = entity.column[0] + entity.column[1] + entity.column[2] + entity.column[3];
        v.width = std::max(std::max(v.label.width + 2.0 * kEntityPadX, columns), kMinEntityWidth);
        v.height = entity.attributes.empty() ? std::max(entity.header, kMinEntityHeight) : entity.header + entity.row * static_cast<double>(entity.attributes.size());
        if (entity.attributes.empty()) entity.header = v.height;
    }
    for (Edge& edge : f.edges) {
        if (edge.hasText && !SetLabel(edge.text, kEdgeFontSize, host, edge.label)) return false;
    }
    if (!LayOutFlow(canvas, f, width, height)) return false;

    std::vector<int> loops(f.vertices.size(), 0);
    for (size_t k = 0; k < f.edges.size(); k++) {
        const Edge& edge = f.edges[k];
        const double cut[2] = { ErCut(ends[2 * k]), ErCut(ends[2 * k + 1]) };
        RelationEnds at;
        RelationLine(canvas, f, edge, edge.from == edge.to ? loops[static_cast<size_t>(edge.from)]++ : 0, cut, at);
        for (int side = 0; side < 2; side++) DrawErEnd(canvas.body, ends[2 * k + side], at.at[side], at.ux[side], at.uy[side], canvas.palette.line);
    }
    RelationLabels(canvas, f);
    for (size_t index = 0; index < f.vertices.size(); index++) {
        DrawEntity(canvas, f.vertices[index], entities[index], cells.data() + entities[index].firstCell, f.nodeIndex[index]);
    }
    return true;
}
