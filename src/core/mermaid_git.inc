// SPDX-License-Identifier: Apache-2.0

// Git graphs (docs/development/native_mermaid.md, "Git graphs"): commits in source order along a
// lane per branch, the links between them, ids and tags beside them. Included by mermaid.cpp
// inside its anonymous namespace, after mermaid_mindmap.inc (CubicTo, kKappa).

constexpr size_t kMaxGitCommits = 2000;    // commits, merges and cherry-picks
constexpr size_t kMaxGitBranches = 64;
constexpr double kCommitRadius = 10.0;
constexpr double kCommitStep = 50.0;       // between two commits along the lanes, at least
constexpr double kGitLaneStep = 50.0;      // between two lanes, at least
constexpr double kGitTurn = 14.0;          // the radius of a link's turn
constexpr double kGitLinkWidth = 4.0;
constexpr double kGitLabelGap = 4.0;       // between a commit and its id or tags, and between tags
constexpr double kGitLabelColumnGap = 20.0;   // between the branch names and the first commit
constexpr size_t kGitTracks = 8;           // channels side by side between two lanes, at most
constexpr double kGitTrackGap = 8.0;       // between two of them

enum GitSymbol : uint8_t { kGitNormal, kGitReverse, kGitHighlight, kGitMerge, kGitCherry };
enum GitDir : uint8_t { kGitLR, kGitTB, kGitBT };
// How a link between two lanes runs: along its parent's lane, then across into the commit;
// across first, then along the commit's lane; or across, along the channel beside the commit's
// lane, and across again.
enum GitRoute : uint8_t { kGitAlongFirst, kGitAcrossFirst, kGitChannel };

struct GitBranch {
    std::string_view name;
    int head = -1;            // its last commit, or the one it was made at
    long long order = 0;
    size_t lane = 0;          // its place among the lanes
};

struct GitCommit {
    int branch = 0;
    int parent = -1;          // the commit it follows
    int other = -1;           // the commit it merges or picks
    GitSymbol symbol = kGitNormal;
    bool merge = false;       // made by merge: `other` was merged
    std::string_view id;      // as given; empty when the source gives none
    size_t firstTag = 0, tagCount = 0;
    int nextOnLane = -1, previousOnLane = -1;   // the commits of its branch after and before it
    GitRoute route = kGitAlongFirst;   // the other link's
    int track = 0;            // its channel's place among those between the two lanes
    uint8_t uses = 0;         // the sides links leave or enter it by: 1 before its lane, 2 after
    uint8_t idSide = 1, tagSide = 0;   // 0 before, 1 after
    double sideAlong[2] = { 0.0, 0.0 }, sideAcross[2] = { 0.0, 0.0 };   // the labels on each side
    double along = 0.0;       // its place along the lanes
};

struct GitGraph {
    GitDir dir = kGitLR;
    std::vector<GitBranch> branches;
    std::vector<GitCommit> commits;
    std::vector<std::string> tagText;
    std::unordered_map<std::string_view, int> ids;
    int current = 0;
};

class GitReader {
public:
    explicit GitReader(GitGraph& graph) : g_(graph) {}

    bool Read(Cursor cursor) {
        GitBranch trunk;
        trunk.name = "main";
        g_.branches.push_back(trunk);
        while (!cursor.Done()) {
            const std::string_view line = Trim(cursor.Line());
            if (line.empty() || line.substr(0, 2) == "%%") continue;
            if (line.substr(0, 8) == "accTitle" || line.substr(0, 8) == "accDescr") {
                const std::string_view rest = Trim(line.substr(8));
                if (rest.empty() || (rest[0] != ':' && rest[0] != '{')) return false;
                if (rest[0] == '{' && rest.find('}') == std::string_view::npos) {
                    for (;;) {
                        if (cursor.Done()) return false;
                        if (cursor.Line().find('}') != std::string_view::npos) break;
                    }
                }
                continue;
            }
            Cursor c{ line.data(), line.data() + line.size() };
            if (!Statement(c)) return false;
            c.SkipBlanks();
            if (!c.Done() && !c.StartsWith("%%")) return false;
        }
        return !g_.commits.empty();
    }

private:
    struct Options {
        std::string_view id, parent;
        int type = -1;
        bool hasParent = false, tagged = false;
    };

