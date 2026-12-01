// SPDX-License-Identifier: Apache-2.0

// Class diagrams (classDiagram): read into a Flow, laid out by FlowLayout (namespaces are its
// subgraphs), drawn as UML class boxes with UML marks at the relations' ends. Included by
// mermaid.cpp inside its anonymous namespace, after mermaid_state.inc; the contract is
// docs/development/native_mermaid.md, *Class diagrams*. The relation drawing (RelationLine,
// EndLabels) is shared with ER diagrams.

// Limits, each refusing the diagram.
constexpr size_t kMaxClassBoxes = 1000;      // classes and notes
constexpr size_t kMaxNamespaces = 256;
constexpr size_t kMaxRelations = 2000;       // relations and the links of notes
constexpr size_t kMaxMembers = 4000;         // attributes, methods and annotations of all classes

// Proportions (px).
constexpr double kClassPadX = 10.0;
constexpr double kClassPadY = 8.0;           // above and below the name
constexpr double kMemberPadY = 6.0;          // above and below a compartment's members
constexpr double kEmptyCompartment = 12.0;   // the height of a compartment without members
constexpr double kMarkLength = 18.0;         // triangles and diamonds along the line
constexpr double kMarkHalfWidth = 7.0;
constexpr double kRelationWidth = 1.5;       // relation lines and marks
constexpr double kEndLabelGap = 4.0;         // between a cardinality and its line and mark

// The mark at a relation's end.
enum ClassMark : uint8_t { kNoMark, kTriangleMark, kCompositionMark, kAggregationMark, kArrowMark };

struct Member {
    Label label;
    bool underline = false;   // static
};

// What a class diagram adds to a vertex.
struct ClassBox {
    bool note = false;
    std::string name;                        // the name as drawn: generics as <T>, or the label
    std::vector<std::string> annotations;    // as written, without << >>
    std::vector<std::pair<std::string, bool>> attributes, methods;   // as drawn; static
    Label header;
    std::vector<Member> members[2];          // attributes, methods
    double compartment[2] = { 0.0, 0.0 };    // their heights
};

// What a class diagram adds to an edge.
struct Relation {
    ClassMark mark[2] = { kNoMark, kNoMark };   // at the source and the target
    std::string_view card[2];                   // the cardinalities, as written
    Label cardLabel[2];
};

// Mermaid's generics: "~T~" as "<T>", nested ("List~List~int~~"). A '~' opens where an id
// character follows, else closes; a leading '~' is the package visibility. Text whose generics do
// not balance stays as written.
std::string Generics(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    int depth = 0;
    for (size_t at = 0; at < text.size(); at++) {
        const char ch = text[at];
        if (ch == '~' && at > 0) {
            if (at + 1 < text.size() && IsIdChar(text[at + 1])) {
                out += '<';
                depth++;
                continue;
            }
            if (depth > 0) {
                out += '>';
                depth--;
                continue;
            }
        }
        out += ch;
    }
    if (depth != 0) out.assign(text);
    return out;
}

class ClassReader {
public:
    ClassReader(Flow& flow, std::vector<ClassBox>& boxes, std::vector<Relation>& relations, Cursor cursor)
        : f_(flow), boxes_(boxes), relations_(relations), c_(cursor) {}

