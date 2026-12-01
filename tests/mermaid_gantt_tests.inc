// SPDX-License-Identifier: Apache-2.0

// Gantt charts (docs/development/native_mermaid.md, Gantt charts): what each statement gives, the
// calendar's arithmetic, what is refused, the layout's invariants, golden digests and the
// limits. Included by mermaid_tests.inc inside namespace mermaid_tests.

constexpr const char* kGanttRelease =
    "gantt\n title A small release\n dateFormat YYYY-MM-DD\n section Planning\n Gather needs :done, req, 2024-02-26, 4d\n"
    " Write the spec :active, spec, after req, 5d\n section Build\n Core engine :crit, core, 2024-03-04, 10d\n"
    " User interface :ui, after spec, 8d\n Integration :after core ui, 3d\n Release :milestone, rel, after core ui, 0d\n"
    " section Docs\n Manual :2024-03-08, 2024-03-15\n Tutorial :6d\n";

constexpr const char* kGanttWorkdays =
    "gantt\n dateFormat DD-MM-YYYY\n axisFormat %e %b\n excludes weekends 15-03-2024\n section Work\n Friday task :a, 01-03-2024, 1d\n"
    " Next :after a, 2d\n Long one :b, 04-03-2024, 10d\n Fixed end :05-03-2024, 12-03-2024\n";

constexpr const char* kGanttStates =
    "gantt\n title States, sections and options\n dateFormat YYYY-MM-DD HH:mm\n axisFormat %d %b %H:%M\n tickInterval 1day\n"
    " inclusiveEndDates\n todayMarker off\n section A section with a rather long name that wraps\n Normal :n1, 2024-02-27 08:00, 1.5d\n"
    " Active :active, a1, after n1, 20h\n Done :done, d1, 2024-02-27 00:00, 12h\n section Critical\n Critical :crit, c1, after a1, 1d\n"
    " Critical and done :crit, done, 2024-02-28 00:00, 2024-02-28 12:00\n Critical and active :crit, active, after c1, 6h\n"
    " click c1 href \"https://example.com\"\n section Tail\n A task whose name is much longer than its bar :2024-03-01 00:00, 3h\n"
    " Milestone crit :crit, milestone, 2024-03-01 12:00, 0d\n";

// The x of the text element that shows `text`, or -1.
double TextX(const std::string& svg, const std::string& text) {
    const size_t at = svg.find(">" + text + "</text>");
    if (at == std::string::npos) return -1.0;
    return std::stod(svg.substr(svg.rfind("<text x=\"", at) + 9));
}

