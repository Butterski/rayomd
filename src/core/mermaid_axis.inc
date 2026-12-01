// SPDX-License-Identifier: Apache-2.0

// Included by mermaid.cpp inside its anonymous namespace: what charts with axes share (XY charts,
// gantt charts, timelines): chart numbers and their nice ticks, wrapped labels, chart statements.

constexpr double kAxisFontSize = 12.0;        // tick labels, category labels, dates
constexpr double kTickLength = 5.0;
constexpr int kMaxChartDigits = 12;           // a chart number's digits before the point
constexpr int kMaxChartDecimals = 6;          // and after it: ticks are never finer than 10^-6

// Gridlines: the line colour, mostly white.
uint32_t GridColour(const Palette& palette) { return Mix(palette.line, 0xFFFFFF, 0.85); }

// A chart number: an optional sign, digits and an optional fraction ("-.5", "+3", "12.25"), at
// most 12 digits before the point and 6 after; the digits over a power of ten, rounded once.
bool ParseChartNumber(std::string_view text, double& value) {
    const bool negative = !text.empty() && text[0] == '-';
    if (!text.empty() && (negative || text[0] == '+')) text.remove_prefix(1);
    long long digits = 0;
    int whole = 0, decimals = 0;
    bool point = false;
    for (char ch : text) {
        if (ch == '.' && !point) {
            point = true;
        } else if (!IsDigit(ch) || (point ? ++decimals > kMaxChartDecimals : ++whole > kMaxChartDigits)) {
            return false;
        } else {
            digits = digits * 10 + (ch - '0');
        }
    }
    double scale = 1.0;
    for (int k = 0; k < decimals; k++) scale *= 10.0;
    value = static_cast<double>(negative ? -digits : digits) / scale;
    return whole + decimals > 0;
}

// Ticks at the multiples first..last of a step 1, 2 or 5 times a power of ten: step = unit /
// 10^decimals, so tick k is k * unit / 10^decimals, exactly as its label reads.
struct NumberTicks {
    long long first = 0, last = 0, unit = 1;
    int decimals = 0;
    double scale = 1.0;   // 10^decimals

    double Step() const { return static_cast<double>(unit) / scale; }
    double At(long long k) const { return static_cast<double>(k * unit) / scale; }
};

// The ticks of lo..hi for about `count` intervals, the step at least 10^-6; with `round`, lo and
// hi move out to the ticks next to them.
NumberTicks NiceTicks(double& lo, double& hi, int count, bool round) {
    NumberTicks t;
    const double raw = (hi - lo) / count;
    int exponent = -kMaxChartDecimals;
    double power = 1e-6;
    while (power * 10.0 <= raw && exponent < 14) {
        power *= 10.0;
        exponent++;
    }
    int nice = 1;
    while (nice < 10 && nice * power < raw) nice = nice == 1 ? 2 : nice == 2 ? 5 : 10;
    if (nice == 10) {
        nice = 1;
        exponent++;
    }
    t.unit = nice;
    for (; exponent > 0; exponent--) t.unit *= 10;
    for (; exponent < 0; exponent++) {
        t.decimals++;
        t.scale *= 10.0;
    }
    const double step = t.Step();
    t.first = static_cast<long long>(RayoMd::ExactMath::Ceil(lo / step - 1e-9));
    t.last = static_cast<long long>(RayoMd::ExactMath::Floor(hi / step + 1e-9));
    if (round) {
        t.first = static_cast<long long>(RayoMd::ExactMath::Floor(lo / step + 1e-9));
        t.last = static_cast<long long>(RayoMd::ExactMath::Ceil(hi / step - 1e-9));
        lo = t.At(t.first);
        hi = t.At(t.last);
    }
    return t;
}

// Tick k's label: k * unit with the point `decimals` digits from the right.
std::string TickText(const NumberTicks& t, long long k) {
    long long scaled = k * t.unit;
    const bool negative = scaled < 0;
    if (negative) scaled = -scaled;
    char buffer[32];
    char* start = buffer + sizeof(buffer);
    for (int digit = 0; digit <= t.decimals || scaled > 0; digit++) {
        if (digit == t.decimals && digit > 0) *--start = '.';
        *--start = static_cast<char>('0' + scaled % 10);
        scaled /= 10;
    }
    if (negative) *--start = '-';
    return std::string(start, static_cast<size_t>(buffer + sizeof(buffer) - start));
}

// The ticks of a number axis `length` px long from lo to hi and their labels: as many as keep the
// labels apart, side by side (`across`) or stacked; at most 10 intervals.
bool AxisTicks(SvgHost& host, double& lo, double& hi, double length, bool across, bool round, NumberTicks& ticks,
               std::vector<Label>& labels) {
    const double from = lo, to = hi;
    for (int count = 10;; count--) {
        lo = from;
        hi = to;
        ticks = NiceTicks(lo, hi, count, round);
        labels.assign(static_cast<size_t>(ticks.last - ticks.first + 1), Label());
        double widest = 0.0;
        for (long long k = ticks.first; k <= ticks.last; k++) {
            Label& label = labels[static_cast<size_t>(k - ticks.first)];
            if (!SetLabel(TickText(ticks, k), kAxisFontSize, host, label)) return false;
            widest = std::max(widest, label.width);
        }
        const double apart = length * ticks.Step() / (hi - lo);
        if (count == 1 || apart >= (across ? widest + 12.0 : LineHeight(kAxisFontSize) + 8.0)) return true;
    }
}

// SetLabel, then each line broken at its spaces into lines at most `width` px wide (a longer word
// stays whole on its own line): one pass over the words, each measured once.
bool WrapLabel(std::string_view raw, double size, double width, SvgHost& host, Label& label) {
    if (!SetLabel(raw, size, host, label)) return false;
    if (label.width <= width) return true;
    const double space = host.TextWidth(" ", size, false);
    std::string wrapped;
    double used = 0.0;
    size_t at = 0;
    const std::string& text = label.text;
    while (at <= text.size()) {
        size_t end = at;
        while (end < text.size() && text[end] != ' ' && text[end] != '\n') end++;
        const std::string_view word(text.data() + at, end - at);
        const double wordWidth = host.TextWidth(word, size, false);
        if (used > 0.0) {
            const bool fits = used + space + wordWidth <= width;
            wrapped += fits ? " " : "<br>";
            used = fits ? used + space : 0.0;
        }
        wrapped += word;
        used += wordWidth;
        if (end < text.size() && text[end] == '\n') {
            wrapped += "<br>";
            used = 0.0;
        }
        at = end + 1;
    }
    return SetLabel(wrapped, size, host, label);
}

// accTitle: and accDescr: lines, read past.
bool IsAccessibilityLine(std::string_view line) {
    if (line.substr(0, 8) != "accTitle" && line.substr(0, 8) != "accDescr") return false;
    return Trim(line.substr(8)).substr(0, 1) == ":";
}

// A chart's title statement: the rest of the line, without the quotes around it.
std::string_view ChartTitle(Cursor c) {
    std::string_view text = Trim(std::string_view(c.at, static_cast<size_t>(c.end - c.at)));
    if (text.size() >= 2 && text.front() == '"' && text.back() == '"') text = text.substr(1, text.size() - 2);
    return text;
}
