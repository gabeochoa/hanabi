// Prompt links (src/core/prompt_link.h): the parser a stranger's URL
// has to get through before it becomes a draft.
//
// The cases that matter are the hostile ones. A prompt link must never
// become a send, a command or a permission change, whatever spelling
// or encoding it arrives in, and the draft a person reviews must be
// exactly what a send would carry -- no invisible remainder.

#include <cstdio>
#include <string>

#include "../../src/core/prompt_link.h"

static int g_failures = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);     \
            ++g_failures;                                               \
        }                                                               \
    } while (0)

using hanabi::prompt_link::Kind;
using hanabi::prompt_link::Link;

static Link parse(const std::string& url) {
    return hanabi::prompt_link::parse(url, "hanabi");
}

int main() {
    // The plain shapes stay the existing handler's.
    CHECK(parse("hanabi://new").kind == Kind::NotPromptLink);
    CHECK(parse("hanabi://thread/t2").kind == Kind::NotPromptLink);
    CHECK(parse("hanabi://settings/model").kind == Kind::NotPromptLink);
    CHECK(parse("https://example.test/new?prompt=x").kind == Kind::NotPromptLink);
    CHECK(parse("hanabi://newx?prompt=x").kind == Kind::NotPromptLink);
    // A plain thread link may carry its own markers; they stay noise.
    CHECK(parse("hanabi://thread/t2?source=spotlight").kind == Kind::NotPromptLink);
    CHECK(parse("hanabi://thread/t2?send=1").kind == Kind::NotPromptLink);
    CHECK(parse("hanabi://new?%70rompt=x").kind == Kind::NotPromptLink);

    // The honest shapes.
    {
        const Link l = parse(
            "hanabi://new?prompt=Review+the+water+shader%2C+please"
            "&model=claude-opus-5&change=D123456789");
        CHECK(l.kind == Kind::NewThread);
        CHECK(l.prompt == "Review the water shader, please");
        CHECK(l.model == "claude-opus-5");
        CHECK(l.change == "D123456789");
        CHECK(l.removed == 0);
        CHECK(hanabi::prompt_link::draft_text(l) ==
              "Change: D123456789\n\nReview the water shader, please");
    }
    {
        const Link l = parse("hanabi://thread/t2?prompt=One+more+pass");
        CHECK(l.kind == Kind::Thread);
        CHECK(l.thread_id == "t2");
        CHECK(l.prompt == "One more pass");
        CHECK(parse("hanabi:thread/t2?prompt=x").kind == Kind::Thread);
        CHECK(parse("hanabi://new/?prompt=x").kind == Kind::NewThread);
        // A plus the author meant, and a semicolon that's just words.
        CHECK(parse("hanabi://new?prompt=a%2Bb%3B+c").prompt == "a+b; c");
        // CRLF travels as a newline, with no warning attached.
        const Link lines = parse("hanabi://new?prompt=one%0D%0Atwo%0Dthree");
        CHECK(lines.prompt == "one\ntwo\nthree");
        CHECK(lines.removed == 0);
    }

    // Nothing a link can carry asks for a send or a command.
    for (const char* url : {
             "hanabi://new?prompt=x&send=1",
             "hanabi://new?prompt=x&auto_send=true",
             "hanabi://new?prompt=x&command=clear",
             "hanabi://new?prompt=x&permission=full",
             "hanabi://new?prompt=x&repo=somewhere",
             "hanabi://new?prompt=x&prompt=y",
             "hanabi://new?prompt=x&model=a&model=b",
             "hanabi://new?send=1&prompt=x",
             "hanabi://new?prompt",
             "hanabi://new?=x&prompt=y",
             "hanabi://new?prompt=x#send",
             "hanabi://new?prompt=x&",
             // Encoded and double-encoded keys aren't keys.
             "hanabi://new?prompt=x&%73end=1",
             "hanabi://new?prompt=x%26send%3D1&send=1",
         })
        CHECK(parse(url).kind == Kind::Refused);
    // A slash command in the words is words. Disarming it is the
    // composer's half (slashArmed), and the parser must not eat it.
    CHECK(parse("hanabi://new?prompt=%2Fclear+everything").prompt ==
          "/clear everything");
    // Double-encoded bytes decode once and stay literal.
    CHECK(parse("hanabi://new?prompt=%252Fclear%2520x").prompt ==
          "%2Fclear%20x");
    CHECK(parse("hanabi://new?prompt=x%2526send%253D1").prompt ==
          "x%26send%3D1");

    // Invisible and direction-changing characters come out, counted.
    {
        // ZWSP, bidi override + pop, BOM, word joiner, a tag payload,
        // a variation selector, NUL and DEL around honest words.
        const Link l = parse(
            "hanabi://new?prompt=Re%E2%80%8Bview+%E2%80%AEthis%E2%80%AC"
            "%EF%BB%BF%E2%81%A0%F3%A0%81%A1%EF%B8%8F%00%7F+now");
        CHECK(l.kind == Kind::NewThread);
        CHECK(l.prompt == "Review this now");
        CHECK(l.removed == 9);
        CHECK(hanabi::prompt_link::notice(l, "", false).find(
                  "9 invisible characters were removed") != std::string::npos);
    }
    {
        // Line and paragraph separators become newlines, still warned.
        const Link l = parse("hanabi://new?prompt=one%E2%80%A8two%E2%80%A9three");
        CHECK(l.prompt == "one\ntwo\nthree");
        CHECK(l.removed == 2);
    }
    // Controls can't smuggle a terminal sequence into the draft.
    CHECK(parse("hanabi://new?prompt=x%1B%5B31my").prompt == "x[31my");
    // A prompt that's only invisible was never a prompt.
    CHECK(parse("hanabi://new?prompt=%E2%80%8B%E2%80%AE").kind == Kind::Refused);
    CHECK(parse("hanabi://new?prompt=++").kind == Kind::Refused);
    CHECK(parse("hanabi://new?prompt=").kind == Kind::Refused);

    // Broken text encoding refuses whole: bad escape, overlong form,
    // a surrogate, a truncated sequence, a value past Unicode.
    for (const char* url : {"hanabi://new?prompt=%2",
                            "hanabi://new?prompt=%zz",
                            "hanabi://new?prompt=%C0%AF",
                            "hanabi://new?prompt=%ED%A0%80",
                            "hanabi://new?prompt=%E2%80",
                            "hanabi://new?prompt=%F4%90%80%80",
                            "hanabi://new?prompt=%FF"})
        CHECK(parse(url).kind == Kind::Refused);

    // Confusables: lookalike keys and hosts refuse, while the same
    // script inside the prompt is somebody's language and stays.
    CHECK(parse("hanabi://new?pr%D0%BEmp=x").kind == Kind::NotPromptLink);
    CHECK(parse("hanabi://new?prompt=x&pr%D0%BEmp=y").kind == Kind::Refused);
    CHECK(parse("hanabi://n%D0%B5w?prompt=x").kind == Kind::NotPromptLink);
    {
        const Link l = parse("hanabi://new?prompt=%D0%9F%D1%80%D0%BE%D0%B2%D0%B5%D1%80%D1%8C");
        CHECK(l.kind == Kind::NewThread);
        CHECK(l.prompt == "\xd0\x9f\xd1\x80\xd0\xbe\xd0\xb2\xd0\xb5\xd1\x80\xd1\x8c");
        CHECK(l.removed == 0);
    }
    // Arabic and Hebrew words keep their logical order and letters;
    // only the override around them goes.
    {
        const Link l = parse(
            "hanabi://new?prompt=%D8%B1%D8%A7%D8%AC%D8%B9+%E2%80%AE"
            "%D7%A9%D7%9C%D7%95%D7%9D");
        CHECK(l.kind == Kind::NewThread);
        CHECK(l.removed == 1);
        CHECK(l.prompt.find("\xd8\xb1") == 0);
    }

    // Thread ids name a conversation and nothing else.
    for (const char* url : {
             "hanabi://thread/hanabi%3Asurface%2Fsettings?prompt=x",
             "hanabi://thread/new%3A123?prompt=x",
             "hanabi://thread/__kickoff__?prompt=x",
             "hanabi://thread/a/b?prompt=x",
             "hanabi://thread/a%2Fb?prompt=x",
             "hanabi://thread/a%5Cb?prompt=x",
             "hanabi://thread/%E2%80%8B?prompt=x",
             "hanabi://thread/?prompt=x",
             "hanabi://thread/t2%00?prompt=x",
         })
        CHECK(parse(url).kind == Kind::Refused);

    // Model and change are tokens, not free text.
    for (const char* url : {
             "hanabi://new?prompt=x&model=opus+5",
             "hanabi://new?prompt=x&model=%2Fetc",
             "hanabi://new?prompt=x&model=-leading",
             "hanabi://new?prompt=x&model=%D0%BEpus",
             "hanabi://new?prompt=x&change=123456789",
             "hanabi://new?prompt=x&change=D123x",
             "hanabi://new?prompt=x&change=%D0%94123",
             "hanabi://new?prompt=x&change=D",
         })
        CHECK(parse(url).kind == Kind::Refused);

    // Size. At the cap is a draft; past it refuses whole rather than
    // truncating the sentence that changed the meaning.
    {
        const std::string at(hanabi::prompt_link::kMaxPromptCharacters, 'a');
        CHECK(parse("hanabi://new?prompt=" + at).kind == Kind::NewThread);
        CHECK(parse("hanabi://new?prompt=" + at + "a").kind == Kind::Refused);
        const std::string huge(hanabi::prompt_link::kMaxUrlBytes, 'a');
        CHECK(parse("hanabi://new?prompt=" + huge).kind == Kind::Refused);
        CHECK(parse("https://example.test/" + huge).kind == Kind::NotPromptLink);
        // The cap counts characters, so a long non-Latin prompt isn't
        // punished for its byte length.
        std::string many;
        for (int i = 0; i < 4000; ++i) many += "\xd0\xb6";
        CHECK(parse("hanabi://new?prompt=" + many).kind == Kind::NewThread);
    }

    // A small deterministic fuzz: whatever comes back accepted holds
    // no invisible character, no control, and valid structure.
    {
        unsigned state = 0x9e3779b9u;
        const auto next = [&] {
            state ^= state << 13; state ^= state >> 17; state ^= state << 5;
            return state;
        };
        const char* pieces[] = {"prompt=", "model=", "change=", "send=1", "&",
                                "%E2%80%8B", "%252F", "%00", "%zz", "words+",
                                "D123", "opus", "#", "?", "%D0%B6", "%ED%A0%80",
                                "=", "/", "%2Fclear", "t2"};
        for (int round = 0; round < 4000; ++round) {
            std::string url = next() % 2 ? "hanabi://new?" : "hanabi://thread/t2?";
            const int n = 1 + static_cast<int>(next() % 8);
            for (int i = 0; i < n; ++i) url += pieces[next() % 20];
            const Link l = parse(url);
            if (l.kind != Kind::NewThread && l.kind != Kind::Thread) continue;
            CHECK(!l.prompt.empty());
            for (const unsigned char c : l.prompt)
                CHECK(c == '\n' || c == '\t' || c >= 0x20);
            CHECK(l.prompt.find("\xe2\x80\x8b") == std::string::npos);
            CHECK(l.prompt.size() <= hanabi::prompt_link::kMaxPromptCharacters * 4);
        }
    }

    // The notice always says where the draft came from.
    {
        Link l;
        l.kind = Kind::NewThread;
        l.prompt = "x";
        CHECK(hanabi::prompt_link::notice(l, "", false).find("nothing was sent") !=
              std::string::npos);
        l.model = "claude-opus-5";
        CHECK(hanabi::prompt_link::notice(l, "Opus 5", true).find(
                  "Model set to Opus 5") != std::string::npos);
        CHECK(hanabi::prompt_link::notice(l, "Opus 5", false).find(
                  "wasn't applied") != std::string::npos);
    }

    if (g_failures) {
        std::printf("test_prompt_link: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("test_prompt_link: ok\n");
    return 0;
}
