// SPDX-License-Identifier: Apache-2.0
#include "content_painter.h"

#include "../common/compiler.h"
#include "../common/exact_math.h"
#include "../raster/flatten.h"

#include <algorithm>
#include <cstring>

namespace TinyPdf::Internal {
namespace {

namespace R = RayoMd::Raster;
namespace ExactMath = RayoMd::ExactMath;

constexpr size_t kMaxStates = 64;
constexpr size_t kMaxDash = 64;   // as ConvertSvg's kMaxDashes

bool IsWhite(char c) {
    return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == '\0';
}

bool IsDelimiter(char c) {
    return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' ||
        c == '%';
}

int HexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// The tokens of a content stream or of a resource list's dictionaries.
class Lexer {
public:
    enum class Kind : uint8_t { End, Number, Name, String, Open, Close, DictOpen, DictClose, Word };

    explicit Lexer(std::string_view text) : s_(text) {}

    Kind Next() {
        for (;;) {
            while (at_ < s_.size() && IsWhite(s_[at_])) at_++;
            if (at_ >= s_.size()) return Kind::End;
            const char c = s_[at_];
            if (c == '%') {
                while (at_ < s_.size() && s_[at_] != '\n' && s_[at_] != '\r') at_++;
                continue;
            }
            if (c == '[') {
                at_++;
                return Kind::Open;
            }
            if (c == ']') {
                at_++;
                return Kind::Close;
            }
            if (c == '<' && at_ + 1 < s_.size() && s_[at_ + 1] == '<') {
                at_ += 2;
                return Kind::DictOpen;
            }
            if (c == '>' && at_ + 1 < s_.size() && s_[at_ + 1] == '>') {
                at_ += 2;
                return Kind::DictClose;
            }
            if (c == '/') {
                const size_t start = ++at_;
                while (at_ < s_.size() && !IsWhite(s_[at_]) && !IsDelimiter(s_[at_])) at_++;
                token = s_.substr(start, at_ - start);
                return Kind::Name;
            }
            if (c == '<') {
                at_++;
                bytes.clear();
                int high = -1;
                for (; at_ < s_.size() && s_[at_] != '>'; at_++) {
                    const int value = HexValue(s_[at_]);
                    if (value < 0) continue;
                    if (high < 0) {
                        high = value;
                    } else {
                        bytes += static_cast<char>(high << 4 | value);
                        high = -1;
                    }
                }
                if (high >= 0) bytes += static_cast<char>(high << 4);
                if (at_ < s_.size()) at_++;
                return Kind::String;
            }
            if (c == '(') {
                LiteralString();
                return Kind::String;
            }
            if (c == '+' || c == '-' || c == '.' || (c >= '0' && c <= '9')) {
                Number();
                return Kind::Number;
            }
            const size_t start = at_;
            while (at_ < s_.size() && !IsWhite(s_[at_]) && !IsDelimiter(s_[at_])) at_++;
            if (at_ == start) {   // a delimiter of nothing above (')', '>', '{', '}'): passed over
                at_++;
                continue;
            }
            token = s_.substr(start, at_ - start);
            return Kind::Word;
        }
    }

    double number = 0;
    std::string_view token;
    std::string bytes;

private:
    void Number() {
        bool negative = false;
        if (s_[at_] == '+' || s_[at_] == '-') negative = s_[at_++] == '-';
        double value = 0;
        while (at_ < s_.size() && s_[at_] >= '0' && s_[at_] <= '9') value = value * 10 + (s_[at_++] - '0');
        if (at_ < s_.size() && s_[at_] == '.') {
            at_++;
            double scale = 0.1;
            while (at_ < s_.size() && s_[at_] >= '0' && s_[at_] <= '9') {
                value += (s_[at_++] - '0') * scale;
                scale *= 0.1;
            }
        }
        while (at_ < s_.size() && !IsWhite(s_[at_]) && !IsDelimiter(s_[at_])) at_++;   // "1.2.3", "1e5"
        number = negative ? -value : value;
    }