    bool Statement(Cursor& c) {
        if (TakeKeyword(c, "commit", false)) {
            Options o;
            return Read(c, o, false) && Add(o.id, o.type < 0 ? kGitNormal : static_cast<GitSymbol>(o.type), -1, false);
        }
        std::string_view name;
        if (TakeKeyword(c, "branch", false)) {
            if (!Name(c, name) || Find(name) >= 0 || g_.branches.size() >= kMaxGitBranches) return false;
            GitBranch branch;
            branch.name = name;
            branch.head = g_.branches[static_cast<size_t>(g_.current)].head;
            c.SkipBlanks();
            if (c.StartsWith("order:")) {
                c.at += 6;
                c.SkipBlanks();
                const std::string_view digits = c.Word();
                if (digits.empty() || digits.size() > 9 || (digits[0] == '0' && digits.size() > 1)) return false;
                for (char ch : digits) {
                    if (!IsDigit(ch)) return false;
                    branch.order = branch.order * 10 + (ch - '0');
                }
                c.at += digits.size();
            }
            g_.current = static_cast<int>(g_.branches.size());
            g_.branches.push_back(branch);
            return true;
        }
        if (TakeKeyword(c, "checkout", false) || TakeKeyword(c, "switch", false)) {
            if (!Name(c, name)) return false;
            g_.current = Find(name);
            return g_.current >= 0;
        }
        if (TakeKeyword(c, "merge", false)) {
            Options o;
            if (!Name(c, name) || !Read(c, o, false)) return false;
            const int other = Find(name);
            if (other < 0 || other == g_.current) return false;
            const int head = g_.branches[static_cast<size_t>(g_.current)].head;
            const int otherHead = g_.branches[static_cast<size_t>(other)].head;
            // As Mermaid: no commits on either side, one head for both, or a head on the other
            // branch; and a head on this branch's own lane, which this one already holds.
            if (head < 0 || otherHead < 0 || head == otherHead || g_.commits[static_cast<size_t>(head)].branch == other ||
                g_.commits[static_cast<size_t>(otherHead)].branch == g_.current) {
                return false;
            }
            return Add(o.id, o.type < 0 ? kGitMerge : static_cast<GitSymbol>(o.type), otherHead, true);
        }
        if (TakeKeyword(c, "cherry-pick", false)) {
            Options o;
            if (!Read(c, o, true) || o.id.empty()) return false;
            const auto found = g_.ids.find(o.id);
            if (found == g_.ids.end()) return false;
            const int source = found->second;
            const GitCommit& picked = g_.commits[static_cast<size_t>(source)];
            // The parent named must be one of the commit's; a merge commit needs one named.
            auto named = [&](int commit) { return commit >= 0 && g_.commits[static_cast<size_t>(commit)].id == o.parent; };
            if (o.hasParent && !(named(picked.parent) || named(picked.other))) return false;
            if ((picked.merge && !o.hasParent) || picked.branch == g_.current || g_.branches[static_cast<size_t>(g_.current)].head < 0) return false;
            if (!o.tagged) {   // Mermaid's own tag; empty given tags make none
                std::string_view prefix = "cherry-pick:";   // an lvalue: tagText's one emplace_back<string_view&>
                std::string& text = g_.tagText.emplace_back(prefix);
                text += o.id;
                if (picked.merge) {
                    text += "|parent:";
                    text += o.parent;
                }
                tags_ = 1;
            }
            return Add({}, kGitCherry, source, false);
        }
        return false;
    }

    // A quoted string, '"' or '\'', on one line; no escapes.
    static bool String(Cursor& c, std::string_view& text) {
        const char quote = c.Peek();
        if (quote != '"' && quote != '\'') return false;
        const char* start = c.at + 1;
        const char* end = start;
        while (end < c.end && *end != quote) {
            if (*end == '\\') return false;
            end++;
        }
        if (end >= c.end) return false;
        text = std::string_view(start, static_cast<size_t>(end - start));
        c.at = end + 1;
        return true;
    }

    // A branch's name: quoted, or letters, digits and '_', with '-', '.' and '/' inside.
    static bool Name(Cursor& c, std::string_view& name) {
        if (c.Peek() == '"' || c.Peek() == '\'') return String(c, name) && !name.empty();
        const char* start = c.at;
        auto word = [](char ch) { return IsAlpha(ch) || IsDigit(ch) || ch == '_'; };
        if (c.Done() || !word(*c.at)) return false;
        while (!c.Done() && (word(*c.at) || *c.at == '-' || *c.at == '.' || *c.at == '/')) c.at++;
        name = std::string_view(start, static_cast<size_t>(c.at - start));
        return name.back() != '.' && name.back() != '/';
    }