bool CheckGanttSyntax() {
    const std::vector<Accepted> cases = {
        { "a release", kGanttRelease,
          { ">A small release<", ">Planning<", ">Gather needs<", ">Release<", ">2024-03-10<", "<polygon", "fill=\"#ff8888\"" } },
        { "workdays", kGanttWorkdays, { ">Work<", ">Long one<", ">1 Mar<" } },
        { "states and options", kGanttStates, { ">Critical and done<", ">01 Mar 00:00<", ">rather long name<" } },
        { "times of a day", "gantt\n dateFormat HH:mm\n axisFormat %H:%M\n Initial : milestone, m1, 17:49, 2m\n Task A : 10m\n"
                            " Task B : 5m\n Final : milestone, m2, 18:08, 4m\n", { ">17:50<", ">18:05<", ">Final<" } },
        { "months and years", "gantt\n excludes saturday, sunday\n weekend friday\n section Plan\n Quarter :q1, 2023-01-31, 1M\n"
                              " Rest :after q1, 10M\n Next :y1, 2023-03-15, 1y\n Weeks :2023-06-01, 2.5w\n", { ">2023-07-01<", ">Weeks<" } },
        { "statements read past", "gantt\n accTitle: Hidden\n accDescr: Also hidden\n %% a comment\n todayMarker stroke-width:5px\n"
                                  " a :t1, 2024-01-01, 1d\n click t1 call callback(\"x\")\n", { ">a<" } },
        { "weeks from a weekday", "gantt\n tickInterval 1week\n weekday monday\n axisFormat %d%%\n a :2023-12-31, 20d\n", { ">01%<", ">08%<" } },
        { "an id given twice: the later one", "gantt\n first : x, 2024-01-01, 1d\n second : x, 2024-01-05, 1d\n third : after x, 12h\n",
          { ">third<" } },
        { "years 1 to 9999", "gantt\n axisFormat %Y\n a : 0001-01-01, 9999-12-31\n", { ">2000<", ">8000<" } },
    };
    if (!CheckAccepted(cases)) return false;

    // Dates by the proleptic Gregorian calendar: the second task starts where a third one written
    // with the expected day does.
    const struct {
        const char* source;
        const char* day;
    } days[] = {
        { "a : 2024-02-28, 2d", "2024-03-01" },       // 2024 is a leap year
        { "a : 1900-02-28, 1d", "1900-03-01" },       // 1900 is not
        { "a : 2000-02-28, 1d", "2000-02-29" },       // 2000 is
        { "a : 2100-02-28, 1d", "2100-03-01" },
        { "a : 2023-12-31, 1d", "2024-01-01" },
        { "a : 1969-12-31, 24h", "1970-01-01" },
        { "a : 0001-01-01, 3652058d", "9999-12-31" },  // every day of the calendar
        { "a : 2024-01-01, 1.5w", "2024-01-12" },     // 10.5 days, rounded as dayjs rounds
        { "a : 2024-01-01, 2.5d", "2024-01-04" },
        { "a : 2024-01-01, 0.4d", "2024-01-01" },
        { "a : 2024-01-01, 1440m", "2024-01-02" },
        { "a : 2024-01-01, 86400000ms", "2024-01-02" },
        { "a : 2023-01-31, 1M", "2023-02-28" },        // the last day of a shorter month
        { "a : 2024-01-31, 1M", "2024-02-29" },
        { "a : 2024-02-29, 1y", "2025-02-28" },
        { "a : 2024-02-29, 4y", "2028-02-29" },
        { "a : 2024-03-31, 1.9M", "2024-04-30" },
        { "inclusiveEndDates\n a : 2024-01-01, 2024-01-03", "2024-01-04" },
        { "dateFormat YY-M-D\n a : 24-2-28, 1d", "24-2-29" },
        { "dateFormat YY-M-D\n a : 69-12-31, 1d", "70-1-1" },
        { "dateFormat D.M.YYYY\n a : 29.2.2024, 1d", "1.3.2024" },
        { "dateFormat YYYY-MM-DD[T]HH:mm:ss\n a : 2024-01-01T23:59:59, 1s", "2024-01-02T00:00:00" },
        // Excludes: a duration over excluded days ends later by as many days, as Mermaid's.
        { "excludes weekends\n a : 2024-03-01, 1d", "2024-03-04" },              // Friday + 1 day: Monday
        { "excludes weekends\n a : 2024-02-29, 2d", "2024-03-04" },
        { "excludes weekends\n a : 2024-03-04, 5d", "2024-03-11" },              // a week of work
        { "excludes weekends 2024-03-15\n a : 2024-03-04, 10d", "2024-03-19" },
        { "excludes weekends, 2024-03-09\n a : 2024-03-08, 1d", "2024-03-11" },  // a date on a weekend counts once
        { "excludes weekends\n weekend friday\n a : 2024-03-07, 1d", "2024-03-10" },
        { "excludes tuesday\n a : 2024-03-04, 1d", "2024-03-06" },
        { "excludes weekends\n a : 2024-03-01, 2024-03-04", "2024-03-04" },       // a written end stays
        { "dateFormat YYYY-MM-DD HH:mm\n excludes weekends\n a : 2024-03-01 12:00, 12h", "2024-03-02 00:00" },  // less than a day
        { "excludes weekends\n a : 2024-01-01, 700d", "2026-09-07" },            // 140 weeks of five days
    };
    for (const auto& item : days) {
        const std::string source = std::string("gantt\n ") + item.source + "\n b : 12h\n c : " + item.day + ", 12h\n";
        std::string svg;
        Geometry g;
        if (!Draw(source, svg, &g) || g.nodes.size() != 3 || std::fabs(g.nodes[1].x - g.nodes[2].x) > 1e-6) {
            std::cerr << "Mermaid gantt day wrong, " << item.day << " expected for\n" << source << "\n" << svg << std::endl;
            return false;
        }
    }
    // The bar over a weekend ends where the next working day's would, before the excluded run.
    std::string svg;
    Geometry g;
    if (!Draw("gantt\n axisFormat %Y-%m-%d\n tickInterval 1day\n excludes weekends\n a : 2024-03-01, 1d\n b : 1d\n", svg, &g) ||
        g.nodes.size() != 2 || std::fabs(g.nodes[0].x + g.nodes[0].width - TextX(svg, "2024-03-02")) > 0.01 ||
        std::fabs(g.nodes[1].x - TextX(svg, "2024-03-04")) > 0.01 || Count(svg, "fill=\"#e8e8e8\"") != 1) {
        std::cerr << "Mermaid gantt weekend bar wrong\n" << svg << std::endl;
        return false;
    }
    // `after` takes the latest end of the tasks it names, also of tasks defined later.
    if (!Draw("gantt\n axisFormat %Y-%m-%d\n tickInterval 1day\n c : after a b, 1d\n a : a, 2024-01-01, 3d\n b : b, 2024-01-02, 1d\n",
              svg, &g) || g.nodes.size() != 3 || std::fabs(g.nodes[0].x - TextX(svg, "2024-01-04")) > 0.01) {
        std::cerr << "Mermaid gantt after wrong\n" << svg << std::endl;
        return false;
    }
    // A label inside its bar where it fits, in the colour that reads on the fill; else after it.
    if (!Draw(kGanttRelease, svg, &g) || !Contains(svg, "fill=\"#333333\">Core engine<") || TextX(svg, "Integration") < g.nodes[4].x + g.nodes[4].width) {
        std::cerr << "Mermaid gantt labels misplaced\n" << svg << std::endl;
        return false;
    }
    return true;
}