    bool Read() {
        for (;;) {
            c_.SkipBlanks();
            if (c_.Done()) break;
            if (*c_.at == '\n' || *c_.at == ';') {
                c_.at++;
                continue;
            }
            if (c_.StartsWith("%%")) {
                c_.Line();
                continue;
            }
            if (!(body_ >= 0 ? BodyLine() : Statement())) return false;
            c_.SkipBlanks();
            if (!c_.AtStatementEnd(true)) return false;
        }
        return body_ < 0 && namespace_ < 0 && !f_.vertices.empty();
    }

private:
    bool Statement() {
        if (c_.Peek() == '}') {
            if (namespace_ < 0) return false;
            namespace_ = -1;
            c_.at++;
            return true;
        }
        // A namespace holds class statements only.
        if (TakeKeyword(c_, "class", true)) return ClassStatement();
        if (namespace_ >= 0) return false;
        if (TakeKeyword(c_, "namespace", true)) return Namespace();
        if (TakeKeyword(c_, "direction", true)) {
            const std::string_view word = c_.Word();
            if (!ParseDir(word, f_.dir)) return false;
            c_.at += word.size();
            return true;
        }
        if (TakeKeyword(c_, "note", true)) return Note();
        if (TakeKeyword(c_, "classDef", true)) return ClassDef(c_, f_, true);
        if (TakeKeyword(c_, "cssClass", true)) return CssClass();
        if (TakeKeyword(c_, "style", true)) {
            int vertex;
            if (!Name(vertex)) return false;
            c_.SkipBlanks();
            ParseStyle(StatementRest(c_, true), f_.vertices[static_cast<size_t>(vertex)].style);
            return true;
        }
        // Statements that change nothing drawn: interaction ("click A ...", "link A ...",
        // "callback A ...") and accessibility.
        for (const char* word : { "click", "link", "callback" }) {
            Cursor probe = c_;
            if (TakeKeyword(probe, word, true) && IsIdChar(probe.Peek())) {
                c_ = probe;
                StatementRest(c_, true);
                return true;
            }
        }
        if (c_.StartsWith("accTitle") || c_.StartsWith("accDescr")) return SkipAccessible(c_);
        if (c_.StartsWith("<<")) {
            std::string_view annotation;
            int vertex;
            if (!Annotation(annotation)) return false;
            c_.SkipBlanks();
            if (!Name(vertex)) return false;
            return AddAnnotation(vertex, annotation);
        }
        return RelationOrMember();
    }

    // A class's name: letters, digits, '_', bytes past ASCII and '-' between them, then an
    // optional generic "~T~". The class, made when it is new.
    bool Name(int& vertex) {
        const char* start = c_.at;
        while (!c_.Done() && (IsIdChar(*c_.at) || (*c_.at == '-' && c_.at > start && IsIdChar(c_.Peek(1))))) c_.at++;
        const std::string_view id(start, static_cast<size_t>(c_.at - start));
        if (id.empty()) return false;
        std::string_view generic;
        if (c_.Peek() == '~' && IsIdChar(c_.Peek(1))) {
            int depth = 0;
            const char* at = c_.at;
            for (; at < c_.end && !IsBlank(*at) && *at != '\n'; at++) {
                if (*at != '~') continue;
                depth += at + 1 < c_.end && IsIdChar(at[1]) ? 1 : -1;
                if (depth == 0) break;
            }
            if (depth != 0) return false;
            c_.at = at + 1;
            generic = std::string_view(start, static_cast<size_t>(c_.at - start));
        }
        const auto found = f_.names.find(id);
        if (found != f_.names.end()) {
            vertex = found->second;
        } else {
            if (!NewBox(vertex)) return false;
            f_.vertices[static_cast<size_t>(vertex)].id = id;
            f_.names.emplace(id, vertex);
            boxes_[static_cast<size_t>(vertex)].name.assign(id);
        }
        if (!generic.empty()) boxes_[static_cast<size_t>(vertex)].name = Generics(generic);
        // A class belongs to the namespace it is first declared in.
        Vertex& v = f_.vertices[static_cast<size_t>(vertex)];
        if (namespace_ >= 0 && !v.placed) {
            v.parent = namespace_;
            v.placed = true;
        }
        return true;
    }

    bool NewBox(int& vertex) {
        if (f_.nodes++ >= kMaxClassBoxes) return false;
        vertex = static_cast<int>(f_.vertices.size());
        f_.vertices.emplace_back();
        f_.vertices.back().parent = namespace_;
        f_.vertices.back().placed = namespace_ >= 0;
        boxes_.emplace_back();
        return true;
    }

    // "<<text>>".
    bool Annotation(std::string_view& text) {
        const char* start = c_.at + 2;
        const char* close = start;
        while (close + 1 < c_.end && *close != '\n' && !(close[0] == '>' && close[1] == '>')) close++;
        if (close + 1 >= c_.end || *close == '\n') return false;
        text = Trim(std::string_view(start, static_cast<size_t>(close - start)));
        c_.at = close + 2;
        return !text.empty();
    }

    bool AddAnnotation(int vertex, std::string_view text) {
        if (++members_ > kMaxMembers) return false;
        boxes_[static_cast<size_t>(vertex)].annotations.emplace_back(text);
        return true;
    }

