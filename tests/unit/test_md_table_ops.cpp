#include <cmath>
#include <cstdio>
#include <string>

#include "../../src/ui/md_table_ops.h"

namespace mt = hanabi::md_table_ops;

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++failures;                                                \
        }                                                              \
    } while (0)

int main() {
    std::printf("=== test_md_table_ops ===\n");
    CHECK(mt::cap_rows(0, false).shown == 0 && mt::cap_rows(0, false).hidden == 0);
    CHECK(mt::cap_rows(10, false).shown == 10 && mt::cap_rows(10, false).hidden == 0);
    CHECK(mt::cap_rows(51, false).shown == 51 && mt::cap_rows(51, false).hidden == 0);
    CHECK(mt::cap_rows(52, false).shown == 51 && mt::cap_rows(52, false).hidden == 1);
    CHECK(mt::cap_rows(61, false).shown == 51 && mt::cap_rows(61, false).hidden == 10);
    CHECK(mt::cap_rows(121, true).shown == 121 && mt::cap_rows(121, true).hidden == 0);
    CHECK(mt::cap_rows(7, false, 3).shown == 4 && mt::cap_rows(7, false, 3).hidden == 3);
    CHECK(mt::more_rows_label(1) == "1 more row" && mt::more_rows_label(70) == "70 more rows");
    const mt::Rows rows{{"Name", "Count"}, {"a|b", "1"}, {"c", ""}};
    CHECK(mt::to_markdown(rows) == "| Name | Count |\n| --- | --- |\n| a\\|b | 1 |\n| c |  |\n");
    CHECK(mt::to_tsv(rows) == "Name\tCount\na|b\t1\nc\t\n");
    CHECK(mt::to_markdown({}).empty() && mt::to_tsv({}).empty());
    {
        // The HTML form is a table, and a cell can't become markup.
        const std::string html = mt::to_html(
            {{"Check", "Count"}, {"<b>a & b</b>", "3"}, {"short"}});
        CHECK(html.starts_with("<table "));
        CHECK(html.find("<thead><tr><th ") != std::string::npos);
        CHECK(html.find(">Check</th>") != std::string::npos);
        CHECK(html.find("&lt;b&gt;a &amp; b&lt;/b&gt;") != std::string::npos);
        CHECK(html.find("<b>") == std::string::npos);
        // A ragged row pads to the table's width rather than ending early.
        CHECK(html.find(">short</td><td ") != std::string::npos);
        CHECK(mt::to_html({}).empty() && mt::to_html({{}}).empty());
    }
    CHECK(std::fabs(mt::natural_width(rows, 6.0f, 16.0f) - (4 * 6.0f + 16.0f + 5 * 6.0f + 16.0f)) < 0.01f);
    {
        const mt::Rows r{{"N","V"},{"b","10"},{"a","2"},{"c",""}};
        CHECK(mt::sorted_rows(r,1,true) == std::vector<std::size_t>({2,1,3}));
        CHECK(mt::sorted_rows(r,1,false) == std::vector<std::size_t>({1,2,3}));
        CHECK(mt::sorted_rows(r,0,true) == std::vector<std::size_t>({2,1,3}));
    }
    {
        // The key carried the row count, so a table renamed itself with
        // every row that arrived and the reader's sort went with the name.
        const mt::Rows two{{"Check", "Count"}, {"a", "1"}};
        const mt::Rows three{{"Check", "Count"}, {"a", "1"}, {"b", "2"}};
        CHECK(mt::table_key(two, 0) == mt::table_key(three, 0));
        CHECK(mt::table_key(two, 0) != mt::table_key(two, 1));
        const mt::Rows other{{"Check", "Status"}, {"a", "1"}};
        CHECK(mt::table_key(two, 0) != mt::table_key(other, 0));
    }
    {
        // Every cell has to be a separator cell. The old reading took any
        // line of pipes, dashes and colons with a dash in it.
        CHECK(mt::is_separator("| --- | :---: | ---: |"));
        CHECK(mt::is_separator("|-|-|"));
        CHECK(!mt::is_separator("|||-"));
        CHECK(!mt::is_separator("| - | : |"));
        CHECK(!mt::is_separator("| -x | - |"));
        CHECK(!mt::is_separator("| Check | Count |"));
        CHECK(!mt::is_separator("---"));
    }
    {
        // A wrapped header grows by its line, and a body row by its own.
        CHECK(mt::row_height(1, true) == 27.0f);
        CHECK(mt::row_height(2, true) == 42.0f);
        CHECK(mt::row_height(1, false) == 24.0f);
        CHECK(mt::row_height(3, false) == 56.0f);
        CHECK(mt::row_height(0, true) == 27.0f);
    }
    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
