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
        std::vector<Label>(static_cast<size_t>(ticks.last - ticks.first + 1)).swap(labels);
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

// A run of a chart's items under a name: a gantt or timeline section (its tasks or periods), a
// timeline period (its events, `section` the section it is in).
struct ChartGroup {
    std::string_view name;
    size_t first = 0, count = 0;
    size_t section = 0;
    Label label;
};

// ---- Time: milliseconds from 1970-01-01 00:00 by the proleptic Gregorian calendar, years 1 to
// 9999, no time zone and never the clock.

constexpr long long kDayMs = 86400000;

long long FloorDiv(long long a, long long b) { return a / b - (a % b < 0 ? 1 : 0); }

// The days from 1970-01-01 to a date (Howard Hinnant's days_from_civil).
constexpr long long DaysFromCivil(long long y, int m, int d) {
    y -= m <= 2 ? 1 : 0;
    const long long era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
    const long long doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

constexpr long long kFirstTime = DaysFromCivil(1, 1, 1) * kDayMs;
constexpr long long kEndTime = DaysFromCivil(10000, 1, 1) * kDayMs;   // just past 9999

struct Civil {
    int y, m, d;
};

// The date of a day from 1970-01-01 (Howard Hinnant's civil_from_days).
Civil CivilFromDays(long long z) {
    z += 719468;
    const long long era = (z >= 0 ? z : z - 146096) / 146097, doe = z - era * 146097;
    const long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    const int m = static_cast<int>(mp < 10 ? mp + 3 : mp - 9);
    return { static_cast<int>(yoe + era * 400 + (m <= 2 ? 1 : 0)), m, static_cast<int>(doy - (153 * mp + 2) / 5 + 1) };
}

int DaysInMonth(int y, int m) {
    if (m == 2) return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0) ? 29 : 28;
    return 30 + ((m + (m > 7 ? 1 : 0)) & 1);
}

// 0 for Sunday to 6 for Saturday; 1970-01-01 was a Thursday.
int Weekday(long long day) { return static_cast<int>((day % 7 + 11) % 7); }

// `t` moved by whole months, the day of the month kept where the month has it, else its last
// (as dayjs adds months); false out of the years 1 to 9999.
bool AddMonths(long long& t, long long months) {
    const long long day = FloorDiv(t, kDayMs);
    const Civil c = CivilFromDays(day);
    const long long month = c.y * 12LL + c.m - 1 + months;
    if (month < 12 || month >= 120000) return false;
    const int y = static_cast<int>(month / 12), m = static_cast<int>(month % 12) + 1;
    t += (DaysFromCivil(y, m, std::min(c.d, DaysInMonth(y, m))) - day) * kDayMs;
    return true;
}

// Steps of a time axis: a count of a unit, its ticks where d3's time intervals put them.
enum TimeUnit : uint8_t { kMillisecond, kSecond, kMinute, kHour, kDay, kWeek, kMonth, kYear };

struct TimeStep {
    TimeUnit unit;
    int count;
};

// A unit's length; months and years on average, for estimates.
constexpr long long kUnitMs[] = { 1, 1000, 60000, 3600000, kDayMs, 7 * kDayMs, 2629746000, 31556952000 };

// The ladder of steps an axis chooses from, finest first, as d3's.
constexpr TimeStep kTimeSteps[] = {
    { kMillisecond, 1 }, { kMillisecond, 2 }, { kMillisecond, 5 }, { kMillisecond, 10 }, { kMillisecond, 20 },
    { kMillisecond, 50 }, { kMillisecond, 100 }, { kMillisecond, 200 }, { kMillisecond, 500 }, { kSecond, 1 },
    { kSecond, 5 }, { kSecond, 15 }, { kSecond, 30 }, { kMinute, 1 }, { kMinute, 5 }, { kMinute, 15 }, { kMinute, 30 },
    { kHour, 1 }, { kHour, 3 }, { kHour, 6 }, { kHour, 12 }, { kDay, 1 }, { kDay, 2 }, { kWeek, 1 }, { kMonth, 1 },
    { kMonth, 3 }, { kYear, 1 }, { kYear, 2 }, { kYear, 5 }, { kYear, 10 }, { kYear, 20 }, { kYear, 50 },
    { kYear, 100 }, { kYear, 200 }, { kYear, 500 }, { kYear, 1000 }, { kYear, 2000 }, { kYear, 5000 },
};