    // A member as written: a method where it holds '(', static with a trailing '$' (after the
    // parameters or the return type), abstract with '*', both left out of the text.
    bool AddMember(int vertex, std::string_view text) {
        if (text.empty() || ++members_ > kMaxMembers) return false;
        ClassBox& box = boxes_[static_cast<size_t>(vertex)];
        const bool method = text.find('(') != std::string_view::npos;
        bool isStatic = false;
        std::string drawn;
        if (text.back() == '$' || text.back() == '*') {
            isStatic = text.back() == '$';
            drawn = Generics(Trim(text.substr(0, text.size() - 1)));
        } else {
            const size_t close = method ? text.rfind(')') : std::string_view::npos;
            if (close != std::string_view::npos && close + 1 < text.size() && (text[close + 1] == '$' || text[close + 1] == '*')) {
                isStatic = text[close + 1] == '$';
                drawn = Generics(std::string(text.substr(0, close + 1)) + std::string(text.substr(close + 2)));
            } else {
                drawn = Generics(text);
            }
        }
        (method ? box.methods : box.attributes).emplace_back(std::move(drawn), isStatic);
        return true;
    }

    // "class A", "class A~T~", "class A["label"]", "class A:::name", "class A <<x>>", "class A {".
    bool ClassStatement() {
        int vertex;
        if (!Name(vertex)) return false;
        if (c_.StartsWith("[\"")) {
            const char* start = c_.at + 2;
            const char* close = start;
            while (close < c_.end && *close != '"' && *close != '\n') close++;
            if (close + 1 >= c_.end || *close != '"' || close[1] != ']') return false;
            boxes_[static_cast<size_t>(vertex)].name.assign(start, static_cast<size_t>(close - start));
            c_.at = close + 2;
        }
        if (!StyleClass(vertex)) return false;
        c_.SkipBlanks();
        if (c_.StartsWith("<<")) {
            std::string_view annotation;
            if (!Annotation(annotation) || !AddAnnotation(vertex, annotation)) return false;
            c_.SkipBlanks();
        }
        if (c_.Peek() == '{') {
            c_.at++;
            c_.SkipBlanks();
            if (c_.Peek() == '}') c_.at++;
            else body_ = vertex;
        }
        return true;
    }

    bool StyleClass(int vertex) {
        if (!c_.StartsWith(":::")) return true;
        c_.at += 3;
        const std::string_view name = c_.Word();
        if (name.empty()) return false;
        c_.at += name.size();
        f_.classUses.emplace_back(vertex, name);
        return true;
    }

    // A line of a class's body: "}", "<<annotation>>" or a member.
    bool BodyLine() {
        if (c_.Peek() == '}') {
            body_ = -1;
            c_.at++;
            return true;
        }
        if (c_.StartsWith("<<")) {
            std::string_view annotation;
            return Annotation(annotation) && AddAnnotation(body_, annotation);
        }
        return AddMember(body_, StatementRest(c_, true));
    }

    bool Namespace() {
        const char* start = c_.at;
        while (!c_.Done() && (IsIdChar(*c_.at) || *c_.at == '.')) c_.at++;
        const std::string_view name(start, static_cast<size_t>(c_.at - start));
        c_.SkipBlanks();
        if (name.empty() || c_.Peek() != '{') return false;
        c_.at++;
        const auto found = namespaces_.find(name);
        if (found != namespaces_.end()) {
            namespace_ = found->second;
            return true;
        }
        if (namespaces_.size() >= kMaxNamespaces) return false;
        namespace_ = static_cast<int>(f_.vertices.size());
        f_.vertices.emplace_back();
        Vertex& v = f_.vertices.back();
        v.cluster = true;
        v.placed = true;
        v.id = name;
        boxes_.emplace_back();
        boxes_.back().name.assign(name);
        namespaces_.emplace(name, namespace_);
        return true;
    }

    // A quoted text on this line.
    bool Quoted(std::string_view& text) {
        if (c_.Peek() != '"') return false;
        const char* start = c_.at + 1;
        const char* close = start;
        while (close < c_.end && *close != '"' && *close != '\n') close++;
        if (close >= c_.end || *close != '"') return false;
        text = std::string_view(start, static_cast<size_t>(close - start));
        c_.at = close + 1;
        return true;
    }

    // "note "text"", "note for A "text"": a note box, joined to its class by a dashed line.
    bool Note() {
        int target = -1;
        if (TakeKeyword(c_, "for", true)) {
            if (!Name(target)) return false;
            c_.SkipBlanks();
        }
        std::string_view text;
        int vertex;
        if (!Quoted(text) || Trim(text).empty() || !NewBox(vertex)) return false;
        ClassBox& box = boxes_[static_cast<size_t>(vertex)];
        box.note = true;
        // "\n" in a note breaks the line, as <br> does.
        for (size_t at = 0; at < text.size(); at++) {
            if (text[at] == '\\' && at + 1 < text.size() && text[at + 1] == 'n') {
                box.name += "<br>";
                at++;
            } else {
                box.name += text[at];
            }
        }
        if (target < 0) return true;
        Edge edge;
        edge.from = vertex;
        edge.to = target;
        edge.line = kDotted;
        return AddRelation(edge, Relation());
    }

