#pragma once

// Time tokens, clocks and durations for element cards.
//
// A time inside any string a card carries is a token --
// `{time:<instant>|<format>}` -- and each reader sees it in their own zone.
// The instant is an ISO 8601 moment with `Z` or an offset, a calendar date
// (the same day for every reader), or Unix seconds. Eleven formats read it,
// `ago` among them; anything else in braces stays text exactly as written,
// including a token whose instant or format does not parse and a Query row
// placeholder nobody filled.
//
// The clock is an argument everywhere here, so the unit tests pin every
// boundary without waiting for one. ui/element_clock.h owns the shared
// half-minute tick that keeps `ago` current on screen. Words are en-US, the
// language the rest of Hanabi already speaks; the zone is the machine's.

#include <cstdint>
#include <cstdio>
#include <ctime>
#include <optional>
#include <string>
#include <string_view>

namespace api::elements::time {

struct Instant {
    bool date_only = false;
    std::int64_t unix = 0;                // moments only
    int year = 1970, month = 1, day = 1;  // dates only
};

namespace detail {
inline bool leap(int y) { return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0); }
inline int days_in_month(int y, int m) {
    static constexpr int kDays[] = {31, 28, 31, 30, 31, 30,
                                    31, 31, 30, 31, 30, 31};
    return m == 2 && leap(y) ? 29 : kDays[m - 1];
}
inline bool valid_date(int y, int m, int d) {
    return y >= 1 && y <= 9999 && m >= 1 && m <= 12 && d >= 1 &&
           d <= days_in_month(y, m);
}
// Days since 1970-01-01 for a proleptic Gregorian date, and back. The
// arithmetic is the standard civil-calendar pair; it keeps year 1 and year
// 5138 as honest as this year, where localtime would give up.
inline std::int64_t days_from_civil(int y, int m, int d) {
    y -= m <= 2;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153u * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}
struct Civil {
    int year, month, day, hour, minute, second, weekday;
};
inline Civil civil_from_days(std::int64_t z) {
    const std::int64_t weekday =
        ((z % 7) + 11) % 7;  // 1970-01-01 was a Thursday
    z += 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    std::int64_t y = static_cast<std::int64_t>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    const unsigned d = doy - (153 * mp + 2) / 5 + 1;
    const unsigned m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
    return {static_cast<int>(y),
            static_cast<int>(m),
            static_cast<int>(d),
            0,
            0,
            0,
            static_cast<int>(weekday)};
}
inline Civil utc_civil(std::int64_t unix) {
    std::int64_t days = unix / 86400;
    std::int64_t rest = unix % 86400;
    if (rest < 0) {
        rest += 86400;
        --days;
    }
    Civil c = civil_from_days(days);
    c.hour = static_cast<int>(rest / 3600);
    c.minute = static_cast<int>((rest % 3600) / 60);
    c.second = static_cast<int>(rest % 60);
    return c;
}
// A moment on the reader's clock. The system zone does DST; a moment it
// cannot place (far outside the platform's range) falls back to UTC rather
// than to nothing.
inline Civil local_civil(std::int64_t unix) {
    const std::time_t t = static_cast<std::time_t>(unix);
    std::tm tm{};
    if (static_cast<std::int64_t>(t) == unix &&
        localtime_r(&t, &tm) != nullptr && tm.tm_year > -1900)
        return {tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                tm.tm_min,         tm.tm_sec,     tm.tm_wday};
    return utc_civil(unix);
}
inline bool digits(std::string_view s) {
    if (s.empty()) return false;
    for (const char c : s)
        if (c < '0' || c > '9') return false;
    return true;
}
inline int num(std::string_view s) {
    int v = 0;
    for (const char c : s) v = v * 10 + (c - '0');
    return v;
}
inline const char* month_name(int m, bool brief) {
    static constexpr const char* kFull[] = {
        "January", "February", "March",     "April",   "May",      "June",
        "July",    "August",   "September", "October", "November", "December"};
    static constexpr const char* kBrief[] = {"Jan", "Feb", "Mar", "Apr",
                                             "May", "Jun", "Jul", "Aug",
                                             "Sep", "Oct", "Nov", "Dec"};
    return (brief ? kBrief : kFull)[m - 1];
}
inline const char* weekday_name(int w) {
    static constexpr const char* kNames[] = {"Sunday",    "Monday",   "Tuesday",
                                             "Wednesday", "Thursday", "Friday",
                                             "Saturday"};
    return kNames[((w % 7) + 7) % 7];
}
inline std::string pad(int v, int width) {
    std::string s = std::to_string(v);
    if (static_cast<int>(s.size()) < width)
        s = std::string(static_cast<std::size_t>(width) - s.size(), '0') + s;
    return s;
}
inline std::string year_text(int y) {
    return y < 1000 ? pad(y, 4) : std::to_string(y);
}
inline std::string clock_text(const Civil& c, bool seconds) {
    const int hour12 = c.hour % 12 == 0 ? 12 : c.hour % 12;
    std::string out = std::to_string(hour12) + ":" + pad(c.minute, 2);
    if (seconds) out += ":" + pad(c.second, 2);
    out += c.hour < 12 ? " AM" : " PM";
    return out;
}
inline std::string date_text(const Civil& c, std::string_view style) {
    if (style == "date_num")
        return year_text(c.year) + "-" + pad(c.month, 2) + "-" + pad(c.day, 2);
    if (style == "date_short")
        return std::string(month_name(c.month, true)) + " " +
               std::to_string(c.day) + ", " + year_text(c.year);
    if (style == "date_long")
        return std::string(weekday_name(c.weekday)) + ", " +
               month_name(c.month, false) + " " + std::to_string(c.day) + ", " +
               year_text(c.year);
    return std::string(month_name(c.month, false)) + " " +
           std::to_string(c.day) + ", " + year_text(c.year);
}
inline std::int64_t day_of(const Civil& c) {
    return days_from_civil(c.year, c.month, c.day);
}
inline std::string relative_days(std::int64_t days) {
    // `days` is today minus the day in question, on the reader's calendar.
    const std::int64_t d = days < 0 ? -days : days;
    const bool past = days > 0;
    const auto say = [past](std::int64_t n, const char* one, const char* many) {
        const std::string body =
            std::to_string(n) + " " + (n == 1 ? one : many);
        return past ? body + " ago" : "in " + body;
    };
    if (d == 1) return past ? "yesterday" : "tomorrow";
    if (d < 7) return say(d, "day", "days");
    if (d < 30) return say(d / 7, "week", "weeks");
    if (d < 365) return say(d / 30, "month", "months");
    return say(d / 365, "year", "years");
}
}  // namespace detail

