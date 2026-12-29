// The redactor used to mask every token-ish run >= 32 characters, and `/`
// `.` `-` `_` counted as token characters — so the `//host/path…` run
// inside an ordinary https URL crossed the threshold, the mask landed in
// the middle of the address, and the markdown link parser no longer saw a
// link: `[label](https://…•••[redacted])` rendered as literal text (the
// reference's recording). The redactor now masks only credential shapes
// and treats link structure as sacred.
//
// The link cases are RED on the bytes before 75d719c2 and GREEN with it.
// That fix left its own overreach, though, and the last groups here are
// for it: a bare `key`/`token`/`secret`/`pwd` masked whatever followed,
// and a name with a credential word anywhere inside it masked too, so
// `key: value`, `pwd: /Users/…` and `token_count=<forty digits>` rendered
// as masks. Those cases fail on 84b6be1e. So does the opposite group --
// the quoted JSON form, camel-case names, a bare `Bearer …` and
// `sk-proj-…` all slipped through the same rules. Secret cases are
// fake/example values throughout.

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

// -- ordinary long unbreakable things render verbatim ----------------------
//
// The complaint behind this group, in QA's words, was that long
// unbreakable tokens render as redacted, and it had been raised before.
// Length wasn't the culprit this time; the label was. Each line below
// masked on 84b6be1e.
static void test_ordinary_text_is_not_redacted() {
    std::printf("-- ordinary text is not redacted\n");
    const char* verbatim[] = {
        // A bare label in prose, whatever follows it.
        "key: value",
        "token: ready",
        "secret: the recipe is patience",
        "key: someVeryLongIdentifierNameThatKeepsGoingAndGoing123",
        "key: user:12345:profile",
        "token: 2026-12-21T09:16:25Z",
        "--token ready",
        "the bearer of bad news",
        "basic settings123",
        "well-known: value",
        "key::someNamespaceValue",
        // Paths, including the one a shell prints for `pwd`.
        "pwd: ~/projects/hanabi/src/ecs",
        "key: src/ecs/redact_secrets.h",
        "PRIVATE_KEY=/Users/x/.ssh/id_rsa",
        "credentials=/Users/x/creds.json",
        "path ~/projects/hanabi/src/ecs/redact_secrets.h ok",
        // Facts about a credential aren't the credential.
        "token_count=1234567890123456789012345678901234567890 done",
        "token_limit=200000 tokens_used=1234567",
        "password_length=12 password_policy=strict secret_count=3 key_size=256",
        "API_KEY_ID=550e8400-e29b-41d4-a716-446655440000",
        "is_private=true private=true is_secret=true",
        // Keys that identify or order things.
        "cache_key=user_profile_settings_v2",
        "sort_key=created_at_descending",
        "config_key=database.host.primary",
        "feature_key=orchards_v2_rollout",
        // Identifiers, hashes and addresses, labelled or not.
        "key: 550e8400-e29b-41d4-a716-446655440000",
        "D123456789 T123456789 550e8400-e29b-41d4-a716-446655440000",
        "sha256 9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08",
        "token: person+longaddress@example.com",
        "key: build-2026-12-21",
        "sk-learn-pipeline-v2",
        "sk-verylongordinarywordhere",
        // Placeholders stand in for a secret; they aren't one.
        "api_key = ${OPENAI_API_KEY}",
        "password: <your-password>",
        "Authorization: none",
        // A readable passphrase under a bare label. This one is a
        // stated limit rather than a triumph: nothing here separates it
        // from `key: value`, and the header says so.
        "secret: correcthorsebatterystaple",
    };
    for (const char* line : verbatim) {
        const std::string r = redact_secrets(line);
        if (r != line) {
            std::printf("  FAIL: %s -> %s\n", line, r.c_str());
            ++g_failures;
        }
    }
    // The same names inside an address.
    CHECK(redact_secrets(
              "https://example.com/x?token_count=123&private=true&key=sort_order") ==
          "https://example.com/x?token_count=123&private=true&key=sort_order");
    CHECK(redact_secrets(
              "https://e.com/f?auth=oauth&page_token=abc123def456abc123def456") ==
          "https://e.com/f?auth=oauth&page_token=abc123def456abc123def456");
}