    bool AddRelation(const Edge& edge, const Relation& relation) {
        if (f_.edges.size() >= kMaxRelations) return false;
        f_.edges.push_back(edge);
        relations_.push_back(relation);
        return true;
    }

    // "cssClass "A,B" name".
    bool CssClass() {
        std::string_view list;
        if (!Quoted(list)) return false;
        c_.SkipBlanks();
        const std::string_view name = c_.Word();
        if (name.empty()) return false;
        c_.at += name.size();
        size_t at = 0;
        while (at <= list.size()) {
            const size_t comma = std::min(list.find(',', at), list.size());
            const std::string_view id = Trim(list.substr(at, comma - at));
            const auto found = f_.names.find(id);
            if (found == f_.names.end()) return false;
            f_.classUses.emplace_back(found->second, name);
            at = comma + 1;
        }
        return true;
    }

    // The mark at the start of a relation's line, before "--" or "..".
    bool StartMark(ClassMark& mark) {
        mark = kNoMark;
        if (c_.StartsWith("()")) return false;   // lollipop interfaces
        if (c_.StartsWith("<|")) {
            mark = kTriangleMark;
            c_.at += 2;
        } else if (c_.Peek() == '*') {
            mark = kCompositionMark;
            c_.at++;
        } else if (c_.Peek() == 'o' && (c_.Peek(1) == '-' || c_.Peek(1) == '.')) {
            mark = kAggregationMark;
            c_.at++;
        } else if (c_.Peek() == '<') {
            mark = kArrowMark;
            c_.at++;
        }
        return true;
    }

    bool EndMark(ClassMark& mark) {
        mark = kNoMark;
        if (c_.StartsWith("()")) return false;
        if (c_.StartsWith("|>")) {
            mark = kTriangleMark;
            c_.at += 2;
        } else if (c_.Peek() == '*') {
            mark = kCompositionMark;
            c_.at++;
        } else if (c_.Peek() == 'o' && !IsIdChar(c_.Peek(1))) {
            mark = kAggregationMark;
            c_.at++;
        } else if (c_.Peek() == '>') {
            mark = kArrowMark;
            c_.at++;
        }
        return true;
    }

    // "A : member", "A:::name", or a relation: A ["card"] mark-line-mark ["card"] B [: label].
    bool RelationOrMember() {
        int from;
        if (!Name(from)) return false;
        if (c_.StartsWith(":::")) return StyleClass(from);
        c_.SkipBlanks();
        if (c_.Peek() == ':') {
            c_.at++;
            c_.SkipBlanks();
            return AddMember(from, StatementRest(c_, true));
        }
        Relation relation;
        if (c_.Peek() == '"') {
            if (!Quoted(relation.card[0])) return false;
            c_.SkipBlanks();
        }
        Edge edge;
        if (!StartMark(relation.mark[0])) return false;
        if (c_.StartsWith("--")) edge.line = kSolid;
        else if (c_.StartsWith("..")) edge.line = kDotted;
        else return false;
        c_.at += 2;
        if (!EndMark(relation.mark[1])) return false;
        c_.SkipBlanks();
        if (c_.Peek() == '"') {
            if (!Quoted(relation.card[1])) return false;
            c_.SkipBlanks();
        }
        edge.from = from;
        if (!Name(edge.to) || c_.StartsWith(":::")) return false;
        c_.SkipBlanks();
        if (c_.Peek() == ':') {
            c_.at++;
            edge.text = StatementRest(c_, true);
            edge.hasText = !edge.text.empty();
        }
        return AddRelation(edge, relation);
    }

    Flow& f_;
    std::vector<ClassBox>& boxes_;
    std::vector<Relation>& relations_;
    Cursor c_;
    int body_ = -1;        // the class whose body is open
    int namespace_ = -1;   // the namespace open
    size_t members_ = 0;
    std::unordered_map<std::string_view, int> namespaces_;
};

// ---- Relations (shared with ER diagrams)