    int Find(std::string_view name) const {
        for (size_t k = 0; k < g_.branches.size(); k++) {
            if (g_.branches[k].name == name) return static_cast<int>(k);
        }
        return -1;
    }

    // "id:", "tag:" (any number), "type:" or "parent:" options, in any order, the tags collected.
    bool Read(Cursor& c, Options& o, bool pick) {
        tags_ = 0;
        for (;;) {
            c.SkipBlanks();
            if (c.Done() || c.StartsWith("%%")) return true;
            std::string_view text;
            if (c.StartsWith("id:")) {
                c.at += 3;
                c.SkipBlanks();
                if (!String(c, o.id)) return false;
            } else if (c.StartsWith("tag:")) {
                c.at += 4;
                c.SkipBlanks();
                if (!String(c, text)) return false;
                o.tagged = true;
                if (!text.empty()) {
                    g_.tagText.emplace_back(text);
                    tags_++;
                }
            } else if (pick && c.StartsWith("parent:")) {
                c.at += 7;
                c.SkipBlanks();
                if (!String(c, o.parent)) return false;
                o.hasParent = !o.parent.empty();   // as Mermaid, an empty one names none
            } else if (!pick && c.StartsWith("type:")) {
                c.at += 5;
                c.SkipBlanks();
                const std::string_view word = c.Word();
                if (word == "NORMAL") o.type = kGitNormal;
                else if (word == "REVERSE") o.type = kGitReverse;
                else if (word == "HIGHLIGHT") o.type = kGitHighlight;
                else return false;
                c.at += word.size();
            } else {
                return false;
            }
        }
    }

    // A commit on the current branch after its head, with the tags read last.
    bool Add(std::string_view id, GitSymbol symbol, int other, bool merge) {
        int index = static_cast<int>(g_.commits.size());   // not const: the ids' emplace<string_view&, int&>, as the readers'
        if (g_.commits.size() >= kMaxGitCommits || (!id.empty() && !g_.ids.emplace(id, index).second)) return false;
        GitBranch& branch = g_.branches[static_cast<size_t>(g_.current)];
        GitCommit commit;
        commit.branch = g_.current;
        commit.parent = branch.head;
        commit.other = other;
        commit.symbol = symbol;
        commit.merge = merge;
        commit.id = id;
        commit.firstTag = g_.tagText.size() - tags_;
        commit.tagCount = tags_;
        branch.head = index;
        g_.commits.push_back(commit);
        return true;
    }

    GitGraph& g_;
    size_t tags_ = 0;   // the tags the last options gave
};