std::vector<std::pair<const char*, std::string>> RefusedGantts() {
    std::string many = "gantt\n a : 2024-01-01, 1d\n";
    for (int k = 0; k < 1000; k++) many += "t : 1h\n";
    std::string dates = "gantt\n excludes";
    for (int k = 0; k < 1001; k++) dates += " " + std::to_string(2000 + k / 365) + "-01-01";
    dates += "\n a : 2024-01-01, 1d\n";
    std::string longDates = "gantt\n excludes";
    for (int k = 1; k <= 28; k++) {
        for (int m = 1; m <= 12; m++) {
            for (int y = 2020; y < 2024; y++) {
                longDates += " " + std::to_string(y) + "-" + (m < 10 ? "0" : "") + std::to_string(m) + "-" + (k < 10 ? "0" : "") + std::to_string(k);
            }
        }
    }
    longDates += "\n a : 2024-01-01, 1d\n";
    return {
        { "a header alone", "gantt\n" },
        { "no tasks", "gantt\n title Empty\n section S\n" },
        { "text after the header", "gantt LR\n a : 2024-01-01, 1d\n" },
        { "a line without a colon", "gantt\n a 2024-01-01, 1d\n" },
        { "no name", "gantt\n : 2024-01-01, 1d\n" },
        { "the first task without a start", "gantt\n a : 1d\n" },
        { "four items", "gantt\n a : x, 2024-01-01, 2024-01-02, 1d\n" },
        { "only tags", "gantt\n a : crit, done\n" },
        { "an empty start", "gantt\n a : x, , 1d\n" },
        { "a vertical marker", "gantt\n a : vert, 2024-01-01, 1d\n" },
        { "until", "gantt\n a : a, 2024-01-01, 1d\n b : 2024-01-01, until a\n" },
        { "topAxis", "gantt\n topAxis\n a : 2024-01-01, 1d\n" },
        { "displayMode", "gantt\n displayMode: compact\n a : 2024-01-01, 1d\n" },
        { "includes", "gantt\n includes 2024-01-06\n a : 2024-01-01, 1d\n" },
        { "a multi-line accDescr", "gantt\n accDescr {\n many\n }\n a : 2024-01-01, 1d\n" },
        { "an unknown id after", "gantt\n a : a, 2024-01-01, 1d\n b : after c, 1d\n" },
        { "an unknown id among known", "gantt\n a : a, 2024-01-01, 1d\n b : after a c, 1d\n" },
        { "an id in after with a stop", "gantt\n a : a, 2024-01-01, 1d\n b : after a.b, 1d\n" },
        { "a cycle", "gantt\n a : a, after b, 1d\n b : b, after a, 1d\n" },
        { "a task after itself", "gantt\n a : a, after a, 1d\n" },
        { "a date that does not exist", "gantt\n a : 2023-02-29, 1d\n" },
        { "1900-02-29", "gantt\n a : 1900-02-29, 1d\n" },
        { "month 13", "gantt\n a : 2024-13-01, 1d\n" },
        { "year 0", "gantt\n a : 0000-12-31, 1d\n" },
        { "past 9999", "gantt\n a : 9999-12-31, 1d\n" },
        { "past 9999 by excludes", "gantt\n excludes weekends\n a : 9999-12-24, 6d\n" },
        { "past 9999 by months", "gantt\n a : 9999-06-01, 7M\n" },
        { "a huge duration", "gantt\n a : 2024-01-01, 999999999999d\n" },
        { "thirteen digits", "gantt\n a : 2024-01-01, 1000000000000ms\n" },
        { "a date for another format", "gantt\n dateFormat DD-MM-YYYY\n a : 2024-01-01, 1d\n" },
        { "a year only in bracketed text", "gantt\n dateFormat [Y]HH:mm\n axisFormat %d\n a : Y10:00, 1h\n" },
        { "a leading zero for M", "gantt\n dateFormat YYYY-M-D\n a : 2024-02-05, 1d\n" },
        { "an end before the start", "gantt\n a : 2024-01-02, 2024-01-01\n" },
        { "an unknown duration unit", "gantt\n a : 2024-01-01, 3dX\n" },
        { "a fraction without digits", "gantt\n a : 2024-01-01, .5d\n" },
        { "a negative duration", "gantt\n a : 2024-01-01, -1d\n" },
        { "a month name format", "gantt\n dateFormat MMM D YYYY\n a : Jan 1 2024, 1d\n" },
        { "an ordinal format", "gantt\n dateFormat Do MM YYYY\n a : 1st 01 2024, 1d\n" },
        { "a 12-hour format", "gantt\n dateFormat YYYY-MM-DD hh:mm A\n a : 2024-01-01 01:00 PM, 1d\n" },
        { "a timestamp format", "gantt\n dateFormat X\n a : 1704067200, 1d\n" },
        { "months without a year", "gantt\n dateFormat MM-DD\n axisFormat %H\n a : 01-02, 1d\n" },
        { "a time format showing the day", "gantt\n dateFormat HH:mm\n a : 10:00, 1h\n" },
        { "a time format with excludes", "gantt\n dateFormat HH:mm\n axisFormat %H:%M\n excludes weekends\n a : 10:00, 1h\n" },
        { "an unknown axis code", "gantt\n axisFormat %a %d\n a : 2024-01-01, 1d\n" },
        { "a trailing percent", "gantt\n axisFormat %d%\n a : 2024-01-01, 1d\n" },
        { "a padding modifier", "gantt\n axisFormat %-d\n a : 2024-01-01, 1d\n" },
        { "a comment in a setting", "gantt\n dateFormat YYYY-MM-DD # the default\n a : 2024-01-01, 1d\n" },
        { "a hash in task data", "gantt\n a : 2024-01-01, 1d # note\n" },
        { "excludes weekdays", "gantt\n excludes weekdays\n a : 2024-01-01, 1d\n" },
        { "every day excluded", "gantt\n excludes weekends monday tuesday wednesday thursday friday\n a : 2024-01-01, 1d\n" },
        { "an unknown weekend", "gantt\n weekend sunday\n a : 2024-01-01, 1d\n" },
        { "an unknown weekday", "gantt\n weekday someday\n a : 2024-01-01, 1d\n" },
        { "an unknown tick interval", "gantt\n tickInterval 1year\n a : 2024-01-01, 1d\n" },
        { "a tick interval that does not divide", "gantt\n tickInterval 7hour\n a : 2024-01-01, 1d\n" },
        { "a zero tick interval", "gantt\n tickInterval 0day\n a : 2024-01-01, 1d\n" },
        { "a section without a name", "gantt\n section\n a : 2024-01-01, 1d\n" },
        { "1,001 tasks", many },
        { "1,001 excluded dates", dates },
        { "1,344 excluded dates", longDates },
    };
}