// A drawn relation's ends: where it touches each node, and the unit vector pointing into it.
struct RelationEnds {
    Point at[2];
    double ux[2], uy[2];
};

// Draws a laid out edge, or a node's self loop `nth` (0 the innermost), its ends cut back by
// `cut` for the marks there, dashed where `dotted`; records its ends.
void RelationLine(Canvas& canvas, const Flow& f, const Edge& edge, int nth, const double (&cut)[2], RelationEnds& ends) {
    std::string& out = canvas.body;
    if (edge.from == edge.to) {
        const Vertex& v = f.vertices[static_cast<size_t>(edge.from)];
        Point c1, c2;
        LoopCurve(f, v, nth, ends.at[0], c1, c2, ends.at[1]);
        Direction(c1, ends.at[0], ends.ux[0], ends.uy[0]);
        Direction(c2, ends.at[1], ends.ux[1], ends.uy[1]);
        out += "<path d=\"M";
        PointText(out, { ends.at[0].x - ends.ux[0] * cut[0], ends.at[0].y - ends.uy[0] * cut[0] });
        out += " C";
        PointText(out, c1);
        out += ' ';
        PointText(out, c2);
        out += ' ';
        PointText(out, { ends.at[1].x - ends.ux[1] * cut[1], ends.at[1].y - ends.uy[1] * cut[1] });
        out += '"';
    } else {
        const std::vector<Point>& points = edge.points;
        const size_t n = points.size();
        ends.at[0] = points[0];
        ends.at[1] = points[n - 1];
        Direction(points[1], points[0], ends.ux[0], ends.uy[0]);
        Direction(points[n - 2], points[n - 1], ends.ux[1], ends.uy[1]);
        EdgePath(out, points, cut[0], cut[1]);
    }
    PaintAttr(out, "fill", 0, "none");
    PaintAttr(out, "stroke", canvas.palette.line);
    NumAttr(out, "stroke-width", kRelationWidth);
    if (edge.line == kDotted) out += " stroke-dasharray=\"4 3\"";
    out += "/>\n";
    canvas.painted = true;
    if (Geometry* geometry = canvas.geometry) {
        for (int side = 0; side < 2; side++) {
            const int vertex = side == 0 ? edge.from : edge.to;
            geometry->ends.push_back({ ends.at[side].x, ends.at[side].y, f.nodeIndex[static_cast<size_t>(vertex)] });
        }
    }
}

// The relations' labels: on their middle, or below or beside their node's self loops.
void RelationLabels(Canvas& canvas, const Flow& f) {
    std::vector<double> loopLabels(f.vertices.size(), 0.0);
    for (size_t index = 0; index < f.vertices.size(); index++) {
        if (f.vertices[index].loops > 0) loopLabels[index] = LoopLabelTop(f, f.vertices[index]);
    }
    for (const Edge& edge : f.edges) {
        if (!edge.hasText) continue;
        if (edge.from != edge.to) EdgeLabel(canvas, edge.label, edge.labelAt);
        else LoopLabel(canvas, f, f.vertices[static_cast<size_t>(edge.from)], edge.label, loopLabels[static_cast<size_t>(edge.from)]);
    }
}

// The labels at the ends of relations (cardinalities): beside the line past its mark, on the side
// towards the node's middle or else the other, moved along the line until they clear the node,
// the marks at it and the labels already placed there. At a node with more than kCrowdedEnds
// ends, each label takes its first place: the work stays linear.
constexpr size_t kCrowdedEnds = 64;

class EndLabels {
public:
    explicit EndLabels(size_t vertices) : near_(vertices), ends_(vertices, 0) {}

    // The room of a mark (or of the line's end without one) at end `owner` of a node, and of the
    // line's next 36 px.
    void Mark(int vertex, int owner, Point end, double ux, double uy, double mark) {
        std::vector<Near>& near = near_[static_cast<size_t>(vertex)];
        if (++ends_[static_cast<size_t>(vertex)] > kCrowdedEnds) return;
        const double reach = std::max(mark, 4.0), half = std::max(kMarkHalfWidth, reach / 2.0);
        const double cx = end.x - ux * reach / 2.0, cy = end.y - uy * reach / 2.0;
        near.push_back({ { cx - half, cy - half, 2.0 * half, 2.0 * half, 0 }, owner });
        for (double at = reach + 6.0; at <= reach + 36.0; at += 6.0) {
            near.push_back({ { end.x - ux * at - 3.0, end.y - uy * at - 3.0, 6.0, 6.0, 0 }, owner });
        }
    }

