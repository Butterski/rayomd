// SPDX-License-Identifier: Apache-2.0

// Included by mermaid.cpp inside its anonymous namespace: gantt charts, tasks in sections on a
// time axis, their dates by exact integer arithmetic (the calendar of mermaid_axis.inc).

constexpr size_t kMaxGanttTasks = 1000;
constexpr size_t kMaxGanttExcludes = 1000;     // excluded dates
constexpr double kGanttAxis = 600.0;           // the time axis
constexpr double kGanttRow = 26.0;             // a task's row, taller for a label of more lines
constexpr double kGanttBar = 20.0;             // its bar
constexpr double kGanttSectionWidth = 150.0;   // section names wrap at this width
constexpr double kGanttRoom = 75.0;            // past the axis, where labels after bars may go

struct GanttTask {
    std::string_view name, id, start, end;   // no start: from the previous task's end
    size_t section = 0;
    bool done = false, active = false, crit = false, milestone = false, after = false;
    std::vector<int> deps;                   // the tasks its start waits for
    long long from = 0, to = 0, drawnTo = 0;
    Label label;
};

struct GanttSection {
    std::string_view name;
    size_t tasks = 0;
    Label label;
};

// How dates are read and which days are excluded.
struct GanttCalendar {
    std::string_view dateFormat = "YYYY-MM-DD";
    unsigned weekdays = 0;             // excluded weekdays, bit 0 for Sunday
    std::vector<long long> excluded;   // excluded days of the other weekdays, sorted
};

// A date as dayjs reads a dateFormat strictly: YYYY, YY, MM, M, DD, D, HH, H, mm, m, ss, s,
// [bracketed] text, and other characters as written (of the letters only T). Months and days
// need a year; a time alone is on 1970-01-01.
bool ParseDate(std::string_view format, std::string_view text, long long& t) {
    static const char kFields[] = "YMDHms";
    int field[6] = { 1970, 1, 1, 0, 0, 0 };
    bool year = false, date = false;
    size_t at = 0;
    for (size_t f = 0; f < format.size();) {
        const char ch = format[f];
        std::string_view literal = format.substr(f, 1);
        const char* kind = ch ? std::strchr(kFields, ch) : nullptr;
        if (ch == '[') {
            const size_t close = format.find(']', f);
            if (close == std::string_view::npos) return false;
            literal = format.substr(f + 1, close - f - 1);
            f = close + 1;
        } else if (kind) {
            size_t run = 1;
            while (f + run < format.size() && format[f + run] == ch) run++;
            if (ch == 'Y' ? run != 2 && run != 4 : run > 2) return false;
            const size_t digits = run > 1 ? run : at + 1 < text.size() && IsDigit(text[at + 1]) ? 2 : 1;
            if (text.size() - at < digits || (run == 1 && digits == 2 && text[at] == '0')) return false;
            int value = 0;
            for (size_t k = 0; k < digits; k++) {
                if (!IsDigit(text[at + k])) return false;
                value = value * 10 + (text[at + k] - '0');
            }
            const int index = static_cast<int>(kind - kFields);
            field[index] = ch == 'Y' && run == 2 ? value + (value > 68 ? 1900 : 2000) : value;
            year = year || index == 0;
            date = date || index == 1 || index == 2;
            at += digits;
            f += run;
            continue;
        } else if (IsAlpha(ch) && ch != 'T') {
            return false;
        } else {
            f++;
        }
        if (text.substr(at, literal.size()) != literal) return false;
        at += literal.size();
    }
    if (at != text.size() || (date && !year) || field[0] < 1 || field[1] < 1 || field[1] > 12 || field[2] < 1 ||
        field[2] > DaysInMonth(field[0], field[1]) || field[3] > 23 || field[4] > 59 || field[5] > 59) {
        return false;
    }
    t = DaysFromCivil(field[0], field[1], field[2]) * kDayMs + ((field[3] * 60LL + field[4]) * 60 + field[5]) * 1000;
    return true;
}

