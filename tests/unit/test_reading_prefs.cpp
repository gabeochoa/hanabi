// The reading preferences a screenshot can show but only arithmetic can
// hold: Reduce Motion suppressing a panel outright rather than shortening
// it, a clock the reader pinned over the machine's, and dates and figures
// that follow the locale they were given. The German facts here are the
// platform's own answers for de_DE, written down so this test doesn't
// need a German machine; test_native_extras holds the platform to them.

#include <cstdio>
#include <ctime>
#include <string>

#include "../../src/api/element_time.h"
#include "../../src/ui/element_formats.h"
#include "../../src/ui/snooze_presets.h"
#include "../../src/util/format.h"
#include "../../src/util/reading_prefs.h"

namespace lf = hanabi::locale_format;
namespace pa = hanabi::panel_animation;

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++failures;                                                \
        }                                                              \
    } while (0)
#define CHECK_IS(got, want)                                            \
    do {                                                               \
        const std::string g_ = (got);                                  \
        if (g_ != (want)) {                                            \
            std::printf("  FAIL: %s is '%s', want '%s' (line %d)\n",   \
                        #got, g_.c_str(), want, __LINE__);             \
            ++failures;                                                \
        }                                                              \
    } while (0)

static lf::Facts german() {
    lf::Facts f;
    f.identifier = "de_DE";
    f.decimal = ",";
    f.grouping = ".";
    f.hour24 = true;
    f.am = "AM";
    f.pm = "PM";
    f.date_order = "dMy";
    f.months = {"Januar", "Februar", "März", "April", "Mai", "Juni",
                "Juli", "August", "September", "Oktober", "November",
                "Dezember"};
    f.months_short = {"Jan", "Feb", "Mär", "Apr", "Mai", "Jun",
                      "Jul", "Aug", "Sep", "Okt", "Nov", "Dez"};
    f.weekdays = {"Sonntag", "Montag", "Dienstag", "Mittwoch",
                  "Donnerstag", "Freitag", "Samstag"};
    return f;
}

int main() {
    std::printf("=== test_reading_prefs ===\n");

    // Panels. The default is the fold the app shipped, a hand-edited file
    // is held to the range, and Reduce Motion is zero at every stored
    // number -- including the one a reader picked before turning it on.
    CHECK(pa::kDefaultMs == 180 && pa::kMinMs == 0 && pa::kMaxMs == 400);
    CHECK(pa::clamp_ms(-50) == 0 && pa::clamp_ms(9999) == 400);
    CHECK(pa::effective_ms(180, false) == 180);
    CHECK(pa::effective_ms(0, false) == 0);
    CHECK(pa::effective_ms(400, true) == 0);
    CHECK(pa::effective_ms(180, true) == 0);
    CHECK(pa::effective_seconds(400, true) == 0.0);
    CHECK(pa::effective_seconds(250, false) == 0.25);
    // The stored choice itself isn't the suppression's to rewrite.
    CHECK(pa::effective_ms(400, false) == 400);

    // The defaults print exactly what the app printed before a locale
    // reached it, so an en_US reader sees nothing move.
    lf::install_facts(lf::Facts{});
    lf::set_choice(lf::TimeFormat::Locale);
    CHECK_IS(lf::clock(15, 44), "3:44 PM");
    CHECK_IS(lf::clock(0, 5), "12:05 AM");
    CHECK_IS(lf::clock(12, 0), "12:00 PM");
    CHECK_IS(lf::date(2026, 8, 19, true), "Aug 19, 2026");
    CHECK_IS(lf::date(0, 8, 19, false), "August 19");
    CHECK_IS(lf::weekday_date(1, 0, 8, 19), "Monday, August 19");
    CHECK_IS(lf::remark("1234.50"), "1,234.50");
    CHECK_IS(fmtutil::compact_count(4200), "4.2k");

    // A pinned clock overrules the machine in both directions.
    lf::set_choice(lf::TimeFormat::TwentyFour);
    CHECK_IS(lf::clock(15, 44), "15:44");
    CHECK_IS(lf::clock(9, 5, 7), "09:05:07");
    lf::set_choice(lf::TimeFormat::Twelve);
    CHECK_IS(lf::clock(15, 44), "3:44 PM");

    // German facts: the date turns around, the months are German, the
    // figures swap their marks, and the locale's own clock runs to 24.
    lf::install_facts(german());
    lf::set_choice(lf::TimeFormat::Locale);
    CHECK(lf::hour24());
    CHECK_IS(lf::clock(15, 44), "15:44");
    CHECK_IS(lf::date(2026, 8, 19, true), "19 Aug 2026");
    CHECK_IS(lf::date(2026, 3, 4, false), "4 März 2026");
    CHECK_IS(lf::weekday_date(3, 0, 8, 19), "Mittwoch, 19 August");
    CHECK_IS(lf::remark("1234567.50"), "1.234.567,50");
    CHECK_IS(lf::grouped_integer(4812), "4.812");
    CHECK_IS(fmtutil::compact_count(4200), "4,2k");
    CHECK_IS(hanabi::element_formats::grouped(1234.5, 2), "1.234,5");
    // ... and the reader can still pin 12 hours over a 24-hour locale.
    lf::set_choice(lf::TimeFormat::Twelve);
    CHECK_IS(lf::clock(15, 44), "3:44 PM");
    lf::set_choice(lf::TimeFormat::Locale);

    // A year-first locale keeps its order without inventing a comma.
    {
        lf::Facts f = german();
        f.date_order = "yMd";
        lf::install_facts(f);
        CHECK_IS(lf::date(2026, 8, 19, true), "2026 Aug 19");
        lf::install_facts(german());
    }

    // Half-answered facts keep the defaults for the pieces nobody named,
    // rather than printing empty months.
    {
        lf::Facts f;
        f.identifier = "xx";
        f.months.fill("");
        f.months_short.fill("");
        f.weekdays.fill("");
        f.decimal.clear();
        f.date_order = "?";
        lf::install_facts(f);
        CHECK_IS(lf::date(2026, 8, 19, true), "Aug 19, 2026");
        lf::install_facts(german());
    }

    // The surfaces, not just the helpers: a message footer, a date row, a
    // card's time token and a snooze all read the same clock.
    {
        std::tm tm{};
        tm.tm_year = 2026 - 1900;
        tm.tm_mon = 7;
        tm.tm_mday = 19;
        tm.tm_hour = 15;
        tm.tm_min = 44;
        tm.tm_isdst = -1;
        const std::int64_t at = static_cast<std::int64_t>(std::mktime(&tm));
        const std::int64_t later = at + 10 * 86400;
        CHECK_IS(fmtutil::clock_time(at), "15:44");
        CHECK_IS(fmtutil::footer_time(at, later), "19 Aug 2026 at 15:44");
        CHECK(fmtutil::day_label(at, later).find("19 August") !=
              std::string::npos);
        const auto token = api::elements::time::parse_instant(
            std::to_string(at));
        CHECK(token.has_value());
        if (token) {
            CHECK_IS(api::elements::time::format_instant(*token, "time", later),
                     "15:44");
            CHECK_IS(api::elements::time::format_instant(*token, "date_short",
                                                          later),
                     "19 Aug 2026");
            // date_num asked for ISO by name and keeps it.
            CHECK_IS(api::elements::time::format_instant(*token, "date_num",
                                                          later),
                     "2026-08-19");
        }
        CHECK_IS(hanabi::snooze_presets::due_text(at, at - 3600), "15:44");
        lf::set_choice(lf::TimeFormat::Twelve);
        CHECK_IS(fmtutil::footer_time(at, later), "19 Aug 2026 at 3:44 PM");
        lf::set_choice(lf::TimeFormat::Locale);
    }

    if (failures == 0) {
        std::puts("reading prefs: PASS");
        return 0;
    }
    std::printf("reading prefs: %d failure(s)\n", failures);
    return 1;
}