inline bool is_format(std::string_view f) {
    for (const char* known : {"datetime", "date", "date_short", "date_long",
                              "date_num", "date_pretty", "date_short_pretty",
                              "date_long_pretty", "time", "time_secs", "ago"})
        if (f == known) return true;
    return false;
}

// One instant as the grammar writes it, or nothing. Seconds and a fraction
// are optional on a moment; the zone is not, and neither are the dashes.
inline std::optional<Instant> parse_instant(std::string_view s) {
    using namespace detail;
    if (digits(s)) {
        if (s.size() > 11) return std::nullopt;
        std::int64_t v = 0;
        for (const char c : s) v = v * 10 + (c - '0');
        return Instant{false, v, 1970, 1, 1};
    }
    if (s.size() < 10 || s[4] != '-' || s[7] != '-' ||
        !digits(s.substr(0, 4)) || !digits(s.substr(5, 2)) ||
        !digits(s.substr(8, 2)))
        return std::nullopt;
    const int y = num(s.substr(0, 4)), m = num(s.substr(5, 2)),
              d = num(s.substr(8, 2));
    if (!valid_date(y, m, d)) return std::nullopt;
    if (s.size() == 10) return Instant{true, 0, y, m, d};
    if (s.size() < 17 || s[10] != 'T' || s[13] != ':' ||
        !digits(s.substr(11, 2)) || !digits(s.substr(14, 2)))
        return std::nullopt;
    const int hh = num(s.substr(11, 2)), mm = num(s.substr(14, 2));
    if (hh > 23 || mm > 59) return std::nullopt;
    std::size_t at = 16;
    int ss = 0;
    if (at < s.size() && s[at] == ':') {
        if (s.size() < at + 3 || !digits(s.substr(at + 1, 2)))
            return std::nullopt;
        ss = num(s.substr(at + 1, 2));
        if (ss > 59) return std::nullopt;
        at += 3;
        if (at < s.size() && s[at] == '.') {
            std::size_t frac = at + 1;
            while (frac < s.size() && s[frac] >= '0' && s[frac] <= '9') ++frac;
            if (frac == at + 1) return std::nullopt;
            at = frac;
        }
    }
    std::int64_t offset = 0;
    if (at < s.size() && s[at] == 'Z') {
        ++at;
    } else if (at + 6 == s.size() && (s[at] == '+' || s[at] == '-') &&
               s[at + 3] == ':' && digits(s.substr(at + 1, 2)) &&
               digits(s.substr(at + 4, 2))) {
        const int oh = num(s.substr(at + 1, 2)), om = num(s.substr(at + 4, 2));
        if (oh > 23 || om > 59) return std::nullopt;
        offset = (oh * 3600 + om * 60) * (s[at] == '-' ? -1 : 1);
        at += 6;
    } else {
        return std::nullopt;
    }
    if (at != s.size()) return std::nullopt;
    const std::int64_t unix =
        days_from_civil(y, m, d) * 86400 + hh * 3600 + mm * 60 + ss - offset;
    return Instant{false, unix, y, m, d};
}