bool DrawGitGraph(Canvas& canvas, Cursor cursor, double& width, double& height) {
    GitGraph g;
    // The header: "gitGraph", "gitGraph:" or "gitGraph LR:" (TB, BT).
    cursor.SkipBlanks();
    const std::string_view word = cursor.Word();
    if (!word.empty()) {
        if (word == "TB") g.dir = kGitTB;
        else if (word == "BT") g.dir = kGitBT;
        else if (word != "LR") return false;
        cursor.at += word.size();
        cursor.SkipBlanks();
        if (cursor.Peek() != ':') return false;
    }
    if (cursor.Peek() == ':') cursor.at++;
    cursor.SkipBlanks();
    if (!cursor.AtStatementEnd(false) || !GitReader(g).Read(cursor)) return false;
    SvgHost& host = canvas.host;
    const Palette& pal = canvas.palette;
    const bool lr = g.dir == kGitLR;
    // Sizes along the lanes and across them.
    auto along = [&](double w, double h) { return lr ? w : h; };
    auto across = [&](double w, double h) { return lr ? h : w; };
    const double r = kCommitRadius;

    // Lanes: main first, then by order, branches of one order as they were made: a branch's lane
    // is the number of branches before it so (at most 64 x 64 comparisons).
    const size_t lanes = g.branches.size();
    for (size_t a = 0; a < lanes; a++) {
        const long long order = g.branches[a].order;
        for (size_t b = 0; b < lanes; b++) {
            if (g.branches[b].order < order || (g.branches[b].order == order && b < a)) g.branches[a].lane++;
        }
    }

    // Labels: branch names in boxes, ids under a background, tags in tag shapes.
    std::vector<double> before(lanes, r), after(lanes, r), cross(lanes, 0.0), names(lanes, 0.0);
    std::vector<Label> branchLabels(lanes);   // by lane
    double nameEnd = 0.0;
    for (const GitBranch& branch : g.branches) {
        Label& label = branchLabels[branch.lane];
        if (!SetLabel(branch.name, kFontSize, host, label)) return false;
        const double w = label.width + 18.0, h = std::max(label.height, LineHeight(kFontSize)) + 4.0;
        names[branch.lane] = across(w, h);
        nameEnd = std::max(nameEnd, along(w, h));
    }
    std::vector<Label> tags(g.tagText.size());
    for (size_t k = 0; k < g.tagText.size(); k++) {
        if (!SetLabel(g.tagText[k], kEdgeFontSize, host, tags[k])) return false;
    }
    auto laneOf = [&](int commit) { return g.branches[static_cast<size_t>(g.commits[static_cast<size_t>(commit)].branch)].lane; };
    // Routes: a parent on another lane is left across, then the commit's lane followed (the
    // commit is the first on it); a merged or picked commit's lane is followed where it is clear
    // up to the commit, else the commit's lane where that is clear, else the channel beside it.
    // Channels between two lanes take tracks side by side where they run along together. Then
    // the sides each link leaves and enters a commit by.
    std::vector<int> lastOnLane(lanes, -1);
    std::vector<std::vector<int>> tracks(lanes);   // per gap after a lane, the last commit each track ran to
    for (size_t index = 0; index < g.commits.size(); index++) {
        GitCommit& c = g.commits[index];
        const size_t lane = laneOf(static_cast<int>(index));
        c.previousOnLane = lastOnLane[lane];
        if (lastOnLane[lane] >= 0) g.commits[static_cast<size_t>(lastOnLane[lane])].nextOnLane = static_cast<int>(index);
        lastOnLane[lane] = static_cast<int>(index);
        auto mark = [&](int commit, size_t toward) { g.commits[static_cast<size_t>(commit)].uses |= toward > laneOf(commit) ? 2 : 1; };
        if (c.parent >= 0 && laneOf(c.parent) != lane) mark(c.parent, lane);
        if (c.other >= 0) {
            c.route = g.commits[static_cast<size_t>(c.other)].nextOnLane < 0 ? kGitAlongFirst
                      : c.previousOnLane < c.other                          ? kGitAcrossFirst
                                                                            : kGitChannel;
            if (c.route != kGitAlongFirst) mark(c.other, lane);
            if (c.route != kGitAcrossFirst) mark(static_cast<int>(index), laneOf(c.other));
            if (c.route == kGitChannel) {
                std::vector<int>& ends = tracks[laneOf(c.other) < lane ? lane - 1 : lane];
                size_t track = 0;
                while (track < ends.size() && ends[track] >= c.other) track++;
                if (track == ends.size() && ends.size() < kGitTracks) ends.push_back(0);
                track = std::min(track, ends.size() - 1);
                ends[track] = static_cast<int>(index);
                c.track = static_cast<int>(track);
            }
        }
    }
    // Labels: an id after the lane (under it going across, right of it going down), tags before
    // it, either moved over where links use only its side; a side's labels stacked out from the
    // commit, the id first.
    std::vector<Label> idLabels(g.commits.size());
    for (size_t index = 0; index < g.commits.size(); index++) {
        GitCommit& c = g.commits[index];
        const size_t lane = g.branches[static_cast<size_t>(c.branch)].lane;
        Label& id = idLabels[index];
        if (!SetLabel(c.id, kEdgeFontSize, host, id)) return false;
        c.idSide = c.uses == 2 ? 0 : 1;
        c.tagSide = c.uses == 1 ? 1 : 0;
        auto add = [&](int side, double w, double h) {
            c.sideAlong[side] = std::max(c.sideAlong[side], along(w, h));
            c.sideAcross[side] += across(w, h) + (c.sideAcross[side] > 0.0 ? kGitLabelGap : 0.0);
        };
        if (!id.text.empty()) add(c.idSide, id.width + 4.0, id.height + 4.0);
        for (size_t k = 0; k < c.tagCount; k++) {
            const Label& tag = tags[c.firstTag + k];
            add(c.tagSide, tag.width + 8.0 + (tag.height + 4.0) / 2.0, tag.height + 4.0);
        }
        if (c.sideAcross[0] > 0.0) before[lane] = std::max(before[lane], r + kGitLabelGap + c.sideAcross[0]);
        if (c.sideAcross[1] > 0.0) after[lane] = std::max(after[lane], r + kGitLabelGap + c.sideAcross[1]);
    }
    // Across: each lane far enough from the one before for the labels after that one, its own
    // before it, the channels between them clear of both and of their turns, and the two branch
    // names.
    const double clearance = r + kGitTurn;
    for (size_t k = 0; k < lanes; k++) {
        if (k == 0) {
            cross[k] = std::max(before[0], names[0] / 2.0);
            continue;
        }
        double gap = std::max({ kGitLaneStep, after[k - 1] + before[k] + 8.0, (names[k - 1] + names[k]) / 2.0 + 8.0 });
        if (!tracks[k - 1].empty()) {
            gap = std::max(gap, std::max(after[k - 1] + kGitLabelGap, clearance) + std::max(before[k] + kGitLabelGap, clearance) +
                                    kGitTrackGap * static_cast<double>(tracks[k - 1].size() - 1));
        }
        cross[k] = cross[k - 1] + gap;
    }
    const double crossEnd = cross[lanes - 1] + std::max(after[lanes - 1], names[lanes - 1] / 2.0);
    // Along: commits in source order, a step apart, further where the labels on their lane's
    // side need it.
    const double start = nameEnd + kGitLabelColumnGap;
    std::vector<double> sideEnd(2 * lanes, start);
    double alongEnd = start, previous = start + r - kCommitStep;
    for (GitCommit& c : g.commits) {
        const size_t lane = g.branches[static_cast<size_t>(c.branch)].lane;
        double at = previous + kCommitStep;
        for (size_t side = 0; side < 2; side++) {
            if (c.sideAlong[side] > 0.0) at = std::max(at, sideEnd[2 * lane + side] + 6.0 + c.sideAlong[side] / 2.0);
        }
        for (size_t side = 0; side < 2; side++) {
            if (c.sideAlong[side] > 0.0) sideEnd[2 * lane + side] = at + c.sideAlong[side] / 2.0;
        }
        c.along = previous = at;
        alongEnd = std::max({ alongEnd, at + r, at + c.sideAlong[0] / 2.0, at + c.sideAlong[1] / 2.0 });
    }
    if (host.Cancelled()) return false;
    width = (lr ? alongEnd : crossEnd) + 2.0 * kMargin;
    height = (lr ? crossEnd : alongEnd) + 2.0 * kMargin;
    auto map = [&](double a, double c) -> Point {
        if (lr) return { kMargin + a, kMargin + c };
        return { kMargin + c, kMargin + (g.dir == kGitBT ? alongEnd - a : a) };
    };
    std::string& out = canvas.body;
    canvas.painted = true;

    // Lane guides from the names to the end, dashed.
    for (size_t k = 0; k < lanes; k++) {
        Line(out, map(nameEnd, cross[k]), map(alongEnd, cross[k]), Mix(SeriesColour(pal, k), pal.nodeFill, 0.5), 1.0, "4 4");
    }
    // Links, each from its parent's outline to its commit's: along a lane, or turning between
    // two lanes where nothing stands in the way.
    for (size_t index = 0; index < g.commits.size(); index++) {
        const GitCommit& c = g.commits[index];
        const size_t lane = laneOf(static_cast<int>(index));
        for (int link = 0; link < 2; link++) {
            const int from = link == 0 ? c.parent : c.other;
            if (from < 0) continue;
            const GitCommit& p = g.commits[static_cast<size_t>(from)];
            const size_t fromLane = laneOf(from);
            const double a0 = p.along, a1 = c.along, c0 = cross[fromLane], c1 = cross[lane];
            const double s = c1 > c0 ? 1.0 : -1.0, t = kGitTurn, k = 1.0 - kKappa;
            Point first, last;
            out += "<path d=\"M";
            if (fromLane == lane) {
                first = map(a0 + r, c0);
                last = map(a1 - r, c1);
                PointText(out, first);
                out += " L";
            } else if (link == 1 && c.route == kGitAlongFirst) {
                // Along the parent's lane, then across into the commit.
                first = map(a0 + r, c0);
                last = map(a1, c1 - s * r);
                PointText(out, first);
                out += " L";
                PointText(out, map(a1 - t, c0));
                CubicTo(out, map(a1 - t * k, c0), map(a1, c0 + s * t * k), map(a1, c0 + s * t));
                out += " L";
            } else {
                // Across from the parent, along its lane into the commit; when that lane has
                // commits between, along the channel next to it.
                const bool clear = link == 0 || c.route == kGitAcrossFirst;
                double channel = c1;
                if (!clear) {
                    const size_t gap = c1 > c0 ? lane - 1 : lane;
                    const double lo = cross[gap] + std::max(after[gap] + kGitLabelGap, clearance);
                    const double hi = cross[gap + 1] - std::max(before[gap + 1] + kGitLabelGap, clearance);
                    channel = (lo + hi) / 2.0 + kGitTrackGap * (c.track - static_cast<double>(tracks[gap].size() - 1) / 2.0);
                }
                first = map(a0, c0 + s * r);
                PointText(out, first);
                out += " L";
                PointText(out, map(a0, channel - s * t));
                CubicTo(out, map(a0, channel - s * t * k), map(a0 + t * k, channel), map(a0 + t, channel));
                out += " L";
                if (clear) {
                    last = map(a1 - r, c1);
                } else {
                    last = map(a1, c1 - s * r);
                    PointText(out, map(a1 - t, channel));
                    CubicTo(out, map(a1 - t * k, channel), map(a1, channel + s * t * k), map(a1, channel + s * t));
                    out += " L";
                }
            }
            PointText(out, last);
            out += '"';
            PaintAttr(out, "fill", 0, "none");
            PaintAttr(out, "stroke", SeriesColour(pal, link == 1 && c.merge ? fromLane : lane));
            NumAttr(out, "stroke-width", kGitLinkWidth);
            out += "/>\n";
            if (Geometry* geometry = canvas.geometry) {
                geometry->ends.push_back({ first.x, first.y, from });
                geometry->ends.push_back({ last.x, last.y, static_cast<int>(index) });
            }
        }
    }
    // Commits: circles in their branch's colour, merges ringed, reversed ones crossed,
    // highlighted ones square, cherry-picks with two cherries.
    for (size_t index = 0; index < g.commits.size(); index++) {
        const GitCommit& c = g.commits[index];
        const uint32_t colour = SeriesColour(pal, laneOf(static_cast<int>(index)));
        const Point at = map(c.along, cross[laneOf(static_cast<int>(index))]);
        if (c.symbol == kGitHighlight) {
            Rect(out, at.x - r, at.y - r, 2.0 * r, 2.0 * r);
            PaintAttr(out, "fill", Mix(colour, pal.text, 0.4));
            out += "/>\n";
            Rect(out, at.x - 6.0, at.y - 6.0, 12.0, 12.0);
        } else {
            out += "<circle";
            NumAttr(out, "cx", at.x);
            NumAttr(out, "cy", at.y);
            NumAttr(out, "r", r);
        }
        PaintAttr(out, "fill", colour);
        out += "/>\n";
        if (c.symbol == kGitMerge || c.symbol == kGitCherry) {
            for (int k = c.symbol == kGitMerge ? 0 : -1; k <= (c.symbol == kGitMerge ? 0 : 1); k += 2) {
                out += "<circle";
                NumAttr(out, "cx", at.x + 3.0 * k);
                NumAttr(out, "cy", at.y + (c.symbol == kGitMerge ? 0.0 : 2.0));
                NumAttr(out, "r", c.symbol == kGitMerge ? 6.0 : 2.75);
                PaintAttr(out, "fill", pal.nodeFill);
                out += "/>\n";
            }
        }
        if (c.symbol == kGitReverse || c.symbol == kGitCherry) {
            const bool crossed = c.symbol == kGitReverse;
            out += "<path d=\"M";
            PointText(out, { at.x - (crossed ? 5.0 : 3.0), at.y + (crossed ? -5.0 : 1.0) });
            out += " L";
            PointText(out, crossed ? Point{ at.x + 5.0, at.y + 5.0 } : Point{ at.x, at.y - 5.0 });
            out += crossed ? " M" : " L";
            PointText(out, { at.x + (crossed ? -5.0 : 3.0), at.y + (crossed ? 5.0 : 1.0) });
            if (crossed) {
                out += " L";
                PointText(out, { at.x + 5.0, at.y - 5.0 });
            }
            out += '"';
            PaintAttr(out, "fill", 0, "none");
            PaintAttr(out, "stroke", pal.nodeFill);
            NumAttr(out, "stroke-width", crossed ? 3.0 : 1.0);
            out += "/>\n";
        }
        if (Geometry* geometry = canvas.geometry) {
            geometry->nodes.push_back({ at.x - r, at.y - r, 2.0 * r, 2.0 * r, c.symbol == kGitHighlight ? Geometry::kRect : Geometry::kCircle });
        }
    }
    // Ids and tags on their sides, nearest first.
    for (size_t index = 0; index < g.commits.size(); index++) {
        const GitCommit& c = g.commits[index];
        const size_t lane = g.branches[static_cast<size_t>(c.branch)].lane;
        double offset[2] = { r + kGitLabelGap, r + kGitLabelGap };
        auto place = [&](int side, double w, double h) {
            const double extent = across(w, h);
            const double centre = cross[lane] + (side == 1 ? 1.0 : -1.0) * (offset[side] + extent / 2.0);
            offset[side] += extent + kGitLabelGap;
            return map(c.along, centre);
        };
        const Label& id = idLabels[index];
        if (!id.text.empty()) {
            const double w = id.width + 4.0, h = id.height + 4.0;
            const Point centre = place(c.idSide, w, h);
            Rect(out, centre.x - w / 2.0, centre.y - h / 2.0, w, h);
            PaintAttr(out, "fill", pal.nodeFill);
            out += "/>\n";
            CentredLabel(canvas, id, centre.x, centre.y, pal.muted);
            if (canvas.geometry) canvas.geometry->clusters.push_back({ centre.x - w / 2.0, centre.y - h / 2.0, w, h, -1 });
        }
        for (size_t k = 0; k < c.tagCount; k++) {
            const Label& tag = tags[c.firstTag + k];
            const double h = tag.height + 4.0, w = tag.width + 8.0 + h / 2.0;
            const Point centre = place(c.tagSide, w, h);
            const double x0 = centre.x - w / 2.0, y0 = centre.y - h / 2.0;
            out += "<polygon points=\"";
            PointText(out, { x0, centre.y });
            out += ' ';
            PointText(out, { x0 + h / 2.0, y0 });
            out += ' ';
            PointText(out, { x0 + w, y0 });
            out += ' ';
            PointText(out, { x0 + w, y0 + h });
            out += ' ';
            PointText(out, { x0 + h / 2.0, y0 + h });
            out += '"';
            PaintAttr(out, "fill", pal.nodeFill);
            PaintAttr(out, "stroke", pal.nodeStroke);
            out += "/>\n<circle";
            NumAttr(out, "cx", x0 + h / 3.0);
            NumAttr(out, "cy", centre.y);
            NumAttr(out, "r", 1.5);
            PaintAttr(out, "fill", pal.text);
            out += "/>\n";
            CentredLabel(canvas, tag, centre.x + h / 4.0, centre.y, pal.text);
            if (canvas.geometry) canvas.geometry->clusters.push_back({ x0, y0, w, h, -1 });
        }
    }
    // Branch names in boxes of their colour, at the lanes' start.
    for (const GitBranch& branch : g.branches) {
        const Label& label = branchLabels[branch.lane];
        const double w = label.width + 18.0, h = std::max(label.height, LineHeight(kFontSize)) + 4.0;
        const Point centre = map(nameEnd - along(w, h) / 2.0, cross[branch.lane]);
        const uint32_t colour = SeriesColour(pal, branch.lane);
        Rect(out, centre.x - w / 2.0, centre.y - h / 2.0, w, h);
        NumAttr(out, "rx", 4.0);
        PaintAttr(out, "fill", colour);
        out += "/>\n";
        CentredLabel(canvas, label, centre.x, centre.y, TextOn(pal, colour));
        if (canvas.geometry) canvas.geometry->clusters.push_back({ centre.x - w / 2.0, centre.y - h / 2.0, w, h, -1 });
    }
    return true;
}
