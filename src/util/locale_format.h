#pragma once

// Dates, clocks and figures in the reader's locale, with the clock theirs
// to pin.
//
// Hanabi's copy is English, and this file doesn't pretend otherwise: "Today"
// and "Yesterday" stay the app's words. What follows the machine is the
// part a machine already knows -- which order a date puts its pieces in,
// what its months and weekdays are called, whether its clock runs to 24,
// and which marks group thousands and split a fraction. A reader in Berlin
// shouldn't have to read "Aug 19, 2026 at 1:43 PM" and "1,234.5" in an app
// whose window sits beside a system that writes both the other way.
//
// The facts arrive once, from the platform (native_locale_facts), and every
// formatter reads them here. Creating a platform formatter behind every
// message footer of every frame was the alternative, and it's the kind of
// cost this app keeps finding in its profiles. Until the platform answers
// -- a unit test, a build with no native seam -- the defaults are exactly
// what the app printed before, so nothing moves for a reader whose locale
// already reads this way.
//
// The clock choice is separate from the facts on purpose. "Locale" asks the
// machine; 12-hour and 24-hour are the reader overruling it, and the
// overrule reaches every clock in the app because they all come through
// clock() below.

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace hanabi::locale_format {

enum class TimeFormat { Locale, Twelve, TwentyFour };

inline TimeFormat time_format_from_key(std::string_view key) {
    if (key == "12") return TimeFormat::Twelve;
    if (key == "24") return TimeFormat::TwentyFour;
    return TimeFormat::Locale;
}
inline const char* time_format_key(TimeFormat f) {
    switch (f) {
        case TimeFormat::Twelve: return "12";
        case TimeFormat::TwentyFour: return "24";
        case TimeFormat::Locale: return "locale";
    }
    return "locale";
}

// What the platform knows. date_order is the three letters y, M and d in
// the order this locale writes them, read off its own date template rather
// than guessed from a country code.
struct Facts {
    std::string identifier = "en_US";
    std::string decimal = ".";
    std::string grouping = ",";
    bool hour24 = false;
    std::string am = "AM";
    std::string pm = "PM";
    std::string date_order = "Mdy";
    std::array<std::string, 12> months = {
        "January", "February", "March",     "April",   "May",      "June",
        "July",    "August",   "September", "October", "November", "December"};
    std::array<std::string, 12> months_short = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    // Sunday first, the way std::tm counts.
    std::array<std::string, 7> weekdays = {"Sunday",   "Monday", "Tuesday",
                                           "Wednesday", "Thursday", "Friday",
                                           "Saturday"};
};

inline Facts& facts_ref() {
    static Facts value;
    return value;
}
inline const Facts& facts() { return facts_ref(); }
inline void install_facts(Facts next) {
    // A locale the platform half-answered keeps the defaults for the
    // pieces it didn't name, rather than printing empty months.
    Facts out;
    if (!next.identifier.empty()) out.identifier = next.identifier;
    if (!next.decimal.empty()) out.decimal = next.decimal;
    out.grouping = next.grouping;  // some locales group with nothing much
    out.hour24 = next.hour24;
    if (!next.am.empty()) out.am = next.am;
    if (!next.pm.empty()) out.pm = next.pm;
    if (next.date_order.size() == 3) out.date_order = next.date_order;
    for (std::size_t i = 0; i < out.months.size(); ++i) {
        if (!next.months[i].empty()) out.months[i] = next.months[i];
        if (!next.months_short[i].empty())
            out.months_short[i] = next.months_short[i];
    }
    for (std::size_t i = 0; i < out.weekdays.size(); ++i)
        if (!next.weekdays[i].empty()) out.weekdays[i] = next.weekdays[i];
    facts_ref() = std::move(out);
}

inline TimeFormat& choice_ref() {
    static TimeFormat value = TimeFormat::Locale;
    return value;
}
inline TimeFormat choice() { return choice_ref(); }
inline void set_choice(TimeFormat next) { choice_ref() = next; }
inline bool hour24() {
    switch (choice()) {
        case TimeFormat::Twelve: return false;
        case TimeFormat::TwentyFour: return true;
        case TimeFormat::Locale: return facts().hour24;
    }
    return facts().hour24;
}

inline std::string pad2(int v) {
    return v < 10 ? "0" + std::to_string(v) : std::to_string(v);
}

// One clock reading. A 24-hour clock pads its hour ("09:05", the shape a
// column of stamps wants); a 12-hour one doesn't, and carries the locale's
// own marks for the halves of the day.
inline std::string clock(int hour, int minute, int second = -1) {
    std::string out;
    if (hour24()) {
        out = pad2(hour) + ":" + pad2(minute);
    } else {
        const int h = hour % 12 == 0 ? 12 : hour % 12;
        out = std::to_string(h) + ":" + pad2(minute);
    }
    if (second >= 0) out += ":" + pad2(second);
    if (!hour24()) out += " " + (hour < 12 ? facts().am : facts().pm);
    return out;
}

inline const std::string& month_name(int month, bool brief) {
    const int m = month < 1 ? 1 : month > 12 ? 12 : month;
    return (brief ? facts().months_short : facts().months)
        [static_cast<std::size_t>(m - 1)];
}
inline const std::string& weekday_name(int weekday) {
    return facts().weekdays[static_cast<std::size_t>(((weekday % 7) + 7) % 7)];
}

// A calendar date in the locale's own order. The comma belongs to the
// month-first order alone: "Aug 19, 2026" needs it and "19 Aug 2026"
// doesn't. `year` of 0
// leaves the year out, for a date row inside the current year.
inline std::string date(int year, int month, int day, bool brief) {
    std::string out;
    for (const char piece : facts().date_order) {
        std::string part;
        if (piece == 'y') {
            if (year == 0) continue;
            part = year < 1000 && year > 0
                       ? std::string(static_cast<std::size_t>(4 - std::to_string(year).size()), '0') +
                             std::to_string(year)
                       : std::to_string(year);
        } else if (piece == 'M') {
            part = month_name(month, brief);
        } else if (piece == 'd') {
            part = std::to_string(day);
        } else {
            continue;
        }
        if (!out.empty())
            out += piece == 'y' && facts().date_order.rfind('M', 0) == 0
                       ? ", "
                       : " ";
        out += part;
    }
    return out;
}

// "Tuesday, August 19" -- the weekday leads in every order this app draws,
// because the row it sits on is answering "which day?" and the weekday is
// the part a reader scans for.
inline std::string weekday_date(int weekday, int year, int month, int day) {
    return weekday_name(weekday) + ", " + date(year, month, day, false);
}

// Figures. The digits stay ASCII: a locale whose own digits differ still
// gets its grouping and decimal marks, and the app's mono face carries one
// set of tabular figures rather than several.
inline std::string grouped_digits(std::string_view digits) {
    std::string out;
    for (std::size_t i = 0; i < digits.size(); ++i) {
        if (i > 0 && (digits.size() - i) % 3 == 0) out += facts().grouping;
        out += digits[i];
    }
    return out;
}
inline std::string grouped_integer(std::uint64_t n) {
    return grouped_digits(std::to_string(n));
}
// A plain "1234.50" as printf wrote it, re-marked for the locale. The
// caller decides whether trailing zeros live; this only swaps the marks
// and groups the whole part.
inline std::string remark(std::string_view raw, bool group = true) {
    std::string sign;
    if (!raw.empty() && (raw[0] == '-' || raw[0] == '+')) {
        sign = raw.substr(0, 1);
        raw.remove_prefix(1);
    }
    const std::size_t e = raw.find_first_of("eE");
    const std::string_view body = raw.substr(0, e);
    const std::string tail =
        e == std::string_view::npos ? std::string() : std::string(raw.substr(e));
    const std::size_t dot = body.find('.');
    std::string out = sign + (group ? grouped_digits(body.substr(0, dot))
                                    : std::string(body.substr(0, dot)));
    if (dot != std::string_view::npos)
        out += facts().decimal + std::string(body.substr(dot + 1));
    return out + tail;
}

}  // namespace hanabi::locale_format
