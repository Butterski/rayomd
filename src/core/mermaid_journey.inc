// SPDX-License-Identifier: Apache-2.0

// Included by mermaid.cpp inside its anonymous namespace: user journeys, tasks in sections side by
// side, each with a face for its score and a dot for each actor in it.

constexpr size_t kMaxJourneyTasks = 1000;
constexpr size_t kMaxJourneyActors = 64;
constexpr double kJourneyTask = 150.0;    // a task's width
constexpr double kJourneyGap = 30.0;      // between tasks
constexpr double kJourneyPad = 10.0;      // inside a box
constexpr double kJourneyStep = 30.0;     // a face's drop for each point of score below 5
constexpr double kJourneyFace = 15.0;     // a face's radius
constexpr double kJourneyDot = 7.0;       // an actor's dot

struct JourneyTask {
    std::string_view name;
    int score = 0;
    size_t section = 0;
    size_t firstActor = 0, actors = 0;   // into the tasks' actor list
};

// "Make tea: 5" or "Make tea: 5: Me, Cat": a name, a score of 1 to 5 and the actors, each the
// index of its first appearance in `actors`.
bool JourneyTaskLine(std::string_view line, JourneyTask& task, std::vector<std::string_view>& actors, std::vector<size_t>& taskActors) {
    const size_t colon = line.find(':');
    if (colon == std::string_view::npos) return false;
    task.name = Trim(line.substr(0, colon));
    std::string_view rest = line.substr(colon + 1);
    const size_t second = rest.find(':');
    const std::string_view score = Trim(rest.substr(0, second));
    if (task.name.empty() || score.size() != 1 || score[0] < '1' || score[0] > '5') return false;
    task.score = score[0] - '0';
    task.firstActor = taskActors.size();
    if (second == std::string_view::npos) return true;
    rest = rest.substr(second + 1);
    if (rest.find(':') != std::string_view::npos) return false;
    for (size_t at = 0;;) {
        const size_t comma = std::min(rest.find(',', at), rest.size());
        const std::string_view actor = Trim(rest.substr(at, comma - at));
        if (actor.empty() || task.actors >= kMaxJourneyActors) return false;
        const size_t index = static_cast<size_t>(std::find(actors.begin(), actors.end(), actor) - actors.begin());
        if (index == actors.size()) {
            if (actors.size() >= kMaxJourneyActors) return false;
            actors.push_back(actor);
        }
        taskActors.push_back(index);
        task.actors++;
        if (comma == rest.size()) return true;
        at = comma + 1;
    }
}

// A face for a score: a smile above 3, a frown below, a straight mouth at 3.
void JourneyFace(std::string& out, const Palette& pal, double cx, double cy, int score) {
    Circle(out, cx, cy, kJourneyFace);
    PaintAttr(out, "fill", pal.noteFill);
    PaintAttr(out, "stroke", pal.muted);
    NumAttr(out, "stroke-width", 2.0);
    out.append("/>\n", 3);
    for (int side = -1; side <= 1; side += 2) {
        Circle(out, cx + side * kJourneyFace / 3.0, cy - kJourneyFace / 3.0, 1.5);
        PaintAttr(out, "fill", pal.muted);
        out.append("/>\n", 3);
    }
    if (score == 3) {
        Line(out, { cx - 5.0, cy + 7.0 }, { cx + 5.0, cy + 7.0 }, pal.muted, 1.5);
        return;
    }
    // Half a circle of radius 6 as one cubic reaching 4/3 of the radius: down for a smile, up for
    // a frown.
    const double y = score > 3 ? cy + 2.0 : cy + 8.0, reach = score > 3 ? 8.0 : -8.0;
    out.append("<path d=\"M", 10);
    PointText(out, { cx - 6.0, y });
    CubicTo(out, { cx - 6.0, y + reach }, { cx + 6.0, y + reach }, { cx + 6.0, y });
    out += '"';
    LinePaint(out, pal.muted, 1.5);
}