bool CheckGanttLayout() {
    const std::pair<const char*, const char*> cases[] = {
        { "a release", kGanttRelease },
        { "workdays", kGanttWorkdays },
        { "states and options", kGanttStates },
        { "multi-line names", "gantt\n section One<br>two<br>three<br>four\n A task<br>in two lines : 2024-01-01, 2d\n"
                              " short : 1d\n section x\n y : milestone, 2024-01-01, 0d\n z : milestone, 2024-01-04, 0d\n" },
        { "labels on both sides", "gantt\n section S\n a : 2024-01-01, 20d\n a long label that goes before the bar : 2024-01-19, 1d\n"
                                  " fits : 2024-01-02, 15d\n" },
    };
    for (const auto& [name, source] : cases) {
        if (!CheckInvariants(name, source)) return false;
    }
    return true;
}

bool CheckGanttBounds() {
    using parse_limits_tests::Bounded;
    std::string svg;
    std::string source = "gantt\n excludes weekends\n section Chain\n t0 : t0, 2024-01-01, 1d\n";
    for (int k = 1; k < 1000; k++) source += "Task " + std::to_string(k) + " : t" + std::to_string(k) + ", after t" + std::to_string(k - 1) + ", 1d\n";
    if (!Bounded("Mermaid: a gantt chart of 1,000 chained tasks", 2.0, 64, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    source = "gantt\n";
    for (int k = 999; k > 0; k--) source += "t : t" + std::to_string(k) + ", after t" + std::to_string(k - 1) + ", 2h\n";
    source += "t : t0, 2024-01-01, 1d\n";
    if (!Bounded("Mermaid: a gantt chart of 1,000 tasks after later ones", 2.0, 64, [&]() { return Draw(source, svg) && Converts(svg); })) return false;
    source = "gantt\n excludes weekends";
    for (int k = 0; k < 1000; k++) source += " " + std::to_string(1000 + k * 8) + "-03-0" + std::to_string(1 + k % 9);
    source += "\n";
    for (int k = 0; k < 1000; k++) source += "t : 0001-01-0" + std::to_string(1 + k % 9) + ", " + std::to_string(2000000 + k) + "d\n";
    if (!Bounded("Mermaid: 1,000 gantt tasks of 5,000 years past 1,000 excluded dates", 2.0, 64, [&]() { return Draw(source, svg) && Converts(svg); })) {
        return false;
    }
    source = "gantt\n";
    for (int k = 0; k < 20000; k++) source += "t : 2024-01-01, 1d\n";
    if (!Bounded("Mermaid: a gantt chart of 20,000 tasks", 2.0, 64, [&]() { return !Draw(source, svg); })) return false;
    source = "gantt\n tickInterval 1millisecond\n a : 0001-01-01, 9999-12-31\n b : 1ms\n";
    if (!Bounded("Mermaid: a gantt chart over 9,999 years ticked every millisecond", 2.0, 64, [&]() { return Draw(source, svg) && Converts(svg); })) {
        return false;
    }
    source = "gantt\n section " + std::string(2000, 's') + "\n " + std::string(2000, 't') + " : 2024-01-01, 1d\n";
    return Bounded("Mermaid: gantt labels of 2,000 bytes", 2.0, 64, [&]() { return Draw(source, svg) && Converts(svg); });
}

bool CheckGanttGoldens() {
    const std::pair<const char*, const char*> goldens[] = {
        { kGanttRelease, "3de6803c62c93f4d4fc906a4ccc77f445fe6b0d7f9f273224770d2d03905c9b9" },
        { kGanttWorkdays, "9fcde6b9eae669fcf9fb7576a64dbe46430831ed1cc4a0b285c546e27a69bbbb" },
    };
    bool ok = true;
    for (const auto& [source, sha256] : goldens) {
        std::string svg;
        if (!Draw(source, svg)) return false;
        const std::string digest = RayoMd::PdfSource::Sha256Hex(svg);
        if (digest != sha256) {
            std::cerr << "Mermaid gantt golden changed: " << digest << " for\n" << source << std::endl;
            ok = false;
        }
    }
    return ok;
}

bool CheckGantts() {
    return CheckGanttSyntax() && CheckRefused(RefusedGantts()) && CheckGanttLayout() && CheckGanttBounds() && CheckGanttGoldens();
}