// -- and the strong cases didn't move ---------------------------------------
//
// Half of these already masked and have to keep masking; the rest are
// holes the old rules had (JSON quotes, camel case, a bare scheme,
// `sk-proj-`), which is why this group also fails on 84b6be1e. A weak
// name appears here only where its value is credential material on its
// own, which is the whole of the tier.
static void test_credential_shapes_still_mask() {
    std::printf("-- credential shapes still mask\n");
    const std::string m = hanabi::redact::mask();
    const auto masked = [](const std::string& line,
                           const std::string& secret) {
        const std::string r = redact_secrets(line);
        return r.find(secret) == std::string::npos &&
               r.find("[redacted]") != std::string::npos;
    };
    // Strong names, every spelling a transcript carries.
    CHECK(redact_secrets("password=hunter2") == "password=" + m);
    CHECK(redact_secrets("password : hunter2") == "password : " + m);
    CHECK(masked("\"api_key\": \"xyzfake123456\"", "xyzfake123456"));
    CHECK(masked("'password': 'hunter2hunter2'", "hunter2hunter2"));
    CHECK(masked("apiKey=fakefake1234567890", "fakefake1234567890"));
    CHECK(masked("accessToken=fakefake1234567890", "fakefake1234567890"));
    CHECK(masked("clientSecret=fakefake123456", "fakefake123456"));
    CHECK(masked("X-Api-Key: fake1234567890fake", "fake1234567890fake"));
    CHECK(masked("--api-key fakefake1234567890", "fakefake1234567890"));
    CHECK(masked("--password hunter2", "hunter2"));
    CHECK(masked("credentials:=fakefake123456", "fakefake123456"));
    CHECK(masked("export FOO_SECRET_2=fakefake1234", "fakefake1234"));
    CHECK(masked("SECRET_VALUE=fakefake123456", "fakefake123456"));
    CHECK(masked("db_pwd=hunter2", "hunter2"));
    // A UUID is an identifier until a strong name claims it.
    CHECK(masked("api_key=550e8400-e29b-41d4-a716-446655440000",
                 "550e8400-e29b-41d4-a716-446655440000"));
    // Auth schemes, labelled and bare. The scheme word stays.
    std::string r =
        redact_secrets("Authorization: Bearer abcdef0123456789abcdef0123456789");
    CHECK(r.find("abcdef0123456789abcdef0123456789") == std::string::npos);
    CHECK(r.find("Bearer ") != std::string::npos);
    CHECK(masked("curl -H 'Bearer abcdef0123456789abcdef0123456789'",
                 "abcdef0123456789abcdef0123456789"));
    CHECK(masked("Basic dXNlcjpwYXNzd29yZA==", "dXNlcjpwYXNzd29yZA"));
    // Known prefixes and shapes, label or no label.
    CHECK(masked("sk-proj-fakefake1234567890fakefake1234567890",
                 "fakefake1234567890"));
    CHECK(masked("sk-abcdefghijklmnopqrstuvwxyz1234", "abcdefghijklmnopqrstuvwxyz1234"));
    CHECK(masked("pat ghp_fakevaluefakevalue1234567890 ok",
                 "ghp_fakevaluefakevalue1234567890"));
    CHECK(masked("jwt eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxMjMifQ."
                 "fakefakefakefake1234 ok",
                 "eyJhbGciOiJIUzI1NiJ9"));
    // Weak names holding credential material: base64, a hash claimed as
    // a key (the same hash renders bare, above), threaded digits, a
    // password shape.
    CHECK(masked("key: aGVsbG9Xb3JsZEhlbGxvV29ybGRIZWxsb1dvcmxkMTIzNA==",
                 "aGVsbG9Xb3JsZEhlbGxv"));
    CHECK(masked("key: 9f86d081884c7d659a2feaa0c55ad015a3bf4f1b",
                 "9f86d081884c7d659a2feaa0c55ad015"));
    CHECK(masked("token=x7K9pQ2mZ4vL8nR3tW6y", "x7K9pQ2mZ4vL8nR3tW6y"));
    CHECK(masked("pwd=Xk9mQ2vL8nR3", "Xk9mQ2vL8nR3"));
    CHECK(masked("secret: p@ssw0rd123456", "p@ssw0rd123456"));
    CHECK(masked("secret=abcd-1234-efgh-5678-ijkl-9012",
                 "abcd-1234-efgh-5678"));
    // Secret query parameters mask their value and keep the address.
    r = redact_secrets(
        "https://e.com/f?X-Amz-Signature=fakefake1234&token=abc123&"
        "key=AIzaFake1234567890Fake123&page=2");
    CHECK(r.find("fakefake1234") == std::string::npos);
    CHECK(r.find("abc123") == std::string::npos);
    CHECK(r.find("AIzaFake1234567890") == std::string::npos);
    CHECK(r.find("page=2") != std::string::npos);
}