    void LiteralString() {
        bytes.clear();
        at_++;
        size_t depth = 1;
        while (at_ < s_.size()) {
            const char c = s_[at_++];
            if (c == '\\') {
                if (at_ >= s_.size()) break;
                const char e = s_[at_++];
                switch (e) {
                case 'n': bytes += '\n'; break;
                case 'r': bytes += '\r'; break;
                case 't': bytes += '\t'; break;
                case 'b': bytes += '\b'; break;
                case 'f': bytes += '\f'; break;
                default:
                    if (e >= '0' && e <= '7') {
                        int value = e - '0';
                        for (int digits = 1; digits < 3 && at_ < s_.size() && s_[at_] >= '0' && s_[at_] <= '7'; digits++) {
                            value = value * 8 + (s_[at_++] - '0');
                        }
                        bytes += static_cast<char>(value & 0xFF);
                    } else if (e != '\n' && e != '\r') {
                        bytes += e;
                    }
                }
            } else if (c == '(') {
                depth++;
                bytes += c;
            } else if (c == ')') {
                if (--depth == 0) break;
                bytes += c;
            } else {
                const size_t start = at_ - 1;
                while (at_ < s_.size() && s_[at_] != '\\' && s_[at_] != '(' && s_[at_] != ')') at_++;
                bytes.append(s_, start, at_ - start);
            }
        }
    }