// One instant in one format, on the reader's clock at `now` (Unix seconds).
inline std::string format_instant(const Instant& in, std::string_view format,
                                  std::int64_t now) {
    using namespace detail;
    Civil c;
    if (in.date_only) {
        c = civil_from_days(days_from_civil(in.year, in.month, in.day));
    } else {
        c = local_civil(in.unix);
    }
    const Civil today = local_civil(now);
    const std::int64_t day_gap = day_of(today) - day_of(c);
    if (format == "ago") {
        if (in.date_only)
            return day_gap == 0 ? "today" : relative_days(day_gap);
        const std::int64_t secs = now - in.unix;
        const std::int64_t span = secs < 0 ? -secs : secs;
        if (span < 60) return "now";
        if (span < 86400) {
            const bool past = secs > 0;
            const std::int64_t n = span < 3600 ? span / 60 : span / 3600;
            const std::string unit = span < 3600
                                         ? (n == 1 ? "minute" : "minutes")
                                         : (n == 1 ? "hour" : "hours");
            const std::string body = std::to_string(n) + " " + unit;
            return past ? body + " ago" : "in " + body;
        }
        return relative_days(day_gap == 0 ? (secs > 0 ? 1 : -1) : day_gap);
    }
    if (format == "time" || format == "time_secs")
        return clock_text(c, format == "time_secs");
    const auto pretty = [&](std::string_view style) {
        if (day_gap == 0) return std::string("today");
        if (day_gap == 1) return std::string("yesterday");
        if (day_gap == -1) return std::string("tomorrow");
        return date_text(c, style);
    };
    if (format == "date_pretty") return pretty("date");
    if (format == "date_short_pretty") return pretty("date_short");
    if (format == "date_long_pretty") return pretty("date_long");
    if (format == "datetime")
        return pretty("date_short") + " at " + clock_text(c, false);
    return date_text(c, format);
}

inline bool holds_ago(std::string_view s) {
    // Cheap on purpose: the clock only needs to know a card is worth a tick.
    return s.find("|ago}") != std::string_view::npos;
}

// Every token in `text`, formatted; every other brace left as written.
inline std::string format_tokens(std::string_view text, std::int64_t now) {
    if (text.find("{time:") == std::string_view::npos) return std::string(text);
    std::string out;
    out.reserve(text.size());
    std::size_t at = 0;
    while (at < text.size()) {
        const std::size_t open = text.find("{time:", at);
        if (open == std::string_view::npos) break;
        const std::size_t close = text.find('}', open + 6);
        if (close == std::string_view::npos) break;
        const std::string_view inside = text.substr(open + 6, close - open - 6);
        const std::size_t bar = inside.find('|');
        const std::string_view instant = inside.substr(0, bar);
        const std::string_view format =
            bar == std::string_view::npos ? "datetime" : inside.substr(bar + 1);
        out += text.substr(at, open - at);
        const auto parsed =
            is_format(format) ? parse_instant(instant) : std::nullopt;
        if (parsed) {
            out += format_instant(*parsed, format, now);
        } else {
            out += text.substr(open, close - open + 1);
        }
        at = close + 1;
    }
    out += text.substr(at);
    return out;
}

