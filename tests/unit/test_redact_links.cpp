// The redactor used to mask every token-ish run >= 32 characters, and `/`
// `.` `-` `_` counted as token characters — so the `//host/path…` run
// inside an ordinary https URL crossed the threshold, the mask landed in
// the middle of the address, and the markdown link parser no longer saw a
// link: `[label](https://…•••[redacted])` rendered as literal text (the
// reference's recording). The redactor now masks only credential shapes
// and treats link structure as sacred.
//
// Every case below is RED on the pre-fix bytes (the link assertions fail:
// no link is found, or the URL carries the mask) and GREEN with the fix.
// Secret cases are fake/example values throughout, and prose-adjacent
// near-misses stay verbatim to prove the fix is narrow.

#include <cstdio>
#include <string>
#include <vector>

#include "../../src/ecs/redact_secrets.h"
#include "../../src/ui/md_spans.h"

static int g_failures = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);     \
            ++g_failures;                                               \
        }                                                               \
    } while (0)

namespace md = hanabi::md;
using hanabi::redact::redact_secrets;

static const md::Palette kPalette{
    afterhours::Color{230, 230, 230, 255},
    afterhours::Color{120, 200, 255, 255},
    afterhours::Color{255, 255, 255, 255},
};

// The render path is redact-then-linkify (display_source feeds
// md_to_spans), so a "renders as a clickable link" assertion is: redact,
// then inline_spans must report exactly the label as visible with the full
// URL bound.
static md::Spans rendered(const std::string& line) {
    return md::inline_spans(redact_secrets(line), kPalette);
}

static const std::string kPr =
    "https://github.com/example-org/example-repo/pull/689";
static const std::string kLong =
    "https://example.com/getting-started/installation-guide";

static void test_links_survive_redaction_byte_for_byte() {
    std::printf("-- links survive redaction byte for byte\n");
    // Prose.
    CHECK(redact_secrets("see [#689](" + kPr + ") for details") ==
          "see [#689](" + kPr + ") for details");
    CHECK(redact_secrets("see [the docs](" + kLong + ") now") ==
          "see [the docs](" + kLong + ") now");
    // A list item.
    CHECK(redact_secrets("- [item](" + kLong + "/extra/path/segment) in a list") ==
          "- [item](" + kLong + "/extra/path/segment) in a list");
    // A heading.
    CHECK(redact_secrets("## Notes [the plan](" + kLong + ")") ==
          "## Notes [the plan](" + kLong + ")");
    // A table cell.
    CHECK(redact_secrets("| [#689](" + kPr + ") | open |") ==
          "| [#689](" + kPr + ") | open |");
    // A label containing brackets.
    CHECK(redact_secrets("[a [bracketed] label](" + kLong + "/x/y/z)") ==
          "[a [bracketed] label](" + kLong + "/x/y/z)");
    // A bare https URL.
    CHECK(redact_secrets("bare " + kPr + " link") == "bare " + kPr + " link");
    CHECK(redact_secrets("bare " + kLong + "/a/b/c link") ==
          "bare " + kLong + "/a/b/c link");
    // A URL with query params.
    CHECK(redact_secrets("try " + kLong + "?q=hello+world&page=2 done") ==
          "try " + kLong + "?q=hello+world&page=2 done");
    // An autolink and an image keep their addresses.
    CHECK(redact_secrets("see <" + kLong + "/a/b/c> here") ==
          "see <" + kLong + "/a/b/c> here");
    CHECK(redact_secrets("![screenshot](" + kLong + "/shot.png)") ==
          "![screenshot](" + kLong + "/shot.png)");
}

static void test_redacted_text_still_renders_clickable_links() {
    std::printf("-- redacted text still renders clickable links\n");
    // #689 inside a table cell: visible label "#689", full URL bound.
    const md::Spans cell = rendered("| [#689](" + kPr + ") | open |");
    CHECK(cell.links.size() == 1);
    if (cell.links.size() == 1) {
        CHECK(cell.links[0].url == kPr);
        CHECK(cell.visible.substr(cell.links[0].off, cell.links[0].len) ==
              "#689");
    }
    // A label containing brackets.
    const md::Spans brackets =
        rendered("[a [bracketed] label](" + kLong + "/x/y/z)");
    CHECK(brackets.links.size() == 1);
    if (brackets.links.size() == 1) {
        CHECK(brackets.links[0].url == kLong + "/x/y/z");
        CHECK(brackets.visible.substr(brackets.links[0].off,
                                      brackets.links[0].len) ==
              "a [bracketed] label");
    }
    // A bare https URL linkifies with its full address.
    const md::Spans bare = rendered("bare " + kLong + "/a/b/c link");
    CHECK(bare.links.size() == 1);
    if (bare.links.size() == 1) CHECK(bare.links[0].url == kLong + "/a/b/c");
    // A URL with query params linkifies with params intact.
    const md::Spans query =
        rendered("try " + kLong + "?q=hello+world&page=2 done");
    CHECK(query.links.size() == 1);
    if (query.links.size() == 1)
        CHECK(query.links[0].url == kLong + "?q=hello+world&page=2");
    // Prose, a list row and a table row in one message: three links.
    const std::string msg =
        "see [#689](" + kPr + ") for details\n"
        "- [the docs](" + kLong + ")\n"
        "| [#689](" + kPr + ") | open |";
    const std::string redacted = redact_secrets(msg);
    size_t found = 0;
    size_t at = 0;
    while (at <= redacted.size()) {
        const size_t nl = redacted.find('\n', at);
        const std::string line =
            redacted.substr(at, nl == std::string::npos ? std::string::npos
                                                        : nl - at);
        // Table cells render per cell; the cell holding the link must
        // linkify on its own.
        if (!line.empty() && line.front() == '|') {
            const size_t a = line.find("[#689]");
            CHECK(a != std::string::npos);
            if (a != std::string::npos) {
                const size_t b = line.find('|', a);
                const md::Spans cs = md::inline_spans(
                    line.substr(a, b == std::string::npos ? std::string::npos
                                                          : b - a),
                    kPalette);
                CHECK(cs.links.size() == 1);
                if (cs.links.size() == 1) CHECK(cs.links[0].url == kPr);
                found += cs.links.size();
            }
        } else {
            found += md::inline_spans(line, kPalette).links.size();
        }
        if (nl == std::string::npos) break;
        at = nl + 1;
    }
    CHECK(found == 3);
}