// `t` moved by a duration: digits with an optional fraction (12 digits at most) and ms, s, m, h,
// d, w, M or y. As dayjs adds them: milliseconds truncated, days and weeks rounded to whole
// days, months and years without their fraction.
bool AddDuration(std::string_view text, long long& t) {
    long long digits = 0, scale = 1;
    size_t at = 0, count = 0;
    bool point = false;
    for (; at < text.size(); at++) {
        if (text[at] == '.' && !point && count > 0) {
            point = true;
            continue;
        }
        if (!IsDigit(text[at]) || ++count > 12) break;
        digits = digits * 10 + (text[at] - '0');
        if (point) scale *= 10;
    }
    if (count == 0 || count > 12 || (point && scale == 1)) return false;
    const std::string_view unit = text.substr(at);
    static const char kUnits[][3] = { "ms", "s", "m", "h" };
    for (int k = 0; k < 4; k++) {
        if (unit == kUnits[k]) {
            t += digits * kUnitMs[k] / scale;
            return t < kEndTime;
        }
    }
    if (unit == "d" || unit == "w") {
        const long long days = ((unit == "w" ? 14 : 2) * digits + scale) / (2 * scale);
        if (days > 4000000) return false;
        t += days * kDayMs;
        return t < kEndTime;
    }
    return (unit == "M" || unit == "y") && AddMonths(t, digits / scale * (unit == "y" ? 12 : 1));
}

// 0 for "sunday" to 6 for "saturday" (any case), else -1.
int DayName(std::string_view word) {
    static const char kDays[][10] = { "sunday", "monday", "tuesday", "wednesday", "thursday", "friday", "saturday" };
    for (int k = 0; k < 7; k++) {
        if (EqualsNoCase(word, kDays[k])) return k;
    }
    return -1;
}

// The n-th day after `day` (n >= 1) that the excludes leave open: whole weeks of the open
// weekdays, then a day at a time; each excluded date passed on the way needs one day more.
long long NthOpenDay(const GanttCalendar& calendar, long long day, long long n) {
    long long open = 0;
    for (int k = 0; k < 7; k++) open += (calendar.weekdays >> k & 1u) == 0;
    const std::vector<long long>& excluded = calendar.excluded;
    size_t at = static_cast<size_t>(std::upper_bound(excluded.begin(), excluded.end(), day) - excluded.begin());
    while (n > 0) {
        const long long weeks = (n - 1) / open;
        day += 7 * weeks;
        n -= weeks * open;
        while (n > 0) {
            if ((calendar.weekdays >> Weekday(++day) & 1u) == 0) n--;
        }
        for (; at < excluded.size() && excluded[at] <= day; at++) n++;
    }
    return day;
}

// "1day", "2week": a count and a unit as Mermaid's tickInterval; the count of seconds, minutes
// and hours divides the next unit, of days at most 31, of months at most 12.
bool ParseTickInterval(std::string_view text, TimeStep& step) {
    static const char kUnits[][12] = { "millisecond", "second", "minute", "hour", "day", "week", "month" };
    static const int kLimits[] = { 100000, 60, 60, 24, 31, 100000, 12 };
    size_t at = 0;
    long long count = 0;
    while (at < text.size() && IsDigit(text[at]) && count <= 100000) count = count * 10 + (text[at++] - '0');
    for (int k = 0; k < 7; k++) {
        if (text.substr(at) == kUnits[k] && text[0] != '0' && count >= 1 && count <= kLimits[k] && (k < 1 || k > 3 || kLimits[k] % count == 0)) {
            step = { static_cast<TimeUnit>(k), static_cast<int>(count) };
            return true;
        }
    }
    return false;
}