// The moment a string names when it is exactly one token (a table cell sorts
// by it), or nothing.
inline std::optional<std::int64_t> token_moment(std::string_view text) {
    if (text.rfind("{time:", 0) != 0 || text.empty() || text.back() != '}')
        return std::nullopt;
    const std::string_view inside = text.substr(6, text.size() - 7);
    const auto parsed = parse_instant(inside.substr(0, inside.find('|')));
    if (!parsed) return std::nullopt;
    if (!parsed->date_only) return parsed->unix;
    return detail::days_from_civil(parsed->year, parsed->month, parsed->day) *
           86400;
}

// ---- clocks a card draws ----------------------------------------------------

// How long something took: 480 ms, 3.2 s, 4m 05s, 1h 02m, 2d 3h.
inline std::string duration_text(double ms) {
    if (!(ms > 0)) ms = 0;
    if (ms < 1000) return std::to_string(static_cast<long long>(ms)) + " ms";
    if (ms < 60000) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.1f s", ms / 1000.0);
        return buf;
    }
    const std::int64_t secs = static_cast<std::int64_t>(ms / 1000.0);
    if (secs < 3600)
        return std::to_string(secs / 60) + "m " +
               detail::pad(static_cast<int>(secs % 60), 2) + "s";
    if (secs < 86400)
        return std::to_string(secs / 3600) + "h " +
               detail::pad(static_cast<int>((secs % 3600) / 60), 2) + "m";
    return std::to_string(secs / 86400) + "d " +
           std::to_string((secs % 86400) / 3600) + "h";
}

// A running clock: M:SS under the hour, H:MM:SS past it. Never negative -- a
// start in the future reads as 0:00 until the reader's clock catches up.
inline std::string elapsed_text(std::int64_t started,
                                std::int64_t ended_or_now) {
    std::int64_t secs = ended_or_now - started;
    if (secs < 0) secs = 0;
    if (secs < 3600)
        return std::to_string(secs / 60) + ":" +
               detail::pad(static_cast<int>(secs % 60), 2);
    return std::to_string(secs / 3600) + ":" +
           detail::pad(static_cast<int>((secs % 3600) / 60), 2) + ":" +
           detail::pad(static_cast<int>(secs % 60), 2);
}

// A bare ISO instant a Timer or a running step carries (`startedAt`), as Unix
// seconds. A date-only or unparseable value is not a start.
inline std::optional<std::int64_t> moment_of(std::string_view s) {
    const auto in = parse_instant(s);
    if (!in || in->date_only) return std::nullopt;
    return in->unix;
}

// A step's `time` in the reader's words. The wire writes it naive -- `HH:mm`
// today, `YYYY-MM-DD`, or `YYYY-MM-DDTHH:mm` -- because a schedule belongs to
// the reader's calendar, not to a zone the agent guessed.
inline std::string step_time_text(std::string_view s, std::int64_t now) {
    using namespace detail;
    if (s.size() == 5 && s[2] == ':' && digits(s.substr(0, 2)) &&
        digits(s.substr(3, 2))) {
        Civil c = local_civil(now);
        c.hour = num(s.substr(0, 2));
        c.minute = num(s.substr(3, 2));
        c.second = 0;
        if (c.hour > 23 || c.minute > 59) return std::string(s);
        return clock_text(c, false);
    }
    if (s.size() >= 10 && s[4] == '-' && s[7] == '-') {
        const auto date = parse_instant(s.substr(0, 10));
        if (!date) return std::string(s);
        Civil c = civil_from_days(
            days_from_civil(date->year, date->month, date->day));
        const Civil today = local_civil(now);
        const std::string day =
            std::string(month_name(c.month, true)) + " " +
            std::to_string(c.day) +
            (c.year == today.year ? "" : ", " + year_text(c.year));
        if (s.size() == 10) return day;
        if (s.size() >= 16 && s[10] == 'T' && s[13] == ':' &&
            digits(s.substr(11, 2)) && digits(s.substr(14, 2))) {
            c.hour = num(s.substr(11, 2));
            c.minute = num(s.substr(14, 2));
            if (c.hour > 23 || c.minute > 59) return std::string(s);
            return day_of(c) == day_of(today)
                       ? clock_text(c, false)
                       : day + ", " + clock_text(c, false);
        }
    }
    // A full instant with a zone still reads sensibly through the token path.
    if (const auto in = parse_instant(s))
        return format_instant(*in, "datetime", now);
    return std::string(s);
}

// An age for a list row, on the shared clock: the `ago` words.
inline std::string age_text(std::int64_t unix, std::int64_t now) {
    return format_instant(Instant{false, unix, 1970, 1, 1}, "ago", now);
}

}  // namespace api::elements::time