    void Place(Canvas& canvas, const Vertex& node, int vertex, int owner, const Label& label, Point end, double ux, double uy, double mark) {
        if (label.text.empty()) return;
        // Along the line away from the node, and the normal towards the node's middle.
        const double ax = -ux, ay = -uy;
        double nx = -ay, ny = ax;
        if (nx * (node.ax + node.width / 2.0 - end.x) + ny * (node.ay + node.height / 2.0 - end.y) < -0.5) {
            nx = -nx;
            ny = -ny;
        }
        const double w = label.width, h = label.height;
        const double along = Abs(ax) * w / 2.0 + Abs(ay) * h / 2.0, across = kEndLabelGap + Abs(nx) * w / 2.0 + Abs(ny) * h / 2.0;
        double reach = mark + kEndLabelGap + along;
        Geometry::Box box{};
        bool clear = false;
        for (int attempt = 0; attempt < 8 && !clear; attempt++, reach += 6.0) {
            for (double side = 1.0; side >= -1.0 && !clear; side -= 2.0) {
                const double cx = end.x + ax * reach + side * nx * across, cy = end.y + ay * reach + side * ny * across;
                box = { cx - w / 2.0, cy - h / 2.0, w, h, 0 };
                clear = ends_[static_cast<size_t>(vertex)] > kCrowdedEnds || Clear(box, node, owner, near_[static_cast<size_t>(vertex)]);
            }
        }
        near_[static_cast<size_t>(vertex)].push_back({ box, -1 });
        CentredLabel(canvas, label, box.x + w / 2.0, box.y + h / 2.0, canvas.palette.text);
    }

    // The room a label needs between a node row and the next layer of bends.
    static double Room(const Label& label, bool horizontal, double mark) {
        if (label.text.empty()) return 0.0;
        return mark + 2.0 * kEndLabelGap + (horizontal ? label.width : label.height) + 2.0;
    }

private:
    struct Near {
        Geometry::Box box;
        int owner;   // the end whose mark it is, -1 for a label
    };

    static bool Overlap(const Geometry::Box& a, double x, double y, double w, double h) {
        return a.x < x + w && x < a.x + a.width && a.y < y + h && y < a.y + a.height;
    }

    static bool Clear(const Geometry::Box& box, const Vertex& node, int owner, const std::vector<Near>& near) {
        if (Overlap(box, node.ax, node.ay, node.width, node.height)) return false;
        for (const Near& other : near) {
            if (other.owner != owner && Overlap(box, other.box.x, other.box.y, other.box.width, other.box.height)) return false;
        }
        return true;
    }

    std::vector<std::vector<Near>> near_;   // by node
    std::vector<size_t> ends_;              // by node
};

// ---- Drawing

// A filled or hollow polygon of a mark.
void MarkPolygon(std::string& out, const Point* points, int count, uint32_t rgb, bool filled) {
    out += "<polygon points=\"";
    for (int k = 0; k < count; k++) {
        if (k > 0) out += ' ';
        PointText(out, points[k]);
    }
    out += '"';
    if (filled) PaintAttr(out, "fill", rgb);
    else PaintAttr(out, "fill", 0, "none");
    PaintAttr(out, "stroke", rgb);
    NumAttr(out, "stroke-width", kRelationWidth);
    out += "/>\n";
}

// How far a mark reaches back along its line from the node.
double MarkCut(ClassMark mark) {
    return mark == kTriangleMark || mark == kCompositionMark || mark == kAggregationMark ? kMarkLength
         : mark == kArrowMark ? kArrowLength - 1.0 : 0.0;
}

// A UML mark with its tip at `tip`, the line coming in along (ux, uy).
void DrawClassMark(std::string& out, ClassMark mark, Point tip, double ux, double uy, uint32_t rgb) {
    const double nx = -uy, ny = ux;
    const Point back{ tip.x - ux * kMarkLength, tip.y - uy * kMarkLength };
    if (mark == kTriangleMark) {
        const Point p[3] = { tip, { back.x + nx * kMarkHalfWidth, back.y + ny * kMarkHalfWidth }, { back.x - nx * kMarkHalfWidth, back.y - ny * kMarkHalfWidth } };
        MarkPolygon(out, p, 3, rgb, false);
    } else if (mark == kCompositionMark || mark == kAggregationMark) {
        const Point mid{ tip.x - ux * kMarkLength / 2.0, tip.y - uy * kMarkLength / 2.0 };
        const double half = kMarkHalfWidth * 0.75;
        const Point p[4] = { tip, { mid.x + nx * half, mid.y + ny * half }, back, { mid.x - nx * half, mid.y - ny * half } };
        MarkPolygon(out, p, 4, rgb, mark == kCompositionMark);
    } else if (mark == kArrowMark) {
        ArrowHead(out, tip, ux, uy, rgb);
    }
}