bool DrawGantt(Canvas& canvas, Cursor cursor, double& width, double& height) {
    SvgHost& host = canvas.host;
    const Palette& pal = canvas.palette;
    cursor.SkipBlanks();
    if (!cursor.AtStatementEnd(false)) return false;
    GanttCalendar calendar;
    std::string_view titleText, axisFormat = "%Y-%m-%d", tickInterval;
    bool inclusive = false;
    int weekStart = 0, weekend = 6;
    std::vector<GanttSection> sections(1);   // the tasks before any section
    std::vector<GanttTask> tasks;
    std::vector<std::string_view> excludeLines;
    while (!cursor.Done()) {
        const std::string_view line = Trim(cursor.Line());
        if (line.empty() || line.substr(0, 2) == "%%" || IsAccessibilityLine(line)) continue;
        Cursor c{ line.data(), line.data() + line.size() };
        const auto value = [&c]() { return Trim(std::string_view(c.at, static_cast<size_t>(c.end - c.at))); };
        // Values Mermaid ends at '#' or ';'.
        const auto setting = [&](std::string_view& to) {
            to = value();
            return !to.empty() && to.find_first_of("#;") == std::string_view::npos;
        };
        if (TakeKeyword(c, "title", false)) {
            titleText = value();
        } else if (TakeKeyword(c, "section", false)) {
            if (value().empty()) return false;
            sections.emplace_back();
            sections.back().name = value();
        } else if (TakeKeyword(c, "dateFormat", false)) {
            if (!setting(calendar.dateFormat)) return false;
        } else if (TakeKeyword(c, "axisFormat", false)) {
            if (!setting(axisFormat) || !IsTimeFormat(axisFormat)) return false;
        } else if (TakeKeyword(c, "tickInterval", false)) {
            if (!setting(tickInterval)) return false;
        } else if (TakeKeyword(c, "excludes", false)) {
            std::string_view excludeLine;
            if (!setting(excludeLine)) return false;
            excludeLines.push_back(excludeLine);
        } else if (TakeKeyword(c, "inclusiveEndDates", false)) {
            if (!c.Done()) return false;
            inclusive = true;
        } else if (TakeKeyword(c, "weekday", false)) {
            if ((weekStart = DayName(value())) < 0) return false;
        } else if (TakeKeyword(c, "weekend", false)) {
            weekend = DayName(value());
            if (weekend != 5 && weekend != 6) return false;
        } else if (!TakeKeyword(c, "todayMarker", false) && !TakeKeyword(c, "click", false)) {
            // A task: "name : tags, id, start, end", the tags first, the start and id optional.
            const size_t colon = line.find(':');
            if (colon == std::string_view::npos || tasks.size() >= kMaxGanttTasks) return false;
            GanttTask task;
            task.name = Trim(line.substr(0, colon));
            const std::string_view data = line.substr(colon + 1);
            if (task.name.empty() || data.find_first_of("#;") != std::string_view::npos) return false;
            std::vector<std::string_view> items;
            for (size_t at = 0; at <= data.size();) {
                const size_t comma = std::min(data.find(',', at), data.size());
                const std::string_view item = Trim(data.substr(at, comma - at));
                items.push_back(item);
                at = comma + 1;
            }
            size_t first = 0;
            for (; first < items.size(); first++) {
                const std::string_view item = items[first];
                if (item == "done") task.done = true;
                else if (item == "active") task.active = true;
                else if (item == "crit") task.crit = true;
                else if (item == "milestone") task.milestone = true;
                else if (item == "vert") return false;
                else break;
            }
            const size_t rest = items.size() - first;
            if (rest < 1 || rest > 3 || (rest == 1 && tasks.empty())) return false;
            if (rest == 3) task.id = items[first];
            if (rest >= 2) task.start = items[items.size() - 2];
            task.end = items.back();
            if ((rest == 3 && task.id.empty()) || (rest >= 2 && task.start.empty()) || task.end.empty()) return false;
            task.section = sections.size() - 1;
            sections.back().tasks++;
            tasks.push_back(std::move(task));
        }
    }
    if (tasks.empty()) return false;

    // Excludes: "weekends", day names and dates, in YYYY-MM-DD or the dateFormat.
    for (std::string_view line : excludeLines) {
        for (size_t at = 0; at < line.size();) {
            size_t end = at;
            while (end < line.size() && !IsBlank(line[end]) && line[end] != ',') end++;
            const std::string_view token = line.substr(at, end - at);
            at = end + 1;
            if (token.empty()) continue;
            const int day = DayName(token);
            long long t;
            if (EqualsNoCase(token, "weekends")) {
                calendar.weekdays |= 1u << weekend | 1u << (weekend + 1) % 7;
            } else if (day >= 0) {
                calendar.weekdays |= 1u << day;
            } else if ((ParseDate("YYYY-MM-DD", token, t) || ParseDate(calendar.dateFormat, token, t)) &&
                       calendar.excluded.size() < kMaxGanttExcludes) {
                t = FloorDiv(t, kDayMs);
                calendar.excluded.push_back(t);
            } else {
                return false;
            }
        }
    }
    std::vector<long long>& excluded = calendar.excluded;
    std::make_heap(excluded.begin(), excluded.end());
    std::sort_heap(excluded.begin(), excluded.end());
    // Each date once, those on the excluded weekdays left out.
    size_t kept = 0;
    for (size_t k = 0; k < excluded.size(); k++) {
        const long long day = excluded[k];
        if ((k > 0 && day == excluded[k - 1]) || (calendar.weekdays >> Weekday(day) & 1u)) continue;
        excluded[kept++] = day;
    }
    while (excluded.size() > kept) excluded.pop_back();
    if (calendar.weekdays == 0x7Fu) return false;
    const bool excludes = calendar.weekdays != 0 || !excluded.empty();
    // The finest unit the axisFormat shows, and whether it shows the day: a dateFormat without
    // a year reads times of an unknown day, refused where the day shows.
    int shown = kYear + 1;
    bool showsDay = excludes;
    for (size_t at = 0; at + 1 < axisFormat.size(); at++) {
        static const char kCodes[] = "SMHedmbY";
        static const TimeUnit kShows[] = { kSecond, kMinute, kHour, kDay, kDay, kMonth, kMonth, kYear };
        const char* code = axisFormat[at] == '%' ? std::strchr(kCodes, axisFormat[++at]) : nullptr;
        if (code) {
            shown = std::min(shown, static_cast<int>(kShows[code - kCodes]));
            showsDay = showsDay || code - kCodes >= 3;
        }
    }
    if (calendar.dateFormat.find('Y') == std::string_view::npos && showsDay) return false;

    // Starts wait for the previous task or the tasks `after` names: computed in an order that
    // has each after them (Kahn's), a cycle refused.
    const size_t n = tasks.size();
    std::unordered_map<std::string_view, int> ids;
    for (size_t k = n; k-- > 0;) {   // an id names its last task: the first one met walking back
        int index = static_cast<int>(k);
        if (!tasks[k].id.empty()) ids.emplace(tasks[k].id, index);
    }
    std::vector<int> offsets(n + 1, 0), pending(n), order;
    for (size_t k = 0; k < n; k++) {
        GanttTask& task = tasks[k];
        if (task.start.empty()) {
            task.deps.push_back(static_cast<int>(k) - 1);
        } else if (task.start.substr(0, 5) == "after" && task.start.size() > 5 && IsBlank(task.start[5])) {
            task.after = true;
            for (size_t at = 6; at < task.start.size();) {
                size_t end = at;
                while (end < task.start.size() && !IsBlank(task.start[end])) end++;
                if (end > at) {
                    const auto found = ids.find(task.start.substr(at, end - at));
                    if (found == ids.end()) return false;
                    task.deps.push_back(found->second);
                }
                at = end + 1;
            }
        }
        pending[k] = static_cast<int>(task.deps.size());
        for (int dep : task.deps) offsets[static_cast<size_t>(dep) + 1]++;
        if (task.deps.empty()) order.push_back(static_cast<int>(k));
    }
    for (size_t k = 0; k < n; k++) offsets[k + 1] += offsets[k];
    std::vector<int> users(static_cast<size_t>(offsets[n])), slot(offsets.begin(), offsets.end() - 1);
    for (size_t k = 0; k < n; k++) {
        for (int dep : tasks[k].deps) users[static_cast<size_t>(slot[static_cast<size_t>(dep)]++)] = static_cast<int>(k);
    }
    long long lo = kEndTime, hi = kFirstTime;
    for (size_t head = 0; head < order.size(); head++) {
        const size_t k = static_cast<size_t>(order[head]);
        GanttTask& task = tasks[k];
        if (task.after) {
            task.from = kFirstTime;
            for (int dep : task.deps) task.from = std::max(task.from, tasks[static_cast<size_t>(dep)].to);
        } else if (task.start.empty()) {
            task.from = tasks[k - 1].to;
        } else if (!ParseDate(calendar.dateFormat, task.start, task.from)) {
            return false;
        }
        // An end written as a date stays; a duration's end moves past the excluded days it
        // covers, as Mermaid's does (the bar drawn to before the last excluded run).
        bool written = false;
        if (ParseDate(calendar.dateFormat, task.end, task.to)) {
            if (inclusive) task.to += kDayMs;
            long long ignored;
            written = ParseDate("YYYY-MM-DD", task.end, ignored);
        } else {
            task.to = task.from;
            if (!AddDuration(task.end, task.to)) return false;
        }
        if (task.to < task.from || task.to >= kEndTime) return false;
        task.drawnTo = task.to;
        const long long days = FloorDiv(task.to - task.from, kDayMs);
        if (excludes && !written && days > 0) {
            const long long day = FloorDiv(task.from, kDayMs);
            task.drawnTo += ((days > 1 ? NthOpenDay(calendar, day, days - 1) - day : 0) - (days - 1)) * kDayMs;
            task.to += (NthOpenDay(calendar, day, days) - day - days) * kDayMs;
            if (task.to >= kEndTime) return false;
        }
        lo = std::min(lo, task.from);
        hi = std::max(hi, task.to);
        for (int at = offsets[k]; at < offsets[k + 1]; at++) {
            const int user = users[static_cast<size_t>(at)];
            if (--pending[static_cast<size_t>(user)] == 0) order.push_back(user);
        }
        if (host.Cancelled()) return false;
    }
    if (order.size() != n) return false;
    if (hi == lo) hi = lo + kDayMs;

    // The time axis: the given tickInterval, else the finest step of the ladder no finer than
    // the axisFormat shows (labels would repeat), whose labels keep 8 px apart.
    const auto timeAt = [&](long long t) { return static_cast<double>(t - lo) / static_cast<double>(hi - lo) * kGanttAxis; };
    std::vector<long long> ticks;
    std::vector<Label> tickLabels;
    const auto place = [&](TimeStep step, int weekday) {
        if (!TimeTicks(lo, hi, step, weekday, static_cast<size_t>(kGanttAxis / 8.0), ticks)) return false;
        std::vector<Label>(ticks.size()).swap(tickLabels);
        for (size_t k = 0; k < ticks.size(); k++) {
            if (!SetLabel(TimeText(axisFormat, ticks[k]), kAxisFontSize, host, tickLabels[k]) ||
                (k > 0 && timeAt(ticks[k]) - timeAt(ticks[k - 1]) < (tickLabels[k].width + tickLabels[k - 1].width) / 2.0 + 8.0)) {
                return false;
            }
        }
        return true;
    };
    TimeStep given{};
    if (!tickInterval.empty() && !ParseTickInterval(tickInterval, given)) return false;
    bool placed = !tickInterval.empty() && place(given, weekStart);
    for (const TimeStep& step : kTimeSteps) {
        if (placed) break;
        placed = (step.unit >= shown || shown > kYear) && place(step, 0);
    }
    if (!placed) return false;

    // Sizes: section names in a column on the left, a row per task.
    Label title;
    if (!SetLabel(titleText, kTitleSize, host, title)) return false;
    double sectionWidth = 0.0;
    for (GanttSection& section : sections) {
        if (!WrapLabel(section.name, kAxisFontSize, kGanttSectionWidth, host, section.label)) return false;
        sectionWidth = std::max(sectionWidth, section.label.width);
    }
    for (GanttTask& task : tasks) {
        if (!SetLabel(task.name, kAxisFontSize, host, task.label)) return false;
    }
    double x0 = kMargin + (sectionWidth > 0.0 ? sectionWidth + 24.0 : 0.0);
    double right = 0.0, labelsHeight = 0.0;
    for (size_t k = 0; k < ticks.size(); k++) {
        x0 = std::max(x0, kMargin + tickLabels[k].width / 2.0 - timeAt(ticks[k]));
        labelsHeight = std::max(labelsHeight, tickLabels[k].height);
    }
    for (size_t k = 0; k < ticks.size(); k++) right = std::max(right, x0 + timeAt(ticks[k]) + tickLabels[k].width / 2.0);
    right = std::max({ right, x0 + kGanttAxis + kGanttBar / 2.0, kMargin + title.width });
    // Labels inside their bars where they fit, else after them, or before them where that would
    // reach far past the axis and there is room.
    struct Placed {
        double x, left, rowTop, rowHeight;
        Anchor anchor;
        bool inside;
    };
    std::vector<Placed> placedLabels(n);
    const double top = kMargin + (title.text.empty() ? 0.0 : title.height + 10.0);
    double y = top;
    for (size_t s = 0, k = 0; s < sections.size(); s++) {
        const double sectionTop = y;
        for (size_t last = k + sections[s].tasks; k < last; k++) {
            const GanttTask& task = tasks[k];
            const Label& label = task.label;
            Placed& at = placedLabels[k];
            at.rowTop = y;
            at.rowHeight = std::max(kGanttRow, label.height + 6.0);
            y += at.rowHeight;
            const double from = x0 + timeAt(task.from), to = x0 + timeAt(task.drawnTo);
            const double mid = x0 + (timeAt(task.from) + timeAt(task.to)) / 2.0;
            const double start = task.milestone ? mid - kGanttBar / 2.0 : from, end = task.milestone ? mid + kGanttBar / 2.0 : to;
            at.left = start;
            at.inside = !task.milestone && label.width + 8.0 <= end - start && label.height <= kGanttBar;
            at.anchor = at.inside ? kMiddle : kStart;
            at.x = at.inside ? (start + end) / 2.0 : end + 5.0;
            if (!at.inside && end + 5.0 + label.width > x0 + kGanttAxis + kGanttRoom && start - 5.0 - label.width >= x0) {
                at.anchor = kEnd;
                at.x = start - 5.0;
            }
            if (at.anchor == kStart) right = std::max(right, at.x + label.width);
        }
        if (sections[s].tasks > 0) y = std::max(y, sectionTop + sections[s].label.height + 8.0);
    }
    const double rowsBottom = y, labelsTop = rowsBottom + kTickLength + 4.0;
    width = right + 8.0 + kMargin;
    height = labelsTop + labelsHeight + kMargin;

    std::string& out = canvas.body;
    canvas.painted = true;   // bands, bars and the axis in palette colours
    LabelLines(canvas, title, width / 2.0, kMargin, kMiddle, pal.text);
    // Sections as bands, alternately a tint of a series colour and of the subgraph fill.
    y = top;
    for (size_t s = 0, k = 0, drawn = 0; s < sections.size(); s++) {
        const GanttSection& section = sections[s];
        if (section.tasks == 0) continue;
        k += section.tasks;
        const double bandHeight = std::max(placedLabels[k - 1].rowTop + placedLabels[k - 1].rowHeight, y + section.label.height + 8.0) - y;
        Rect(out, kMargin, y, width - 2.0 * kMargin, bandHeight);
        PaintAttr(out, "fill", drawn % 2 == 0 ? Mix(SeriesColour(pal, drawn / 2), 0xFFFFFF, 0.85) : Mix(pal.clusterFill, 0xFFFFFF, 0.5));
        out += "/>\n";
        LabelLines(canvas, section.label, kMargin + 8.0, y + (bandHeight - section.label.height) / 2.0, kStart, pal.text);
        if (canvas.geometry) canvas.geometry->clusters.push_back({ kMargin, y, width - 2.0 * kMargin, bandHeight, -1 });
        y += bandHeight;
        drawn++;
    }
    // Excluded days, merged into runs, where the chart spans less than six years (as Mermaid).
    long long sixYears = lo;
    if (excludes && AddMonths(sixYears, 72) && hi < sixYears) {
        long long runStart = 0;
        bool run = false;
        for (long long t = lo;; t += kDayMs) {
            const long long day = FloorDiv(t, kDayMs);
            const bool shut = t <= hi && ((calendar.weekdays >> Weekday(day) & 1u) || std::binary_search(excluded.begin(), excluded.end(), day));
            if (shut && !run) runStart = day;
            const double a = timeAt(std::max(lo, runStart * kDayMs)), b = timeAt(std::min(hi, day * kDayMs));
            if (!shut && run && b > a) {
                Rect(out, x0 + a, top, b - a, rowsBottom - top);
                PaintAttr(out, "fill", Mix(pal.muted, 0xFFFFFF, 0.85));
                out += "/>\n";
            }
            run = shut;
            if (t > hi) break;
        }
    }
    for (size_t k = 0; k < ticks.size(); k++) {
        const double x = x0 + timeAt(ticks[k]);
        Line(out, { x, top }, { x, rowsBottom + kTickLength }, GridColour(pal), 1.0);
        LabelLines(canvas, tickLabels[k], x, labelsTop, kMiddle, pal.muted);
    }
    // Tasks: normal, active, done and critical bars; milestones as rhombi.
    for (size_t k = 0; k < n; k++) {
        const GanttTask& task = tasks[k];
        const Placed& at = placedLabels[k];
        const uint32_t fill = task.active ? pal.clusterFill : task.done ? Mix(pal.muted, 0xFFFFFF, 0.65) : task.crit ? pal.critical : pal.nodeFill;
        const uint32_t stroke = task.crit ? (fill == pal.critical ? Mix(pal.critical, pal.text, 0.35) : pal.critical)
                              : task.done ? pal.muted : pal.nodeStroke;
        const double cy = at.rowTop + at.rowHeight / 2.0;
        Geometry::Box box{ at.left, cy - kGanttBar / 2.0, 0.0, kGanttBar, Geometry::kRect };
        if (task.milestone) {
            const double cx = at.left + kGanttBar / 2.0, half = kGanttBar / 2.0;
            box.width = kGanttBar;
            box.shape = Geometry::kRhombus;
            out += "<polygon points=\"";
            PointText(out, { cx, cy - half });
            out += ' ';
            PointText(out, { cx + half, cy });
            out += ' ';
            PointText(out, { cx, cy + half });
            out += ' ';
            PointText(out, { cx - half, cy });
            out += '"';
        } else {
            box.width = x0 + timeAt(task.drawnTo) - at.left;
            Rect(out, box.x, box.y, box.width, box.height);
            NumAttr(out, "rx", 3.0);
        }
        PaintAttr(out, "fill", fill);
        PaintAttr(out, "stroke", stroke);
        out += "/>\n";
        LabelLines(canvas, task.label, at.x, cy - task.label.height / 2.0, at.anchor, at.inside ? TextOn(pal, fill) : pal.text, {},
                   at.inside ? static_cast<int>(k) : -1);
        if (canvas.geometry) canvas.geometry->nodes.push_back(std::move(box));
    }
    return true;
}