    std::string_view s_;
    size_t at_ = 0;
};

uint8_t Unit255(double value) {
    return static_cast<uint8_t>(ExactMath::LlRound(std::max(0.0, std::min(1.0, value)) * 255.0));
}

uint32_t Rgb(double r, double g, double b) {
    return static_cast<uint32_t>(Unit255(r)) << 16 | static_cast<uint32_t>(Unit255(g)) << 8 | Unit255(b);
}

R::Paint Solid(uint32_t rgb, uint8_t alpha) {
    return R::Paint::Solid(R::Premultiply(static_cast<uint8_t>(rgb >> 16), static_cast<uint8_t>(rgb >> 8 & 0xFF),
                                          static_cast<uint8_t>(rgb & 0xFF), alpha));
}

// The axial shadings of a form by name: their dictionaries' text.
std::unordered_map<std::string_view, std::string_view> ReadShadings(std::string_view list) {
    std::unordered_map<std::string_view, std::string_view> shadings;
    for (size_t at = 0; at < list.size();) {
        const size_t end = std::min(list.find('\n', at), list.size());
        const std::string_view line = list.substr(at, end - at);
        const size_t space = line.find(' ');
        if (line.size() > 1 && line[0] == '/' && space != std::string_view::npos) {
            shadings.emplace(line.substr(1, space - 1), line.substr(space + 1));
        }
        at = end + 1;
    }
    return shadings;
}

// An axial shading of type 2 or 3 functions (what ConvertSvg writes: each piece's C0 and C1,
// the bounds between them) as the canvas's gradient; nullptr for anything else.
std::shared_ptr<R::LinearGradient> ReadGradient(std::string_view dict) {
    Lexer lex(dict);
    std::vector<double> coords, bounds;
    std::vector<std::vector<double>> starts, ends;
    std::vector<bool> extend;
    bool axial = false;
    std::string_view key;
    for (Lexer::Kind kind; (kind = lex.Next()) != Lexer::Kind::End;) {
        if (kind == Lexer::Kind::Name) {
            key = lex.token;
        } else if (kind == Lexer::Kind::Number && key == "ShadingType") {
            axial = lex.number == 2;
        } else if (kind == Lexer::Kind::Open) {
            std::vector<double> numbers;
            std::vector<bool> flags;
            for (size_t count = 0; (kind = lex.Next()) != Lexer::Kind::Close && kind != Lexer::Kind::End && count < 4096; count++) {
                if (kind == Lexer::Kind::Number) numbers.push_back(lex.number);
                else if (kind == Lexer::Kind::Word) flags.push_back(lex.token == "true");
            }
            if (key == "Coords") coords = numbers;
            else if (key == "Bounds") bounds = numbers;
            else if (key == "C0") starts.push_back(numbers);
            else if (key == "C1") ends.push_back(numbers);
            else if (key == "Extend") extend = flags;
            key = std::string_view();
        }
    }
    if (!axial || coords.size() != 4 || starts.empty() || starts.size() != ends.size() || bounds.size() + 1 != starts.size()) {
        return nullptr;
    }
    auto gradient = std::make_shared<R::LinearGradient>();
    gradient->p0 = { static_cast<float>(coords[0]), static_cast<float>(coords[1]) };
    gradient->p1 = { static_cast<float>(coords[2]), static_cast<float>(coords[3]) };
    gradient->extendStart = extend.size() < 1 || extend[0];
    gradient->extendEnd = extend.size() < 2 || extend[1];
    const auto stop = [](double offset, const std::vector<double>& rgb) {
        R::GradientStop s;
        s.offset = static_cast<float>(offset);
        if (rgb.size() >= 3) {
            s.r = Unit255(rgb[0]);
            s.g = Unit255(rgb[1]);
            s.b = Unit255(rgb[2]);
        }
        return s;
    };
    for (size_t piece = 0; piece < starts.size(); piece++) {
        gradient->stops.push_back(stop(piece == 0 ? 0.0 : bounds[piece - 1], starts[piece]));
        gradient->stops.push_back(stop(piece + 1 == starts.size() ? 1.0 : bounds[piece], ends[piece]));
    }
    return gradient;
}

// A path that is one rectangle, upright on the canvas and its edges on whole pixels (within a
// thousandth): `rect` gets those. Clips to it need no mask.
bool WholePixels(const R::Path& path, const R::Matrix& m, R::RectI& rect) {
    static constexpr R::Verb kRectangle[] = { R::Verb::MoveTo, R::Verb::LineTo, R::Verb::LineTo, R::Verb::LineTo, R::Verb::Close };
    if (m.b != 0 || m.c != 0 || path.Verbs().size() != 5 ||
        !std::equal(path.Verbs().begin(), path.Verbs().end(), kRectangle)) {
        return false;
    }
    int at[4][2];
    for (int k = 0; k < 4; k++) {
        double p[2];
        m.Apply(path.Points()[static_cast<size_t>(k)].x, path.Points()[static_cast<size_t>(k)].y, p[0], p[1]);
        for (int axis = 0; axis < 2; axis++) {
            if (!(p[axis] > -1e6 && p[axis] < 1e6)) return false;
            const double whole = ExactMath::Floor(p[axis] + 0.5);
            if (p[axis] - whole > 1e-3 || whole - p[axis] > 1e-3) return false;
            at[k][axis] = static_cast<int>(whole);
        }
    }
    // Opposite corners, and the other two between them: a rectangle, not an hourglass.
    if (!((at[1][0] == at[0][0] && at[1][1] == at[2][1] && at[3][0] == at[2][0] && at[3][1] == at[0][1]) ||
          (at[1][1] == at[0][1] && at[1][0] == at[2][0] && at[3][1] == at[2][1] && at[3][0] == at[0][0]))) {
        return false;
    }
    rect = { std::min(at[0][0], at[2][0]), std::min(at[0][1], at[2][1]), std::max(at[0][0], at[2][0]), std::max(at[0][1], at[2][1]) };
    return true;
}

// An operator's letters as a number, the first the highest: what Operator switches on.
constexpr uint32_t Code(const char* name) {
    uint32_t code = 0;
    for (; *name != '\0'; name++) code = code << 8 | static_cast<uint8_t>(*name);
    return code;
}

} // namespace

R::Paint ContentState::FillPaint() const {
    return Solid(fill, fillAlpha);
}

R::Paint ContentState::StrokePaint() const {
    return Solid(stroke, strokeAlpha);
}

// The opacities of a form's graphics states (/ca, /CA) by name.
std::unordered_map<std::string_view, ContentPainter::Opacity> ContentPainter::ReadGraphicsStates(std::string_view list) {
    std::unordered_map<std::string_view, Opacity> states;
    Lexer lex(list);
    std::string_view current, key;
    int depth = 0;
    for (Lexer::Kind kind; (kind = lex.Next()) != Lexer::Kind::End;) {
        if (kind == Lexer::Kind::DictOpen) {
            depth++;
        } else if (kind == Lexer::Kind::DictClose) {
            depth--;
        } else if (kind == Lexer::Kind::Name) {
            if (depth == 0) current = lex.token;
            else key = lex.token;
        } else if (kind == Lexer::Kind::Number && depth == 1) {
            if (key == "ca") states[current].fill = lex.number;
            else if (key == "CA") states[current].stroke = lex.number;
        }
    }
    return states;
}

ContentPainter::ContentPainter(ContentHost& host, R::Canvas& canvas, R::WorkBudget& budget, const R::Matrix& base,
                               std::string_view extGStates, std::string_view shadings)
    : host_(host), canvas_(canvas), budget_(budget), graphicsStates_(ReadGraphicsStates(extGStates)),
      shadings_(ReadShadings(shadings)) {
    states_.reserve(8);
    states_.emplace_back();
    states_.back().ctm = base;
}

ContentPainter::~ContentPainter() {
    for (const ContentState& state : states_) {
        for (size_t k = 0; k < state.clips; k++) canvas_.PopClip();
    }
}

bool ContentPainter::Run(std::string_view content, uint32_t maxOperators) {
    Lexer lex(content);
    uint32_t operators = 0;
    for (Lexer::Kind kind; (kind = lex.Next()) != Lexer::Kind::End;) {
        switch (kind) {
        case Lexer::Kind::Number:
            if (count_ == kOperands) {
                std::memmove(operands_, operands_ + 1, sizeof(double) * (kOperands - 1));
                count_--;
            }
            operands_[count_++] = lex.number;
            break;
        case Lexer::Kind::Name: name_ = lex.token; break;
        case Lexer::Kind::String: break;   // the lexer has its bytes until the next
        case Lexer::Kind::Open:
            dash_.clear();
            for (size_t count = 0; (kind = lex.Next()) != Lexer::Kind::Close && kind != Lexer::Kind::End && count < 4096; count++) {
                if (kind == Lexer::Kind::Number && dash_.size() < kMaxDash) dash_.push_back(static_cast<float>(lex.number));
            }
            break;
        case Lexer::Kind::Word:
            if (lex.token == "Tj") host_.ShowText(*this, lex.bytes);
            else Operator(lex.token);
            count_ = 0;
            if (++operators >= maxOperators || stopped_ || budget_.Stopped() || ((operators & 63) == 0 && !budget_.Poll()))
                return false;
            break;
        default: break;
        }
    }
    return !stopped_ && !budget_.Stopped();
}

void ContentPainter::Operator(std::string_view name) {
    if (name.size() > 3) return;
    uint32_t code = 0;
    for (const char c : name) code = code << 8 | static_cast<uint8_t>(c);
    ContentState& s = states_.back();
    switch (code) {
    case Code("q"):
        if (states_.size() < kMaxStates) {
            states_.push_back(ContentState(s));
            states_.back().clips = 0;
        } else {
            skipped_++;
        }
        break;
    case Code("Q"):
        if (skipped_ > 0) {
            skipped_--;
        } else if (states_.size() > 1) {
            for (size_t k = 0; k < s.clips; k++) canvas_.PopClip();
            states_.pop_back();
        }
        break;
    case Code("cm"):
        if (Has(6)) s.ctm = R::Matrix{ Operand(0), Operand(1), Operand(2), Operand(3), Operand(4), Operand(5) }.Multiply(s.ctm);
        break;
    case Code("m"):
        if (Has(2)) path_.MoveTo(OperandF(0), OperandF(1));
        break;
    case Code("l"):
        if (Has(2) && !path_.Empty()) path_.LineTo(OperandF(0), OperandF(1));
        break;
    case Code("c"):
        if (Has(6) && !path_.Empty()) path_.CubicTo(OperandF(0), OperandF(1), OperandF(2), OperandF(3), OperandF(4), OperandF(5));
        break;
    case Code("h"):
        if (!path_.Empty()) path_.Close();
        break;
    case Code("re"):
        if (Has(4)) path_.AddRect(OperandF(0), OperandF(1), OperandF(2), OperandF(3));
        break;
    case Code("W"):
    case Code("W*"):
        clip_ = true;
        clipRule_ = code == Code("W") ? R::FillRule::NonZero : R::FillRule::EvenOdd;
        break;
    case Code("f"):
    case Code("F"): Paint(true, false, R::FillRule::NonZero); break;
    case Code("f*"): Paint(true, false, R::FillRule::EvenOdd); break;
    case Code("S"): Paint(false, true, R::FillRule::NonZero); break;
    case Code("B"): Paint(true, true, R::FillRule::NonZero); break;
    case Code("B*"): Paint(true, true, R::FillRule::EvenOdd); break;
    case Code("n"): Paint(false, false, R::FillRule::NonZero); break;
    case Code("rg"):
        if (Has(3)) s.fill = Rgb(Operand(0), Operand(1), Operand(2));
        break;
    case Code("RG"):
        if (Has(3)) s.stroke = Rgb(Operand(0), Operand(1), Operand(2));
        break;
    case Code("g"):
        if (Has(1)) s.fill = Rgb(Operand(0), Operand(0), Operand(0));
        break;
    case Code("G"):
        if (Has(1)) s.stroke = Rgb(Operand(0), Operand(0), Operand(0));
        break;
    case Code("w"):
        if (Has(1)) s.style.width = static_cast<float>(std::max(0.0, Operand(0)));
        break;
    case Code("J"):
        if (Has(1)) s.style.cap = Operand(0) == 1 ? R::LineCap::Round : Operand(0) == 2 ? R::LineCap::Square : R::LineCap::Butt;
        break;
    case Code("j"):
        if (Has(1)) s.style.join = Operand(0) == 1 ? R::LineJoin::Round : Operand(0) == 2 ? R::LineJoin::Bevel : R::LineJoin::Miter;
        break;
    case Code("M"):
        if (Has(1)) s.style.miterLimit = static_cast<float>(std::max(1.0, Operand(0)));
        break;
    case Code("d"):
        s.style.dash = dash_;
        s.style.dashPhase = Has(1) ? OperandF(0) : 0.0f;
        break;
    case Code("gs"): {
        const auto found = graphicsStates_.find(name_);
        if (found != graphicsStates_.end()) {
            s.fillAlpha = Unit255(found->second.fill);
            s.strokeAlpha = Unit255(found->second.stroke);
        }
        break;
    }
    case Code("sh"): Shade(); break;
    case Code("Do"): host_.Draw(*this, name_); break;
    case Code("BT"): textMatrix = lineMatrix_ = R::Matrix(); break;
    case Code("Tf"):
        s.font = host_.Font(name_);
        if (Has(1)) s.fontSize = Operand(0);
        break;
    case Code("Tm"):
        if (Has(6)) textMatrix = lineMatrix_ = R::Matrix{ Operand(0), Operand(1), Operand(2), Operand(3), Operand(4), Operand(5) };
        break;
    case Code("Td"):
        if (Has(2)) textMatrix = lineMatrix_ = R::Matrix::Translate(Operand(0), Operand(1)).Multiply(lineMatrix_);
        break;
    case Code("Tc"):
        if (Has(1)) s.spacing = Operand(0);
        break;
    case Code("Tr"):
        if (Has(1)) s.render = static_cast<int>(Operand(0));
        break;
    default: break;
    }
}

// The pixel edge nearest to `at`, or the one that an edge as good as there went to.
int ContentPainter::Snap(size_t axis, double at) {
    const ContentState& s = State();
    const double near = std::min(0.25, 0.025 * std::max(s.ctm.a, -s.ctm.a));   // points
    size_t& count = edgeCount_[axis];
    for (size_t k = 0; k < std::min(count, kEdges); k++) {
        const Edge& edge = edges_[axis][(count - 1 - k) % kEdges];
        if (edge.at - at <= near && at - edge.at <= near) return edge.pixel;
    }
    const int pixel = static_cast<int>(ExactMath::Floor(at + 0.5));
    edges_[axis][count++ % kEdges] = { at, pixel };
    return pixel;
}

// The pixels of a box between two places on an axis. A thin one is as thick wherever it stands.
void ContentPainter::SnapSpan(size_t axis, double from, double to, int& first, int& end) {
    if (from > to) std::swap(from, to);
    if (to - from >= 4.0) {
        first = Snap(axis, from);
        end = Snap(axis, to);
        return;
    }
    const int thick = std::max(1, static_cast<int>(ExactMath::Floor(to - from + 0.5)));
    first = Snap(axis, (from + to - thick) * 0.5);
    end = first + thick;
}

// Fills the path, or draws its lines, where it is upright boxes or one straight rule; false when it is not.
bool ContentPainter::PaintSnapped(bool fill, bool stroke) {
    const ContentState& s = State();
    const R::PathView<R::Verb> verbs = path_.Verbs();
    const R::PathView<R::PointF> points = path_.Points();
    if (fill == stroke || s.ctm.b != 0.0 || s.ctm.c != 0.0 || (stroke && !s.style.dash.empty())) return false;
    const auto place = [&](size_t index) {
        double x = 0, y = 0;
        s.ctm.Apply(points[index].x, points[index].y, x, y);
        return R::Pt{ x, y };
    };
    const auto near = [](R::Pt p) { return p.x > -1e6 && p.x < 1e6 && p.y > -1e6 && p.y < 1e6; };
    const double across = s.style.width * std::max(s.ctm.a, -s.ctm.a) * 0.5, down = s.style.width * std::max(s.ctm.d, -s.ctm.d) * 0.5;
    if (stroke && !(across < 1e5 && down < 1e5)) return false;
    if (stroke && verbs.size() == 2 && verbs[0] == R::Verb::MoveTo && verbs[1] == R::Verb::LineTo) {
        const R::Pt a = place(0), b = place(1);
        const bool level = a.y == b.y;
        if (!near(a) || !near(b) || level == (a.x == b.x) || s.style.cap != R::LineCap::Butt) return false;
        R::RectI rule;
        SnapSpan(0, a.x - (level ? 0 : across), b.x + (level ? 0 : across), rule.x0, rule.x1);
        SnapSpan(1, a.y - (level ? down : 0), b.y + (level ? down : 0), rule.y0, rule.y1);
        canvas_.FillRect(rule, s.StrokePaint().color);
        return true;
    }
    static constexpr R::Verb kBox[] = { R::Verb::MoveTo, R::Verb::LineTo, R::Verb::LineTo, R::Verb::LineTo, R::Verb::Close };
    const size_t boxes = verbs.size() / 5;
    if (boxes == 0 || verbs.size() % 5 != 0 || (stroke && s.style.join != R::LineJoin::Miter)) return false;
    // Boxes of one path may overlap, which a colour that is not opaque would show.
    if (boxes > 1 && (fill ? s.fillAlpha : s.strokeAlpha) != 255) return false;
    for (size_t box = 0; box < boxes; box++) {
        if (!std::equal(std::begin(kBox), std::end(kBox), verbs.begin() + 5 * box)) return false;
        const R::Pt a = place(4 * box), b = place(4 * box + 1), c = place(4 * box + 2), d = place(4 * box + 3);
        if (!near(a) || !near(c) || a.y != b.y || b.x != c.x || c.y != d.y || d.x != a.x) return false;
        if (stroke && (a.x == c.x || a.y == c.y)) return false;
        // Boxes wound against each other leave holes.
        if (box > 0 && ((c.x > a.x) == (c.y > a.y)) != ((place(2).x > place(0).x) == (place(2).y > place(0).y))) return false;
    }
    for (size_t box = 0; box < boxes; box++) {
        const R::Pt a = place(4 * box), c = place(4 * box + 2);
        if (fill) {
            if (a.x == c.x || a.y == c.y) continue;   // no area: a fill shows nothing of it
            R::RectI rect;
            SnapSpan(0, a.x, c.x, rect.x0, rect.x1);
            SnapSpan(1, a.y, c.y, rect.y0, rect.y1);
            canvas_.FillRect(rect, s.FillPaint().color);
            continue;
        }
        const uint32_t color = s.StrokePaint().color;
        R::RectI first, last;   // the lines at the left and top, and at the right and bottom
        const double x0 = std::min(a.x, c.x), x1 = std::max(a.x, c.x), y0 = std::min(a.y, c.y), y1 = std::max(a.y, c.y);
        SnapSpan(0, x0 - across, x0 + across, first.x0, first.x1);
        SnapSpan(1, y0 - down, y0 + down, first.y0, first.y1);
        SnapSpan(0, x1 - across, x1 + across, last.x0, last.x1);
        SnapSpan(1, y1 - down, y1 + down, last.y0, last.y1);
        if (first.x1 >= last.x0 || first.y1 >= last.y0) {   // nothing inside
            canvas_.FillRect({ first.x0, first.y0, last.x1, last.y1 }, color);
            continue;
        }
        canvas_.FillRect({ first.x0, first.y0, last.x1, first.y1 }, color);
        canvas_.FillRect({ first.x0, first.y1, first.x1, last.y0 }, color);
        canvas_.FillRect({ last.x0, first.y1, last.x1, last.y0 }, color);
        canvas_.FillRect({ first.x0, last.y0, last.x1, last.y1 }, color);
    }
    return true;
}

void ContentPainter::Paint(bool fill, bool stroke, R::FillRule rule) {
    const ContentState& s = State();
    if (snaps_ && !clip_ && !path_.Curved() && PaintSnapped(fill, stroke)) {
        path_.Clear();
        return;
    }
    if (fill) canvas_.FillPath(path_, s.ctm, rule, s.FillPaint());
    if (stroke) canvas_.StrokePath(path_, s.ctm, s.style, s.StrokePaint());
    if (clip_) Clip();
    path_.Clear();
}

void ContentPainter::Clip() {
    ContentState& s = states_.back();
    R::RectI rect;
    if (WholePixels(path_, s.ctm, rect)) canvas_.PushClipRect(rect);
    else canvas_.PushClipPath(path_, s.ctm, clipRule_);
    s.clips++;
    clip_ = false;
}

// sh: the shading over the whole clip, under the graphics state's fill opacity. A shading is
// read once for each opacity it is painted with: a form may paint one a million times.
RAYOMD_COLD void ContentPainter::Shade() {
    const ContentState& s = State();
    std::string key(name_);
    key += static_cast<char>(s.fillAlpha);
    auto cached = gradients_.find(key);
    if (cached == gradients_.end()) {
        const auto found = shadings_.find(name_);
        std::shared_ptr<R::LinearGradient> read = found == shadings_.end() ? nullptr : ReadGradient(found->second);
        if (read != nullptr) read->alpha = s.fillAlpha;
        cached = gradients_.emplace(std::move(key), std::move(read)).first;
    }
    R::Matrix inverse;
    if (cached->second == nullptr || !s.ctm.Invert(inverse)) return;
    const R::RectI clip = canvas_.ClipBounds();
    if (clip.Empty()) return;
    R::Path area;
    const R::PointF corners[4] = { inverse.Apply(R::PointF{ static_cast<float>(clip.x0), static_cast<float>(clip.y0) }),
                                   inverse.Apply(R::PointF{ static_cast<float>(clip.x1), static_cast<float>(clip.y0) }),
                                   inverse.Apply(R::PointF{ static_cast<float>(clip.x1), static_cast<float>(clip.y1) }),
                                   inverse.Apply(R::PointF{ static_cast<float>(clip.x0), static_cast<float>(clip.y1) }) };
    area.MoveTo(corners[0].x, corners[0].y);
    for (int k = 1; k < 4; k++) area.LineTo(corners[k].x, corners[k].y);
    area.Close();
    canvas_.FillPath(area, s.ctm, R::FillRule::NonZero, R::Paint::Gradient(cached->second));
}

size_t ImageNumber(std::string_view name) {
    if (name.size() < 3 || name.compare(0, 2, "Im") != 0) return 0;
    size_t number = 0;
    for (const char c : name.substr(2)) {
        if (c < '0' || c > '9' || number > 0xFFFFFF) return 0;
        number = number * 10 + static_cast<size_t>(c - '0');
    }
    return number;
}

} // namespace TinyPdf::Internal
