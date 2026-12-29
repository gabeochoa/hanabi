#include <cstdio>
#include <string>

#include "../../src/ui/diff_view.h"

namespace ud = hanabi::unified_diff;
namespace dv = hanabi::diff_view;

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++failures;                                                \
        }                                                              \
    } while (0)

int main() {
    std::printf("=== test_unified_diff ===\n");
    const std::string one =
        "--- a/src/retry.rs\n+++ b/src/retry.rs\n@@ -1,3 +1,4 @@\n fn a() {}\n-let x = 1;\n+let x = 2;\n+let y = 3;\n";
    CHECK(ud::looks_like(one));
    const auto p = ud::parse(one);
    CHECK(p.ok && p.files.size() == 1);
    CHECK(p.files[0].old_path == "src/retry.rs" && p.files[0].new_path == "src/retry.rs");
    CHECK(p.title() == "src/retry.rs");
    CHECK(p.additions == 2 && p.deletions == 1);
    CHECK(p.lines.size() == 7);
    CHECK(p.lines[0].kind == ud::Kind::Header && p.lines[2].kind == ud::Kind::Hunk);
    CHECK(p.lines[3].kind == ud::Kind::Context && p.lines[4].kind == ud::Kind::Removed && p.lines[5].kind == ud::Kind::Added);
    CHECK(ud::counts(p.additions, p.deletions) == "+2 \xe2\x88\x92" "1");

    const std::string two =
        "diff --git a/x b/x\n--- a/x\n+++ b/x\n@@ -1 +1 @@\n-a\n+b\n--- /dev/null\n+++ b/new.txt\n@@ -0,0 +1 @@\n+hello\n";
    const auto q = ud::parse(two);
    CHECK(q.ok && q.files.size() == 2);
    CHECK(q.title() == "2 files");
    CHECK(q.files[1].title() == "new.txt");
    CHECK(q.lines[0].kind == ud::Kind::Marker);
    CHECK(q.additions == 2 && q.deletions == 1);

    const std::string plain = "fn a() {}\nlet x = 1;\n";
    CHECK(!ud::looks_like(plain));
    CHECK(!ud::parse(plain).ok);
    const std::string hunkOnly = "@@ -1 +1 @@\n-a\n+b\n";
    CHECK(!ud::looks_like(hunkOnly));
    const std::string noHunk = "--- a\n+++ b\n-a\n+b\n";
    CHECK(!ud::looks_like(noHunk));
    const std::string pathOnly = "--- a/x\n+++ b/x\n@@ -1 +1 @@\n";
    CHECK(ud::parse(pathOnly).title() == "x");
    CHECK(ud::is_lang("diff") && ud::is_lang("patch") && !ud::is_lang("rust"));
    CHECK(ud::is_lang("DIFF") && ud::is_lang("Patch") && !ud::is_lang("RUST"));
    CHECK(ud::strip_path_prefix("b/src/a.rs\t2026-01-01") == "src/a.rs");
    // Line numbers come from the hunk header, per side.
    const auto numbered = ud::parse(
        "--- a/x\n+++ b/x\n@@ -12,3 +14,4 @@ fn x()\n a\n-b\n+c\n+d\n e\n"
        "@@ -40 +42 @@\n-f\n+g\n");
    CHECK(numbered.lines[3].old_no == 12 && numbered.lines[3].new_no == 14);
    CHECK(numbered.lines[4].old_no == 13 && numbered.lines[4].new_no == 0);
    CHECK(numbered.lines[5].new_no == 15 && numbered.lines[6].new_no == 16);
    CHECK(numbered.lines[7].old_no == 14 && numbered.lines[7].new_no == 17);
    CHECK(numbered.lines[9].old_no == 40 && numbered.lines[10].new_no == 42);
    CHECK(ud::hunk_starts("@@ lines 10") == std::pair(0, 0));

    // A formatter reindented the block and three lines really changed.
    // Hiding whitespace folds the rest into context, in its new shape,
    // with both numbers; counts then describe what's drawn.
    const auto refactor = ud::parse(
        "--- a/r.cpp\n+++ b/r.cpp\n@@ -5,9 +5,10 @@\n void r() {\n"
        "-  const int attempts   = batch.attempts();\n"
        "-  const auto ceiling   = seconds(30);\n"
        "-  if (age > ceiling) {\n"
        "-    return give_up(batch.id());\n"
        "-  }\n"
        "-  const bool legacy    = batch.version() < 3;\n"
        "-  log_retry(batch.id(), attempts+1);\n"
        "+    const int attempts = batch.attempts();\n"
        "+    const auto ceiling = seconds(45);\n"
        "+    if (age > ceiling) {\n"
        "+        return give_up(batch.id());\n"
        "+    }\n"
        "+    metrics::count(\"retry.scheduled\", batch.kind());\n"
        "+    metrics::gauge(\"retry.delay\", delay.count());\n"
        "+    log_retry(batch.id(), attempts + 1);\n"
        " }\n");
    const auto kept = dv::filter(refactor.lines, false);
    CHECK(kept.hidden == 0 && kept.additions == 8 && kept.deletions == 7);
    const auto hidden = dv::filter(refactor.lines, true);
    CHECK(hidden.hidden == 5);
    CHECK(hidden.additions == 3 && hidden.deletions == 2);
    CHECK(hidden.lines[4].kind == ud::Kind::Context);
    CHECK(hidden.lines[4].text == "     const int attempts = batch.attempts();");
    CHECK(hidden.lines[4].old_no == 6 && hidden.lines[4].new_no == 6);
    // The context line after a deletion and two insertions carries the
    // numbers of both files, not one file's number twice.
    CHECK(hidden.lines.back().old_no == 13 && hidden.lines.back().new_no == 14);

    // Split pairing: an insertion in the middle costs blank rows, and
    // the lines under it still sit beside themselves. Zipping the sides
    // would pair the log line with a metrics line here.
    const auto rows = dv::pair(hidden.lines);
    CHECK(rows[0].full && rows[2].full);  // file headers and hunk span
    const auto& ceiling = rows[5];
    CHECK(ceiling.has_left && ceiling.has_right);
    CHECK(ceiling.left.text.find("seconds(30)") != std::string::npos);
    CHECK(ceiling.right.text.find("seconds(45)") != std::string::npos);
    int blanksLeft = 0, blanksRight = 0;
    bool logPaired = false, legacyAlone = false;
    for (const auto& r : rows) {
        if (!r.full && !r.has_left) ++blanksLeft;
        if (!r.full && !r.has_right) ++blanksRight;
        if (r.has_left && r.left.text.find("log_retry") != std::string::npos)
            logPaired = r.has_right && r.right.text.find("log_retry") != std::string::npos;
        if (r.has_left && r.left.text.find("legacy") != std::string::npos)
            legacyAlone = !r.has_right;
    }
    CHECK(blanksLeft == 2 && blanksRight == 1);
    CHECK(logPaired && legacyAlone);

    // With whitespace shown, the reindented lines pair with themselves
    // too, braces included, instead of pairing by position alone.
    const auto shownRows = dv::pair(kept.lines);
    bool bracePaired = false;
    for (const auto& r : shownRows)
        if (r.has_left && r.left.text == "-  }")
            bracePaired = r.has_right && r.right.text == "+    }";
    CHECK(bracePaired);

    // Unrelated lines don't pretend to be a rewrite of each other.
    const auto unrelated = dv::pair(ud::parse(
        "--- a/x\n+++ b/x\n@@ -1,2 +1,2 @@\n"
        "-import the whole ledger from disk\n"
        "+schedule a reminder for tuesday\n").lines);
    CHECK(unrelated.size() == 5);
    CHECK(unrelated[3].has_left && !unrelated[3].has_right);
    CHECK(!unrelated[4].has_left && unrelated[4].has_right);

    // Wrapping: the taller side sets the row's height, the shorter side
    // keeps its band underneath, and the next change starts together.
    const auto wrapped = dv::visual_split(
        ud::parse("--- a/x\n+++ b/x\n@@ -1,2 +1,2 @@\n"
                  "-const auto delay = base;\n"
                  "-log_retry(id);\n"
                  "+const auto delay = std::min(base + jitter_for(batch, attempts), ceiling - age);\n"
                  "+log_retry(id, delay);\n").lines,
        24, 60, true);
    // 2 headers + hunk, then the delay row wraps on the right only.
    std::size_t logAt = 0;
    for (std::size_t i = 0; i < wrapped.size(); ++i)
        if (wrapped[i].left.text.find("log_retry") != std::string::npos) logAt = i;
    CHECK(logAt > 4);
    CHECK(wrapped[logAt].right.text.find("log_retry") != std::string::npos);
    CHECK(wrapped[logAt - 1].left.present && wrapped[logAt - 1].left.text.empty());
    CHECK(wrapped[3].left.number == 1 && wrapped[4].left.number == 0);
    const auto unwrapped = dv::visual_split(hidden.lines, 24, 60, false);
    CHECK(unwrapped.size() == rows.size());

    // Only-changes runs and context runs stay whole; a new file has no
    // left side at all.
    const auto created = dv::pair(ud::parse(
        "--- /dev/null\n+++ b/new.txt\n@@ -0,0 +1,2 @@\n+one\n+two\n").lines);
    CHECK(created.size() == 5);
    CHECK(!created[3].has_left && created[3].right.new_no == 1);
    const auto same = dv::filter(ud::parse(
        "--- a/x\n+++ b/x\n@@ -1,2 +1,2 @@\n-  a = 1;\n+    a=1;\n").lines, true);
    CHECK(same.hidden == 1 && same.additions == 0 && same.deletions == 0);

    // A screen reader hears the direction as a word, without the sign
    // it may not speak, and with the number the patch knows. Indent
    // stays, because it's part of the code.
    CHECK(dv::spoken(numbered.lines[4]) == "Removed line 13: b");
    CHECK(dv::spoken(numbered.lines[5]) == "Added line 15: c");
    CHECK(dv::spoken(numbered.lines[3]) == "Line 14, was line 12: a");
    CHECK(dv::spoken(numbered.lines[7]) == "Line 17, was line 14: e");
    CHECK(dv::spoken(ud::Line{ud::Kind::Added, "+    return 2;", 0, 18}) ==
          "Added line 18:     return 2;");
    // A snippet a panel re-diffed has no file numbers, and none are
    // invented for it.
    CHECK(dv::spoken(ud::Line{ud::Kind::Removed, "-  return delta;"}) ==
          "Removed:   return delta;");
    CHECK(dv::spoken(ud::Line{ud::Kind::Context, "   return delta;"}) ==
          "  return delta;");
    CHECK(dv::spoken(ud::Line{ud::Kind::Added, "+", 0, 9}) ==
          "Added line 9: blank line");
    CHECK(dv::spoken(ud::Line{ud::Kind::Context, "   ", 9, 9}) ==
          "Line 9: blank line");
    // The hunk says where the change sits, and keeps the function the
    // patch named. A panel's own range header only loses its markers.
    CHECK(dv::spoken(numbered.lines[2]) ==
          "Hunk, old line 12, new line 14: fn x()");
    CHECK(dv::spoken(ud::Line{ud::Kind::Hunk, "@@ -0,0 +1,2 @@"}) ==
          "Hunk, new line 1");
    CHECK(dv::spoken(ud::Line{ud::Kind::Hunk,
                              "@@ lines 10\xe2\x80\x93" "12 @@"}) ==
          "lines 10\xe2\x80\x93" "12");
    CHECK(dv::spoken(ud::Line{ud::Kind::Hunk, "@@ worker/sync.rs"}) ==
          "worker/sync.rs");
    // One heading a file, from its new side: a card holding several
    // files has to say where each one starts.
    CHECK(dv::spoken(numbered.lines[0]).empty());
    CHECK(dv::spoken(numbered.lines[1]) == "x");
    CHECK(dv::spoken(q.lines[0]).empty());
    CHECK(dv::spoken(ud::Line{ud::Kind::Header, "+++ /dev/null"}) ==
          "Deleted file");
    CHECK(dv::spoken(ud::Line{ud::Kind::Context,
                              "\\ No newline at end of file"}) ==
          "No newline at end of file");

    // One logical line is heard once, whole, however it wrapped: the
    // first piece carries it and the continuations stay silent. Split
    // view draws a context line on both sides, and only one copy
    // speaks.
    int delayHeard = 0;
    for (const auto& r : wrapped)
        for (const auto* cell : {&r.left, &r.right})
            if (cell->spoken.find("const auto delay") != std::string::npos)
                ++delayHeard;
    CHECK(delayHeard == 2);  // the removed line and the added one
    CHECK(wrapped[3].right.spoken ==
          "Added line 1: const auto delay = std::min(base + "
          "jitter_for(batch, attempts), ceiling - age);");
    CHECK(wrapped[4].right.spoken.empty());
    const auto splitContext = dv::visual_split(hidden.lines, 60, 60, true);
    int namespaceHeard = 0, hunksHeard = 0, headersHeard = 0;
    for (const auto& r : splitContext)
        for (const auto* cell : {&r.left, &r.right}) {
            if (cell->spoken.find("void r()") != std::string::npos)
                ++namespaceHeard;
            if (cell->spoken.rfind("Hunk", 0) == 0) ++hunksHeard;
            if (cell->kind == ud::Kind::Header && !cell->spoken.empty())
                ++headersHeard;
        }
    CHECK(namespaceHeard == 1);
    CHECK(hunksHeard == 1);
    CHECK(headersHeard == 1);  // the new side, once

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