// The composer's guard and broadcast mode. Keys are assembled at run
// time from pieces that say FAKE, so no line of this file carries a
// whole key shape for a secret scanner to mistake for a real one.
static void test_the_guard_takes_keys_out_and_keeps_only_labels() {
    std::printf("-- the guard takes keys out and keeps only labels\n");
    using hanabi::redact::quarantine_secrets;
    const std::string key = std::string("sk-proj-") + "FAKEFAKE" + "000011112222";
    auto q = quarantine_secrets("deploy with " + key + " please");
    CHECK(q.text == "deploy with please");
    CHECK(q.labels.size() == 1 && q.labels[0] == "API key");
    // A labelled key leaves its label, so the reader can see what the
    // message lost; two secrets keep two labels, in order.
    q = quarantine_secrets("api_key=" + std::string("FAKE") +
                           "1234567890fake and Bearer " +
                           "abcdef0123456789abcdef01");
    CHECK(q.text.find("api_key=") != std::string::npos);
    CHECK(q.text.find("1234567890fake") == std::string::npos);
    CHECK(q.text.find("abcdef0123456789") == std::string::npos);
    CHECK(q.labels.size() == 2 && q.labels[1] == "Access token");
    // A private-key block goes whole, body included.
    q = quarantine_secrets("here\n-----BEGIN PRIVATE KEY-----\n"
                           "FAKEFAKEFAKE\n-----END PRIVATE KEY-----\nthanks");
    CHECK(q.labels.size() == 1 && q.labels[0] == "Private key");
    CHECK(q.text.find("FAKE") == std::string::npos);
    CHECK(q.text.find("thanks") != std::string::npos);
    // URL secrets count too: a presigned address is a credential with
    // a path attached.
    q = quarantine_secrets("get https://e.com/f?token=" +
                           std::string("FAKEFAKE") + "1234567890&page=2");
    CHECK(q.labels.size() == 1);
    CHECK(q.text.find("page=2") != std::string::npos);
    // The floor: short labelled values and ordinary long things stay
    // sendable. Blocking these is how a guard teaches people to route
    // around it.
    for (const std::string& text : {
             std::string("password=hunter2 is the example"),
             std::string("token_count=123456789012345678901234567890"),
             std::string("cache_key=user_profile_settings_v2"),
             std::string("commit 9f86d081884c7d659a2feaa0c55ad015a3bf4f1b"),
             std::string("key: value, pwd: ~/projects/hanabi/src"),
             std::string("see https://example.com/getting-started/guide"),
         }) {
        const auto clean = quarantine_secrets(text);
        CHECK(clean.labels.empty());
        CHECK(clean.text == text);
    }
}

static void test_broadcast_masks_addresses_and_nothing_else() {
    std::printf("-- broadcast masks addresses and nothing else\n");
    const std::string text =
        "ask jo.river+ops@example.com. Host 192.0.2.44:8080, "
        "v6 2001:db8::44, at 12:34:56, version 1.2.3.4.5, "
        "docs https://example.com/a/b, mac aa:bb:cc:dd:ee:ff";
    CHECK(redact_secrets(text) == text);
    hanabi::redact::set_broadcast_mode(true);
    const std::string shown = redact_secrets(text);
    CHECK(shown.find("jo.river") == std::string::npos);
    CHECK(shown.find("192.0.2.44") == std::string::npos);
    CHECK(shown.find("2001:db8") == std::string::npos);
    CHECK(shown.find("[email]") != std::string::npos);
    CHECK(shown.find("[IP]:8080") != std::string::npos);
    // Clocks, five-part versions, hosts and hardware addresses aren't
    // addresses a viewer can use, so they stay readable.
    CHECK(shown.find("12:34:56") != std::string::npos);
    CHECK(shown.find("1.2.3.4.5") != std::string::npos);
    CHECK(shown.find("https://example.com/a/b") != std::string::npos);
    CHECK(shown.find("aa:bb:cc:dd:ee:ff") != std::string::npos);
    // An address in a link masks too, and loopback in IPv6 form.
    CHECK(redact_secrets("[box](https://192.0.2.9/x) and ::1")
              .find("192.0.2.9") == std::string::npos);
    hanabi::redact::set_broadcast_mode(false);
    CHECK(redact_secrets(text) == text);
}


int main() {
    std::printf("=== redact/link regression tests ===\n");
    test_links_survive_redaction_byte_for_byte();
    test_redacted_text_still_renders_clickable_links();
    test_fake_secrets_still_redact();
    test_near_misses_stay_verbatim();
    test_ordinary_text_is_not_redacted();
    test_credential_shapes_still_mask();
    test_the_guard_takes_keys_out_and_keeps_only_labels();
    test_broadcast_masks_addresses_and_nothing_else();
    if (g_failures == 0) {
        std::printf("ALL REDACT LINK TESTS PASSED\n");
        return 0;
    }
    std::printf("%d REDACT LINK TEST(S) FAILED\n", g_failures);
    return 1;
}