// The ticks of a step from lo to hi: the multiples of its count in its unit's field (the
// milliseconds since 1970, the seconds of the minute, ..., the hours of the day, the days of the
// month from 1, the months of the year from January, the years), weeks from the `weekday` (0 for
// Sunday) on or before 1970-01-01. The units up to hours need a count that divides the next
// unit's. False past `limit` ticks, which an estimate rules out before any is made.
bool TimeTicks(long long lo, long long hi, TimeStep step, int weekday, size_t limit, std::vector<long long>& ticks) {
    ticks.clear();
    const long long count = step.count, length = kUnitMs[step.unit] * count;
    if ((hi - lo) / length > static_cast<long long>(limit)) return false;
    if (step.unit <= kHour || step.unit == kWeek) {
        const long long origin = step.unit == kWeek ? -((4 - weekday + 7) % 7) * kDayMs : 0;
        for (long long t = origin - FloorDiv(origin - lo, length) * length; t <= hi; t += length) ticks.push_back(t);
    } else if (step.unit == kDay) {
        const long long firstDay = -FloorDiv(-lo, kDayMs);
        for (long long day = firstDay, t = firstDay * kDayMs; t <= hi; day++, t += kDayMs) {
            if ((CivilFromDays(day).d - 1) % count == 0) ticks.push_back(t);
        }
    } else {
        const Civil c = CivilFromDays(FloorDiv(lo, kDayMs));
        for (long long month = c.y * 12LL + c.m - 1;; month += step.unit == kYear ? 12 - month % 12 : 1) {
            const long long t = DaysFromCivil(month / 12, static_cast<int>(month % 12) + 1, 1) * kDayMs;
            if (t > hi) break;
            if (t >= lo && (step.unit == kMonth ? month % 12 % count : month % 12 + month / 12 % count) == 0) ticks.push_back(t);
        }
    }
    return ticks.size() <= limit;
}

// Whether an axisFormat holds only what TimeText writes: %Y %m %d %e %b %H %M %S %% and text.
bool IsTimeFormat(std::string_view format) {
    for (size_t at = 0; at < format.size(); at++) {
        if (format[at] == '%' && (++at == format.size() || std::strchr("YmdebHMS%", format[at]) == nullptr)) return false;
    }
    return format.size() <= 64;
}

// A time as d3 formats it with an axisFormat that IsTimeFormat accepts.
std::string TimeText(std::string_view format, long long t) {
    static const char kMonths[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const long long day = FloorDiv(t, kDayMs), ms = t - day * kDayMs;
    const Civil c = CivilFromDays(day);
    std::string out;
    for (size_t at = 0; at < format.size(); at++) {
        if (format[at] != '%') {
            out += format[at];
            continue;
        }
        const char code = format[++at];
        long long value = code == 'Y' ? c.y : code == 'm' ? c.m : code == 'H' ? ms / 3600000 : code == 'M' ? ms / 60000 % 60
                        : code == 'S' ? ms / 1000 % 60 : c.d;
        if (code == '%') {
            out += '%';
        } else if (code == 'b') {
            out.append(kMonths + 3 * (c.m - 1), 3);
        } else {
            char digits[4];
            for (int k = code == 'Y' ? 3 : 1; k >= 0; k--, value /= 10) digits[k] = static_cast<char>('0' + value % 10);
            if (code == 'e' && digits[0] == '0') digits[0] = ' ';
            out.append(digits, code == 'Y' ? 4 : 2);
        }
    }
    return out;
}
