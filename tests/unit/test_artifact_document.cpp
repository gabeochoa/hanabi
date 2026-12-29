#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

#include "../../src/ui/artifact_document.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

namespace ad = hanabi::artifact_document;
using ad::Kind;

static std::string fixture(const char* name) {
    std::ifstream in(std::string("tests/fixtures/artifacts/") + name, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

int main() {
    std::printf("=== test_artifact_document ===\n");

    // The daily pain, exactly as production serves it: a Markdown report
    // declared text/plain, and the same bytes with the type coerced away.
    const std::string report = fixture("report.md");
    CHECK(!report.empty());
    CHECK(ad::from_bytes(report, "text/plain", "report.md").kind == Kind::Markdown);
    CHECK(ad::from_bytes(report, "application/octet-stream", "report.md").kind ==
          Kind::Markdown);
    CHECK(ad::from_bytes(report, "text/plain", "").kind == Kind::Markdown);
    // A log with a hash in it is still a log.
    CHECK(ad::from_bytes("# started\n09:12 warm\n09:13 done\n", "text/plain", "").kind ==
          Kind::Text);

    // Real fixtures, one per kind, mostly under the wrong declared type.
    const auto code = ad::from_bytes(fixture("reconcile.py"), "text/plain", "reconcile.py");
    CHECK(code.kind == Kind::Code && code.language == "Python" && code.language_tag == "PY");
    CHECK(ad::from_bytes(fixture("notes.txt"), "", "notes.txt").kind == Kind::Text);
    CHECK(ad::from_bytes(fixture("page.html"), "application/octet-stream", "page.html").kind ==
          Kind::Web);
    CHECK(ad::from_bytes(fixture("paper.pdf"), "application/octet-stream", "paper.pdf").kind ==
          Kind::Pdf);
    CHECK(ad::from_bytes(fixture("demo.mp4"), "", "demo.mp4").kind == Kind::Video);
    CHECK(ad::from_bytes(fixture("chart.png"), "text/plain", "chart.png").kind == Kind::Image);
    CHECK(ad::from_bytes(fixture("bundle.zip"), "", "bundle.zip").kind == Kind::Archive);
    CHECK(ad::from_bytes(fixture("rows.csv"), "text/plain", "rows.csv").kind == Kind::Csv);

    const auto db = ad::from_bytes(fixture("shadow.db"), "", "shadow.db");
    CHECK(db.kind == Kind::Binary && db.what == "a SQLite database");
    CHECK(!db.hex.empty() && db.hex.front().find("SQLite format 3") != std::string::npos);
    CHECK(db.hex.size() <= ad::kHexBytes / 16);

    // JSON keeps the file's own order, and containers say how much they hold.
    const auto json = ad::from_bytes(fixture("rows.json"), "text/plain", "rows.json");
    CHECK(json.kind == Kind::Json && json.json_root == "7 properties");
    CHECK(json.json.front().key == "run" && json.json.front().value == "\"2026-12-19\"");
    bool rows = false, one = false, empty = false;
    for (const auto& r : json.json) {
        if (r.key == "rows") rows = r.container && r.value == "3 items";
        if (r.value == "1 item" || r.value == "1 property") one = true;
        if (r.key == "notes") empty = r.value == "0 items";
    }
    CHECK(rows && empty);
    const auto single = ad::from_bytes(R"({"only":[1]})", "", "x.json");
    CHECK(single.json_root == "1 property" && single.json.front().value == "1 item");
    (void)one;
    // Folding a container hides its children and nothing after them.
    int rows_at = -1;
    for (int i = 0; i < static_cast<int>(json.json.size()); ++i)
        if (json.json[static_cast<std::size_t>(i)].key == "rows") rows_at = i;
    const auto shown = ad::visible_json(json.json, {rows_at});
    CHECK(shown.size() < json.json.size());
    CHECK(json.json[static_cast<std::size_t>(shown.back())].key == "notes");
    CHECK(json.json[static_cast<std::size_t>(rows_at + 1)].parent == rows_at);

    // JSON that doesn't parse, and a read that stopped at the cap, both draw
    // as the text they are.
    CHECK(ad::from_bytes("{\"a\": ", "", "x.json").kind == Kind::Code);
    CHECK(ad::from_bytes(fixture("rows.json"), "", "rows.json", true).kind == Kind::Code);

    // A notebook is found inside JSON whatever it's called. Outputs are the
    // ones it already holds; HTML and pictures are named, never drawn.
    const auto nb = ad::from_bytes(fixture("analysis.ipynb"), "text/plain", "analysis.txt");
    CHECK(nb.kind == Kind::Notebook && nb.cells.size() == 4 && nb.language == "Python");
    CHECK(nb.cells[0].type == "markdown");
    CHECK(nb.cells[1].execution_count == 1);
    bool text_out = false, html_named = false, png_named = false;
    for (const auto& c : nb.cells)
        for (const auto& o : c.outputs) {
            if (o.text.find("South") != std::string::npos) text_out = true;
            if (o.kind.find("HTML") == 0 && o.text.empty()) html_named = true;
            if (o.kind.find("image/png") == 0 && o.text.empty()) png_named = true;
        }
    CHECK(text_out && html_named && png_named);
    const auto err = ad::from_bytes(
        R"({"nbformat":4,"cells":[{"cell_type":"code","source":"x","outputs":[{"output_type":"error","ename":"ValueError","evalue":"nope","traceback":["\u001b[31mboom\u001b[0m"]}]}]})",
        "", "x.ipynb");
    CHECK(err.cells[0].outputs[0].text.find("ValueError: nope") == 0);
    CHECK(err.cells[0].outputs[0].text.find('\x1B') == std::string::npos);

    const auto decision = ad::from_bytes(fixture("decision.json"), "", "decision.json");
    CHECK(decision.kind == Kind::Decision && decision.decision);
    CHECK(decision.decision->options.size() == 3);
    CHECK(decision.decision->options[0].recommended &&
          decision.decision->options[0].label == "Retry once");
    // Ordinary JSON with a title stays JSON.
    CHECK(ad::from_bytes(R"({"title":"config","options":[1,2]})", "", "x.json").kind ==
          Kind::Json);

    // Pages cut at line boundaries, and a fence is never split by an
    // ordinary cut: the page runs long instead.
    std::string big;
    for (int i = 0; i < 400; ++i) big += "A line of the report, number " + std::to_string(i) + ".\n";
    big += "```python\n";
    std::string fence;
    for (int i = 0; i < 400; ++i) fence += "value = compute(" + std::to_string(i) + ")\n";
    big += fence + "```\n";
    for (int i = 0; i < 400; ++i) big += "After the fence, line " + std::to_string(i) + ".\n";
    const auto pages = ad::paginate(big, true, 4096);
    CHECK(pages.size() > 3);
    std::size_t covered = 0;
    bool fence_whole = false;
    for (const auto& p : pages) {
        CHECK(p.begin == covered);
        CHECK(p.end == big.size() || big[p.end - 1] == '\n');
        covered = p.end;
        const std::string_view page = std::string_view(big).substr(p.begin, p.end - p.begin);
        if (page.find("```python") != std::string_view::npos)
            fence_whole = page.find("value = compute(399)") != std::string_view::npos;
    }
    CHECK(covered == big.size() && fence_whole);
    CHECK(pages[1].first_line == pages[0].lines + 1);

    // Find is literal and case folded, and names the page a match sits on.
    const auto hits = ad::find_literal(big, "AFTER THE FENCE, LINE 399");
    CHECK(hits.size() == 1 && ad::page_of(pages, hits[0]) == static_cast<int>(pages.size()) - 1);
    CHECK(ad::find_literal("a.c aac", "a.c").size() == 1);  // not a pattern
    CHECK(ad::find_literal("aaaa", "aa").size() == 2);

    // Encodings and oddments: UTF-16 is text, CRLF becomes one newline, a
    // stray escape doesn't make a log binary, and an empty file opens.
    std::string utf16 = "\xFF\xFE";
    for (char c : std::string("hello\n")) utf16 += std::string({c, '\0'});
    const auto wide = ad::from_bytes(utf16, "", "x.txt");
    CHECK(wide.kind == Kind::Text && wide.text == "hello\n");
    CHECK(ad::from_bytes("a\r\nb\rc\n", "", "x.txt").text == "a\nb\nc\n");
    CHECK(ad::from_bytes(std::string("ok \x1B[31mred\n") + std::string(400, 'x'), "", "x.log")
              .kind == Kind::Text);
    CHECK(ad::from_bytes("", "", "x.md").what == "an empty file");
    CHECK(ad::from_bytes(std::string("\x00\x01\x02\x03", 4) + std::string(500, '\x01'), "", "x.bin")
              .kind == Kind::Binary);
    CHECK(ad::from_bytes("<svg xmlns=\"http://www.w3.org/2000/svg\"></svg>", "", "x.svg").what ==
          "an SVG image");

    // A Mermaid flowchart, cycle and all: the loop's return line doesn't
    // push the levels down, labels ride their edges, and a family this
    // reader can't draw stays source named as such.
    const auto flow = ad::from_bytes(fixture("reconcile-flow.mmd"), "text/plain",
                                     "reconcile-flow.mmd");
    CHECK(flow.kind == Kind::Diagram && flow.diagram);
    CHECK(flow.diagram->nodes.size() == 6 && flow.diagram->edges.size() == 6);
    CHECK(flow.diagram->levels == 4 && flow.diagram->widest == 2);
    CHECK(flow.diagram->nodes[1].label == "Every account matches?");
    CHECK(flow.diagram->nodes[1].shape == hanabi::file_preview::Shape::Diamond);
    CHECK(flow.diagram->edges[1].label == "yes" && flow.diagram->edges[2].label == "no");
    CHECK(hanabi::file_preview::diagram_summary(*flow.diagram)
              .find("Harvest ledger leads to") != std::string::npos);
    const auto chained = hanabi::file_preview::parse_diagram(
        "graph LR\n A[One] & B((Two)) -->|both| C{Three?} -.-> D\n C --- E\n");
    CHECK(chained && chained->direction == "LR" && chained->nodes.size() == 5);
    CHECK(chained->edges.size() == 4 && chained->edges[0].label == "both");
    CHECK(chained->edges[2].dashed && !chained->edges[3].arrow);
    const auto sequence = hanabi::file_preview::parse_diagram(
        "sequenceDiagram\n participant R as Reader\n R->>A: Release it\n"
        " A-->>R: Two credits held\n A->>A: Recheck\n Note over R: later\n");
    CHECK(sequence && sequence->nodes.size() == 2 && sequence->edges.size() == 3);
    CHECK(sequence->nodes[0].label == "Reader" && sequence->edges[1].dashed);
    CHECK(!sequence->note.empty());
    CHECK(!hanabi::file_preview::parse_diagram("gantt\n title Plan\n"));
    const auto gantt = ad::from_bytes("gantt\n title Plan\n", "", "plan.mmd");
    CHECK(gantt.kind == Kind::Code &&
          gantt.what == "Mermaid source this app can't draw yet");

    // The page's visible words, kept for Find: scripts and styles aren't
    // reading matter, entities decode, and a table stays lines.
    const auto page = ad::from_bytes(fixture("harvest.html"), "application/octet-stream",
                                     "harvest.html");
    CHECK(page.kind == Kind::Web && !page.exit_card());
    CHECK(page.web_text.find("The harvest batch is ready") != std::string::npos);
    CHECK(page.web_text.find("script ran") == std::string::npos);
    CHECK(page.web_text.find("fetch(") == std::string::npos);
    CHECK(page.web_text.find("letter-spacing") == std::string::npos);
    CHECK(ad::find_literal(page.web_text, "rain credit").size() == 5);
    CHECK(hanabi::file_preview::html_text(
              "<p>Fish &amp; chips &#8212; 5 &lt; 6</p><script>never</script>") ==
          "Fish & chips \xe2\x80\x94 5 < 6");
    CHECK(ad::from_bytes(std::string("<html><body>") +
                             std::string(hanabi::file_preview::kHtmlPreviewCap, 'x'),
                         "", "huge.html")
              .exit_card());

    // A font reads out of its own tables, whatever the header called it.
    // Truncated and web fonts aren't claimed.
    std::ifstream font_in("resources/fonts/AtkinsonHyperlegible-Regular.ttf",
                          std::ios::binary);
    const std::string font_bytes((std::istreambuf_iterator<char>(font_in)),
                                 std::istreambuf_iterator<char>());
    const auto font = ad::from_bytes(font_bytes, "application/octet-stream", "face.bin");
    CHECK(font.kind == Kind::Font && font.font);
    CHECK(font.font->family == "Atkinson Hyperlegible" && font.font->style == "Regular");
    CHECK(font.font->glyphs == 367 && font.font->units_per_em == 1000);
    CHECK(!hanabi::file_preview::parse_font(std::string_view(font_bytes).substr(0, 40)));
    CHECK(ad::from_bytes(std::string("wOF2") + std::string(200, '\x01'), "", "x.woff2").what ==
          "a web font this app can't unpack");

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
