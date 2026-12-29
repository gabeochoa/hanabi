#include <cstdio>
#include <string>
#include <vector>

#include "../../src/ui/changed_files.h"
#include "../../src/ui/editor_open.h"

namespace cf = hanabi::changed_files;
namespace ed = hanabi::editor;

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++failures;                                                \
        }                                                              \
    } while (0)

struct E { bool writesWhole; };
struct F { std::string path; std::vector<E> edits; };

int main() {
    std::printf("=== test_changed_files ===\n");
    CHECK(cf::mark_of(F{"a", {{true}}}) == cf::Mark::Written);
    CHECK(cf::mark_of(F{"a", {{true}, {true}}}) == cf::Mark::Written);
    CHECK(cf::mark_of(F{"a", {{false}}}) == cf::Mark::Modified);
    CHECK(cf::mark_of(F{"a", {{true}, {false}}}) == cf::Mark::Modified);
    CHECK(cf::mark_of(F{"a", {}}) == cf::Mark::Modified);
    CHECK(cf::letter(cf::Mark::Written) == 'W' && cf::letter(cf::Mark::Modified) == 'M');
    CHECK(cf::mark_tip(cf::Mark::Written).find("overwrite") != std::string_view::npos);
    CHECK(cf::mark_tip(cf::Mark::Modified) == "Edited in place this session");
    CHECK(cf::group_of("src/worker/retry.rs") == cf::Group::Code);
    CHECK(cf::group_of("src/worker/retry_test.rs") == cf::Group::Tests);
    CHECK(cf::group_of("tests/unit/test_x.cpp") == cf::Group::Tests);
    CHECK(cf::group_of("docs/api-parity.md") == cf::Group::Docs);
    CHECK(cf::group_of("README") == cf::Group::Docs);
    CHECK(cf::group_of("notes.txt") == cf::Group::Docs);
    CHECK(cf::group_of("src/Testimony.h") == cf::Group::Code);
    CHECK(cf::common_prefix({"src/a/x.rs", "src/a/y.rs"}) == "src/a/");
    CHECK(cf::common_prefix({"src/a/x.rs", "src/b/y.rs"}) == "src/");
    CHECK(cf::common_prefix({"a.rs", "b.rs"}).empty());
    CHECK(cf::common_prefix({"only.rs"}).empty());
    std::vector<F> files{{"src/w/test_x.rs", {{false}}}, {"src/w/dir/z.rs", {{true}}},
                         {"src/w/a.rs", {{false}}}, {"src/w/README.md", {{true}}}};
    const auto rows = cf::rows(files);
    CHECK(rows.size() == 4);
    CHECK(rows[0].group == cf::Group::Docs && rows[0].shown == "README.md" && rows[0].mark == cf::Mark::Written);
    CHECK(rows[1].group == cf::Group::Code && rows[1].shown == "a.rs");
    CHECK(rows[2].group == cf::Group::Code && rows[2].shown == "dir/z.rs");
    CHECK(rows[3].group == cf::Group::Tests && rows[3].shown == "test_x.rs");
    CHECK(rows[2].index == 1);
    // The editor handover: which file qualifies, and what each kind
    // of editor receives. Detection itself isn't asserted here -- it
    // answers for the Mac running the test, so the UI script narrows
    // it and the plans below carry the logic.
    CHECK(ed::verified_line("a\nb\n  const share = 1;\nd\n",
                            "  const share = 1;\n") == 3);
    // A same-named checkout that never saw the change doesn't qualify,
    // and neither does one where the change has since been undone.
    CHECK(!ed::verified_line("a\nb\nc\n", "B\n"));
    // A deletion can't verify anything: the old text is missing from
    // every file that never held it, too.
    CHECK(!ed::verified_line("a\nc\n", ""));
    CHECK(ed::line_of("one\ntwo\nthree", "three") == 3);
    CHECK(!ed::local_line("relative/path.ts", {"b"}));
    CHECK(!ed::local_line("/tmp/hanabi-editor-test-missing.ts", {"b"}));
    CHECK(!ed::local_line("/tmp", {"b"}));  // a directory isn't a file

    const ed::Editor code{"vscode", "Visual Studio Code", "/Apps/Code.app",
                          "/Apps/Code.app/bin/code", ed::How::Goto};
    const auto gotoPlan = ed::plan_for(code, "/tmp/orchard/irrigate.ts", 14);
    CHECK(gotoPlan.kind == ed::Plan::Kind::Argv);
    CHECK(gotoPlan.argv.size() == 3 && gotoPlan.argv[1] == "-g" &&
          gotoPlan.argv[2] == "/tmp/orchard/irrigate.ts:14");
    const ed::Editor mate{"textmate", "TextMate", "/Apps/Mate.app",
                          "/Apps/Mate.app/mate", ed::How::LineFlag};
    const std::vector<std::string> mateArgv{"/Apps/Mate.app/mate", "-l", "3",
                                            "/a.ts"};
    CHECK(ed::plan_for(mate, "/a.ts", 3).argv == mateArgv);
    const ed::Editor xcode{"xcode", "Xcode", "/Apps/Xcode.app", "/usr/bin/xed",
                           ed::How::XcodeLine};
    CHECK(ed::plan_for(xcode, "/a.swift", 9).argv[1] == "--line");
    const ed::Editor vim{"vim", "Vim", "", "/usr/bin/vim", ed::How::Terminal};
    const auto vimPlan = ed::plan_for(vim, "/tmp/my orchard/it's.ts", 14);
    CHECK(vimPlan.kind == ed::Plan::Kind::Terminal);
    // The space and the quote survive as one argument.
    CHECK(vimPlan.command ==
          "exec '/usr/bin/vim' '+14' '/tmp/my orchard/it'\\''s.ts'");
    const ed::Editor notes{"textedit", "TextEdit", "/System/TextEdit.app", "",
                           ed::How::FileOnly};
    const auto notesPlan = ed::plan_for(notes, "/a.txt", 14);
    CHECK(notesPlan.kind == ed::Plan::Kind::App && notesPlan.app == "/System/TextEdit.app");
    CHECK(!ed::takes_a_line(notes.how) && ed::takes_a_line(vim.how));
    CHECK(ed::plan_for(vim, "/a.ts", 0).command.find("'+1'") != std::string::npos);

    // The favourite: remembered while it's here, first found when it
    // isn't, and nothing when the Mac has no editor at all.
    const std::vector<ed::Editor> found{code, vim, notes};
    CHECK(ed::favourite(found, "vim")->id == "vim");
    CHECK(ed::favourite(found, "zed")->id == "vscode");
    CHECK(ed::favourite(found, "")->id == "vscode");
    CHECK(ed::favourite({}, "vim") == nullptr);
    // No catalog entry is half-described, and ids don't repeat.
    for (const auto& k : ed::kKnown) {
        CHECK(!k.id.empty() && !k.label.empty());
        CHECK(!k.bundle_id.empty() || !k.helper.empty());
        int seen = 0;
        for (const auto& other : ed::kKnown) seen += other.id == k.id;
        CHECK(seen == 1);
    }
    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