// Draws each member line of a compartment from `top`, left-aligned, static ones underlined.
void DrawMembers(Canvas& canvas, const std::vector<Member>& members, double x, double top, uint32_t rgb, std::string_view css, int index) {
    for (const Member& member : members) {
        LabelLines(canvas, member.label, x, top, kStart, rgb, css, index);
        if (member.underline) {
            const double lineHeight = LineHeight(member.label.size);
            double baseline = top + (lineHeight - member.label.size) / 2.0 + 0.8 * member.label.size + 2.0;
            const std::string_view text(member.label.text);
            for (size_t begin = 0; begin <= text.size();) {
                const size_t end = std::min(text.find('\n', begin), text.size());
                const double width = canvas.host.TextWidth(text.substr(begin, end - begin), member.label.size, false);
                std::string& out = canvas.body;
                out += "<path d=\"M";
                PointText(out, { x, baseline });
                out += " L";
                PointText(out, { x + width, baseline });
                out += '"';
                PaintAttr(out, "fill", 0, "none");
                PaintAttr(out, "stroke", rgb, css);
                out += " stroke-width=\"1\"/>\n";
                baseline += lineHeight;
                begin = end + 1;
            }
        }
        top += member.label.height;
    }
}

void DrawClassBox(Canvas& canvas, const Vertex& v, const ClassBox& box, int index) {
    std::string& out = canvas.body;
    const Palette& p = canvas.palette;
    const double x = v.ax, y = v.ay, w = v.width, h = v.height;
    Rect(out, x, y, w, h);
    if (box.note) {
        PaintAttr(out, "fill", p.noteFill);
        PaintAttr(out, "stroke", p.clusterStroke);
        out += " stroke-width=\"1\"/>\n";
        CentredLabel(canvas, box.header, x + w / 2.0, y + h / 2.0, p.text, {}, index);
    } else {
        ShapePaint(canvas, p.nodeFill, p.nodeStroke, 1.0, v.style);
        out += "/>\n";
        LabelLines(canvas, box.header, x + w / 2.0, y + kClassPadY, kMiddle, p.text, v.style.color, index);
        double top = y + 2.0 * kClassPadY + box.header.height;
        for (int k = 0; k < 2; k++) {
            Rule(out, x, x + w, top, p.nodeStroke, v.style);
            DrawMembers(canvas, box.members[k], x + kClassPadX, top + kMemberPadY, p.text, v.style.color, index);
            top += box.compartment[k];
        }
    }
    if (canvas.geometry) canvas.geometry->nodes.push_back({ x, y, w, h, Geometry::kRect });
}

// Namespaces, outer ones first, as flowchart subgraphs are drawn.
void DrawClusters(Canvas& canvas, const Flow& f) {
    const Palette& p = canvas.palette;
    for (int index : f.clusterOrder) {
        const Vertex& v = f.vertices[static_cast<size_t>(index)];
        Rect(canvas.body, v.ax, v.ay, v.width, v.height);
        ShapePaint(canvas, p.clusterFill, p.clusterStroke, 1.0, v.style);
        canvas.body += "/>\n";
        LabelLines(canvas, v.label, v.ax + v.width / 2.0, v.ay + kClusterPad / 2.0 + 2.0, kMiddle, p.text, v.style.color);
        if (canvas.geometry) canvas.geometry->clusters.push_back({ v.ax, v.ay, v.width, v.height, -1 });
    }
}