static void test_fake_secrets_still_redact() {
    std::printf("-- fake secrets still redact\n");
    const std::string m = hanabi::redact::mask();
    // Labelled assignments: the label stays, the value goes.
    std::string r = redact_secrets("export EXAMPLE_API_KEY=fake-fake-fake-value-1234");
    CHECK(r.find("fake-fake-fake-value-1234") == std::string::npos);
    CHECK(r.find("EXAMPLE_API_KEY=") != std::string::npos);
    CHECK(r.find("[redacted]") != std::string::npos);
    r = redact_secrets("password=hunter2-hunter2-hunter2-hunter2");
    CHECK(r == "password=" + m);
    // Auth headers: the scheme stays, the credential goes.
    r = redact_secrets(
        "Authorization: Bearer abcdef0123456789abcdef0123456789");
    CHECK(r.find("abcdef0123456789abcdef0123456789") == std::string::npos);
    CHECK(r.find("Bearer ") != std::string::npos);
    // Known token prefixes.
    CHECK(redact_secrets("id AKIAFAKEFAKEFAKEFAKE ok").find("AKIAFAKEFAKEFAKEFAKE") ==
          std::string::npos);
    r = redact_secrets("pat ghp_fakevaluefakevalue1234567890 ok");
    CHECK(r.find("ghp_fakevaluefakevalue1234567890") == std::string::npos);
    r = redact_secrets("key sk-test-fakevalue12345678 ok");
    CHECK(r.find("sk-test-fakevalue12345678") == std::string::npos);
    r = redact_secrets("tok xoxb-fakefakefake-123456789012 ok");
    CHECK(r.find("xoxb-fakefakefake-123456789012") == std::string::npos);
    // A JWT (three base64url segments).
    r = redact_secrets(
        "jwt eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxMjMifQ."
        "fakefakefakefakefakefake1234 ok");
    CHECK(r.find("eyJhbGciOiJIUzI1NiJ9") == std::string::npos);
    // A PEM private-key block masks whole, delimiters included.
    r = redact_secrets("-----BEGIN RSA PRIVATE KEY-----\n"
                       "fakefakefakefakefakefakefakefake\n"
                       "-----END RSA PRIVATE KEY-----");
    CHECK(r.find("fakefakefakefakefakefakefakefake") == std::string::npos);
    CHECK(r.find("PRIVATE KEY") == std::string::npos);
    // A signed-URL secret: the signature value masks but the URL stays a
    // clickable link with the other params intact.
    const std::string signed_url =
        "https://example.com/file?X-Amz-Signature=fakefakefakefake1234&"
        "X-Amz-Expires=3600";
    r = redact_secrets("get " + signed_url);
    CHECK(r.find("fakefakefakefake1234") == std::string::npos);
    CHECK(r.find("X-Amz-Signature=") != std::string::npos);
    CHECK(r.find("X-Amz-Expires=3600") != std::string::npos);
    const md::Spans su = rendered("get " + signed_url);
    CHECK(su.links.size() == 1);
    if (su.links.size() == 1) {
        CHECK(su.links[0].url.find("X-Amz-Expires=3600") !=
              std::string::npos);
        CHECK(su.links[0].url.find("fakefakefakefake1234") ==
              std::string::npos);
    }
    // A userinfo password masks; the link stays clickable.
    const std::string ui = "https://user:fake-password-123@example.com/docs";
    r = redact_secrets("open " + ui);
    CHECK(r.find("fake-password-123") == std::string::npos);
    CHECK(r.find("https://user:") != std::string::npos);
    const md::Spans uu = rendered("open " + ui);
    CHECK(uu.links.size() == 1);
}

static void test_near_misses_stay_verbatim() {
    std::printf("-- near misses stay verbatim\n");
    CHECK(redact_secrets("monkey=banana") == "monkey=banana");
    CHECK(redact_secrets("the token refreshes hourly") ==
          "the token refreshes hourly");
    CHECK(redact_secrets("The key result was ready") ==
          "The key result was ready");
    CHECK(redact_secrets("see ?author=reviewer&page=2 here") ==
          "see ?author=reviewer&page=2 here");
    // A 40-hex commit hash is not a credential.
    CHECK(redact_secrets("commit 9f86d081884c7d659a2feaa0c55ad015a3bf4f1b ok") ==
          "commit 9f86d081884c7d659a2feaa0c55ad015a3bf4f1b ok");
    // A bare short word starting like a JWT is not a JWT.
    CHECK(redact_secrets("eyJhbGciOi is just a fragment") ==
          "eyJhbGciOi is just a fragment");
}

int main() {
    std::printf("=== redact/link regression tests ===\n");
    test_links_survive_redaction_byte_for_byte();
    test_redacted_text_still_renders_clickable_links();
    test_fake_secrets_still_redact();
    test_near_misses_stay_verbatim();
    if (g_failures == 0) {
        std::printf("ALL REDACT LINK TESTS PASSED\n");
        return 0;
    }
    std::printf("%d REDACT LINK TEST(S) FAILED\n", g_failures);
    return 1;
}