bool DrawJourney(Canvas& canvas, Cursor cursor, double& width, double& height) {
    SvgHost& host = canvas.host;
    const Palette& pal = canvas.palette;
    cursor.SkipBlanks();
    if (!cursor.AtStatementEnd(false)) return false;
    std::string_view titleText;
    std::vector<ChartGroup> sections;
    std::vector<JourneyTask> tasks;
    std::vector<std::string_view> actors;   // in order of appearance
    std::vector<size_t> taskActors;
    std::string_view line;
    while (ChartStatement(cursor, line, titleText)) {
        if (line[0] == '#') continue;   // Mermaid's comment
        Cursor c{ line.data(), line.data() + line.size() };
        if (TakeKeyword(c, "section", false)) {
            const std::string_view name = Trim(std::string_view(c.at, static_cast<size_t>(c.end - c.at)));
            if (name.empty() || name.find_first_of(":#") != std::string_view::npos || (!tasks.empty() && sections.empty())) return false;
            sections.emplace_back();
            sections.back().name = name;
            sections.back().first = tasks.size();
            continue;
        }
        JourneyTask task;
        if (tasks.size() >= kMaxJourneyTasks || line.find('#') != std::string_view::npos || !JourneyTaskLine(line, task, actors, taskActors)) {
            return false;
        }
        task.section = sections.empty() ? 0 : sections.size() - 1;
        if (!sections.empty()) sections.back().count++;
        tasks.push_back(task);
    }
    if (tasks.empty()) return false;

    // Sizes: the legend of actors at the left, then the tasks in columns, their sections over them.
    Label title;
    if (!SetLabel(titleText, kTitleSize, host, title)) return false;
    std::vector<Label> actorLabels(actors.size()), taskLabels(tasks.size());
    double legendWidth = 0.0;
    for (size_t a = 0; a < actors.size(); a++) {
        if (!SetLabel(actors[a], kFontSize, host, actorLabels[a])) return false;
        legendWidth = std::max(legendWidth, 2.0 * kJourneyDot + 8.0 + actorLabels[a].width);
    }
    double taskHeight = 50.0, sectionHeight = 0.0;
    for (size_t k = 0; k < tasks.size(); k++) {
        if (!WrapLabel(tasks[k].name, kFontSize, kJourneyTask - 2.0 * kJourneyPad, host, taskLabels[k])) return false;
        taskHeight = std::max(taskHeight, taskLabels[k].height + 2.0 * kJourneyPad);
    }
    const auto column = [](size_t k) { return static_cast<double>(k) * (kJourneyTask + kJourneyGap); };
    for (ChartGroup& section : sections) {
        if (section.count == 0) continue;
        if (!WrapLabel(section.name, kFontSize, column(section.count) - kJourneyGap - 2.0 * kJourneyPad, host, section.label)) return false;
        sectionHeight = std::max(sectionHeight, std::max(40.0, section.label.height + 2.0 * kJourneyPad));
    }
    const double left = kMargin + (actors.empty() ? 0.0 : legendWidth + 20.0);
    const double right = left + column(tasks.size()) - kJourneyGap;
    const double sectionTop = kMargin + (title.text.empty() ? 0.0 : title.height + 10.0);
    const double taskTop = sectionTop + (sectionHeight > 0.0 ? sectionHeight + 12.0 : kJourneyDot);
    const double lineY = taskTop + taskHeight + 30.0, faceTop = lineY + 30.0;
    const double faceBottom = faceTop + 4.0 * kJourneyStep + 2.0 * kJourneyFace;
    width = std::max(right + 2.0 * kJourneyGap, kMargin + title.width) + kMargin;
    height = std::max(faceBottom, sectionTop + 20.0 * static_cast<double>(actors.size())) + kMargin;

    std::string& out = canvas.body;
    canvas.painted = true;
    LabelLines(canvas, title, width / 2.0, kMargin, kMiddle, pal.text);
    // The legend: a dot and a name an actor, in the series colours after the sections'.
    for (size_t a = 0; a < actors.size(); a++) {
        const double cy = sectionTop + 20.0 * static_cast<double>(a) + 10.0;
        Circle(out, kMargin + kJourneyDot, cy, kJourneyDot);
        PaintAttr(out, "fill", SeriesColour(pal, sections.size() + a));
        PaintAttr(out, "stroke", pal.line);
        out.append("/>\n", 3);
        LabelLines(canvas, actorLabels[a], kMargin + 2.0 * kJourneyDot + 8.0, cy - actorLabels[a].height / 2.0, kStart, pal.muted);
    }
    const auto box = [&](const Label& label, double x, double y, double boxWidth, double boxHeight, uint32_t fill, bool node) {
        Rect(out, x, y, boxWidth, boxHeight);
        NumAttr(out, "rx", 3.0);
        PaintAttr(out, "fill", fill);
        PaintAttr(out, "stroke", Mix(fill, pal.text, 0.25));
        out.append("/>\n", 3);
        Geometry* geometry = canvas.geometry;
        CentredLabel(canvas, label, x + boxWidth / 2.0, y + boxHeight / 2.0, TextOn(pal, fill), {},
                     node && geometry ? static_cast<int>(geometry->nodes.size()) : -1);
        if (node) AddNode(canvas, x, y, boxWidth, boxHeight, Geometry::kRect);
        else AddCluster(canvas, x, y, boxWidth, boxHeight);
    };
    for (size_t s = 0; s < sections.size(); s++) {
        const ChartGroup& section = sections[s];
        if (section.count == 0) continue;
        box(section.label, left + column(section.first), sectionTop, column(section.count) - kJourneyGap, sectionHeight, SeriesColour(pal, s), false);
    }
    // The line of the journey, then each task: a dashed line down its column, its box with a dot
    // for each of its actors, its face as high as its score.
    Line(out, { left, lineY }, { right + 2.0 * kJourneyGap - kArrowLength + 1.0, lineY }, pal.line, 2.0);
    ArrowHead(out, { right + 2.0 * kJourneyGap, lineY }, 1.0, 0.0, pal.line);
    for (size_t k = 0; k < tasks.size(); k++) {
        const JourneyTask& task = tasks[k];
        const double x = left + column(k), cx = x + kJourneyTask / 2.0;
        Line(out, { cx, taskTop + taskHeight }, { cx, faceBottom }, pal.muted, 1.0, "4 2");
        box(taskLabels[k], x, taskTop, kJourneyTask, taskHeight, Mix(SeriesColour(pal, task.section), 0xFFFFFF, 0.5), true);
        for (size_t a = 0; a < task.actors; a++) {
            Circle(out, x + 14.0 + 10.0 * static_cast<double>(a), taskTop, kJourneyDot);
            PaintAttr(out, "fill", SeriesColour(pal, sections.size() + taskActors[task.firstActor + a]));
            PaintAttr(out, "stroke", pal.line);
            out.append("/>\n", 3);
        }
        const double cy = faceTop + kJourneyFace + kJourneyStep * static_cast<double>(5 - task.score);
        JourneyFace(out, pal, cx, cy, task.score);
        AddNode(canvas, cx - kJourneyFace, cy - kJourneyFace, 2.0 * kJourneyFace, 2.0 * kJourneyFace, Geometry::kCircle);
        if ((k & 63) == 63 && host.Cancelled()) return false;
    }
    return true;
}