bool DrawClassDiagram(Canvas& canvas, Cursor cursor, double& width, double& height) {
    cursor.SkipBlanks();
    if (!cursor.AtStatementEnd(true)) return false;
    Flow f;
    std::vector<ClassBox> boxes;
    std::vector<Relation> relations;
    if (!ClassReader(f, boxes, relations, cursor).Read()) return false;
    ResolveStyles(f);
    SvgHost& host = canvas.host;

    // Boxes sized to their text: the annotations in guillemets over the name, then the
    // attributes and the methods, an empty compartment keeping a little height.
    std::string header;
    for (size_t index = 0; index < f.vertices.size(); index++) {
        Vertex& v = f.vertices[index];
        ClassBox& box = boxes[index];
        if (v.cluster) {
            if (!SetLabel(box.name, kFontSize, host, v.label)) return false;
            continue;
        }
        if (box.note) {
            v.style = Style();
            if (!SetLabel(box.name, kFontSize, host, box.header)) return false;
            v.width = box.header.width + 2.0 * kNotePadX;
            v.height = box.header.height + 2.0 * kNotePadY;
            continue;
        }
        header.clear();
        for (const std::string& annotation : box.annotations) {
            header += "\xC2\xAB";
            header += annotation;
            header += "\xC2\xBB<br>";
        }
        header += box.name;
        if (!SetLabel(header, kFontSize, host, box.header)) return false;
        double textWidth = box.header.width;
        v.height = box.header.height + 2.0 * kClassPadY;
        for (int k = 0; k < 2; k++) {
            const auto& source = k == 0 ? box.attributes : box.methods;
            box.members[k].resize(source.size());
            double compartment = 0.0;
            for (size_t m = 0; m < source.size(); m++) {
                Member& member = box.members[k][m];
                if (!SetLabel(source[m].first, kFontSize, host, member.label)) return false;
                member.underline = source[m].second;
                if (member.label.text.empty()) member.label.height = LineHeight(kFontSize);
                textWidth = std::max(textWidth, member.label.width);
                compartment += member.label.height;
            }
            box.compartment[k] = source.empty() ? kEmptyCompartment : compartment + 2.0 * kMemberPadY;
            v.height += box.compartment[k];
        }
        v.width = textWidth + 2.0 * kClassPadX;
    }
    // Labels, and the room cardinalities need between the rows.
    const bool horizontal = Horizontal(f.dir);
    for (size_t k = 0; k < f.edges.size(); k++) {
        Edge& edge = f.edges[k];
        Relation& relation = relations[k];
        if (edge.hasText && !SetLabel(edge.text, kEdgeFontSize, host, edge.label)) return false;
        for (int side = 0; side < 2; side++) {
            if (relation.card[side].empty()) continue;
            if (!SetLabel(relation.card[side], kEdgeFontSize, host, relation.cardLabel[side])) return false;
            f.rankGap = std::max(f.rankGap, EndLabels::Room(relation.cardLabel[side], horizontal, MarkCut(relation.mark[side])));
        }
    }
    if (!LayOutFlow(canvas, f, width, height)) return false;

    DrawClusters(canvas, f);
    std::vector<int> loops(f.vertices.size(), 0);
    std::vector<RelationEnds> ends(f.edges.size());
    const uint32_t line = canvas.palette.line;
    for (size_t k = 0; k < f.edges.size(); k++) {
        const Edge& edge = f.edges[k];
        const Relation& relation = relations[k];
        const double cut[2] = { MarkCut(relation.mark[0]), MarkCut(relation.mark[1]) };
        RelationLine(canvas, f, edge, edge.from == edge.to ? loops[static_cast<size_t>(edge.from)]++ : 0, cut, ends[k]);
        for (int side = 0; side < 2; side++) {
            DrawClassMark(canvas.body, relation.mark[side], ends[k].at[side], ends[k].ux[side], ends[k].uy[side], line);
        }
    }
    // Labels over the lines: cardinalities, then the relations' own.
    EndLabels endLabels(f.vertices.size());
    for (int pass = 0; pass < 2; pass++) {
        for (size_t k = 0; k < f.edges.size(); k++) {
            const Edge& edge = f.edges[k];
            for (int side = 0; side < 2; side++) {
                const int vertex = side == 0 ? edge.from : edge.to, owner = static_cast<int>(2 * k) + side;
                const double mark = MarkCut(relations[k].mark[side]);
                const RelationEnds& end = ends[k];
                if (pass == 0) endLabels.Mark(vertex, owner, end.at[side], end.ux[side], end.uy[side], mark);
                else endLabels.Place(canvas, f.vertices[static_cast<size_t>(vertex)], vertex, owner, relations[k].cardLabel[side], end.at[side], end.ux[side], end.uy[side], mark);
            }
        }
    }
    RelationLabels(canvas, f);
    for (size_t index = 0; index < f.vertices.size(); index++) {
        if (!f.vertices[index].cluster) DrawClassBox(canvas, f.vertices[index], boxes[index], f.nodeIndex[index]);
    }
    return true;
}
