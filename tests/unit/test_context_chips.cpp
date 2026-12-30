// The composer's inline chips are tokens in the draft string, so these
// tests are the text model: what parses, what an edit beside a chip does,
// what the caret and a selection may hold, and what leaves on the wire.
// The round-trip cases matter most. Copy and paste, the history stash,
// the queued-edit stash and the draft file all carry the same string, so
// a token that survives being cut out and put back, and being parked and
// restored, is a chip none of those doors can lose.

#include <cstdio>
#include <string>
#include <vector>

#include "../../src/ecs/redact_secrets.h"
#include "../../src/ui/context_chips.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

namespace ch = hanabi::chips;

static ch::Known known() {
    return {"https://web.example.test/chat",
            {"code-review", "design-crit"},
            {"notes.txt", "harvest chart.png"}};
}

static std::string sentence() {
    return "Compare " + ch::quote_token("the retry budget is spent", "why three?") +
           " with " + ch::thread_token("r5") +
           " and run /code-review over " + ch::file_token("notes.txt") +
           " before lunch";
}

static void test_four_kinds_sit_in_one_sentence() {
    const std::string s = sentence();
    const auto chips = ch::parse(s, known());
    CHECK(chips.size() == 4);
    if (chips.size() != 4) return;
    CHECK(chips[0].kind == ch::Kind::Quote);
    CHECK(chips[0].value == "the retry budget is spent");
    CHECK(chips[0].comment == "why three?");
    CHECK(chips[1].kind == ch::Kind::Thread && chips[1].value == "r5");
    CHECK(chips[2].kind == ch::Kind::Skill && chips[2].value == "code-review");
    CHECK(chips[3].kind == ch::Kind::Attachment && chips[3].value == "notes.txt");
    // In order, none overlapping, and the prose between them untouched.
    for (std::size_t i = 1; i < chips.size(); ++i)
        CHECK(chips[i - 1].end < chips[i].begin);
    CHECK(s.substr(0, chips[0].begin) == "Compare ");
    CHECK(s.substr(chips[3].end) == " before lunch");
}

static void test_what_is_not_a_chip_stays_text() {
    const auto k = known();
    // A path, a skill nobody vouched for, a longer name sharing a prefix.
    CHECK(ch::parse("look in /usr/bin and /nope and /code-review-x", k).empty());
    // A file this draft doesn't carry, and one it does, spaces and all.
    CHECK(ch::parse("see [file:elsewhere.txt]", k).empty());
    const auto spaced = ch::parse("see " + ch::file_token("harvest chart.png"), k);
    CHECK(spaced.size() == 1 && spaced[0].value == "harvest chart.png");
    // Brackets in prose, a token a line break runs through, an empty quote.
    CHECK(ch::parse("[quote: not this] and [thread:]", k).empty());
    CHECK(ch::parse("[quote:\"one\ntwo\"|]", k).empty());
    CHECK(ch::parse("[quote:\"\"|x]", k).empty());
    // Glued to a word, a token is part of that word.
    CHECK(ch::parse("x[thread:r5]", k).empty());
    // Prices don't summon the skill picker; a word-opening $ does,
    // wherever the caret is.
    CHECK(!ch::skill_span_at("it costs $5 today", 11));
    CHECK(!ch::skill_span_at("it costs $500", 13));
    CHECK(!ch::skill_span_at("pay$code", 8));
    CHECK(ch::skill_span_at("run $code", 9).has_value());
    CHECK(ch::skill_span_at("run $", 5).has_value());
    // A caret elsewhere in the sentence isn't standing in the token.
    CHECK(!ch::skill_span_at("run $code today", 3));
    CHECK(!ch::skill_span_at("run $code today", 15));
    // Mid-sentence: the query is the token around the caret, the pick
    // keeps the words after it, and the caret lands past their space.
    const std::string mid = "Please $re the ledger before Friday";
    const auto span = ch::skill_span_at(mid, 10);
    CHECK(span && span->begin == 7 && span->end == 10);
    if (span) {
        const auto done = ch::skill_completed(mid, *span, "code-review");
        CHECK(done.text == "Please /code-review the ledger before Friday");
        CHECK(done.caret == 20);
    }
    // A caret parked inside the query means the whole word, and
    // punctuation after the token keeps the caret in front of it.
    const auto inside = ch::skill_span_at("run $code,", 7);
    CHECK(inside && inside->begin == 4 && inside->end == 9);
    if (inside) {
        const auto done = ch::skill_completed("run $code,", *inside, "code-review");
        CHECK(done.text == "run /code-review," && done.caret == 16);
    }
    const auto tail = ch::skill_span_at("run $code", 9);
    CHECK(tail && ch::skill_completed("run $code", *tail, "code-review").text ==
                      "run /code-review ");
}

static void test_thread_urls_and_spaces_are_chips_too() {
    const auto k = known();
    const auto chips = ch::parse(
        "see https://web.example.test/chat/r5 and ask space:2200000000000001", k);
    CHECK(chips.size() == 2);
    if (chips.size() != 2) return;
    CHECK(chips[0].kind == ch::Kind::Thread && chips[0].value == "r5" && !chips[0].space);
    CHECK(chips[1].space && chips[1].value == "2200000000000001");
    // Another host's URL names threads this client has no reason to believe.
    CHECK(ch::parse("see https://other.example.test/chat/r5", k).empty());
}

static void test_escaping_round_trips() {
    const auto k = known();
    const std::string token =
        ch::quote_token("he said \"not yet\" \\ twice", "a ] bracket");
    const auto chips = ch::parse("x " + token + " y", k);
    CHECK(chips.size() == 1);
    if (chips.size() != 1) return;
    CHECK(chips[0].value == "he said \"not yet\" \\ twice");
    CHECK(chips[0].comment == "a ] bracket");
    // The label shows the reader's punctuation, not the token's escapes.
    const std::string s = "x " + token + " y";
    const std::string label =
        ch::line_text(ch::pieces(s, chips[0]), chips[0].begin, chips[0].end);
    CHECK(label.find("\\\"") == std::string::npos);
    CHECK(label.find("not yet") != std::string::npos);
}

static void test_copy_paste_and_stash_round_trips() {
    const auto k = known();
    const std::string s = sentence();
    const auto chips = ch::parse(s, k);
    CHECK(chips.size() == 4);
    if (chips.size() != 4) return;
    // Copy a selection that bites the quote and runs to the skill: the
    // selection holds whole tokens, so what's on the clipboard parses
    // back into the same chips in another sentence.
    const auto [from, to] =
        ch::expand_selection(chips, chips[0].begin + 3, chips[2].end - 2);
    CHECK(from == chips[0].begin && to == chips[2].end);
    const std::string clipboard = s.substr(from, to - from);
    const std::string pasted = "Again: " + clipboard + " please";
    const auto again = ch::parse(pasted, k);
    CHECK(again.size() == 3);
    if (again.size() == 3) {
        CHECK(again[0].value == chips[0].value);
        CHECK(again[0].comment == "why three?");
        CHECK(again[1].value == "r5");
        CHECK(again[2].value == "code-review");
    }
    // Cutting that selection leaves a sentence, not token shrapnel.
    const std::string cut = s.substr(0, from) + s.substr(to);
    CHECK(ch::parse(cut, k).size() == 1);
    CHECK(cut.find("[quote") == std::string::npos);
    // The stash is the string itself: parked and restored, byte for byte,
    // every chip is where it stood. (The queued-edit test drives the real
    // stash; this pins the property that makes it work.)
    const std::string stashed = s;
    const auto restored = ch::parse(stashed, k);
    CHECK(restored.size() == chips.size());
    for (std::size_t i = 0; i < chips.size() && i < restored.size(); ++i)
        CHECK(restored[i].begin == chips[i].begin &&
              restored[i].end == chips[i].end &&
              restored[i].value == chips[i].value &&
              restored[i].comment == chips[i].comment);
}

static void test_deleting_beside_a_chip_takes_the_chip() {
    const auto k = known();
    const std::string s = sentence();
    const auto chips = ch::parse(s, k);
    if (chips.size() != 4) return;
    // Backspace at the thread chip's right edge takes its bracket in the
    // field; the reconcile takes the chip and the space after it.
    std::string after = s;
    after.erase(chips[1].end - 1, 1);
    const auto edit = ch::reconcile(s, after, chips[1].end - 1, k);
    CHECK(edit.changed);
    CHECK(edit.text.find("[thread") == std::string::npos);
    CHECK(edit.text.find("  ") == std::string::npos);
    CHECK(ch::parse(edit.text, k).size() == 3);
    // Delete at a chip's left edge does the same from the other side.
    std::string forward = s;
    forward.erase(chips[2].begin, 1);
    const auto fwd = ch::reconcile(s, forward, chips[2].begin, k);
    CHECK(fwd.changed && fwd.text.find("code-review") == std::string::npos);
    // Ordinary prose edits pass through untouched.
    std::string prose = s;
    prose.erase(0, 1);
    CHECK(!ch::reconcile(s, prose, 0, k).changed);
    // Replacing a whole selected chip with a word is already right.
    std::string replaced = s.substr(0, chips[1].begin) + "that" +
                           s.substr(chips[1].end);
    CHECK(!ch::reconcile(s, replaced, chips[1].begin + 4, k).changed);
}

static void test_the_comment_is_the_one_editable_interior() {
    const auto k = known();
    std::string s = "Hmm " + ch::quote_token("the budget is spent") + " today";
    auto chips = ch::parse(s, k);
    CHECK(chips.size() == 1 && chips[0].hasCommentSlot);
    if (chips.size() != 1) return;
    // Typing the comment, spaces and all, is ordinary typing.
    std::string typed = s;
    typed.insert(chips[0].commentBegin, "why three calls?");
    const auto edit = ch::reconcile(s, typed, chips[0].commentBegin + 16, k);
    CHECK(!edit.changed && edit.text == typed);
    chips = ch::parse(typed, k);
    CHECK(chips.size() == 1 && chips[0].comment == "why three calls?");
    // Backspacing inside the comment stays in the comment...
    std::string shorter = typed;
    shorter.erase(chips[0].commentEnd - 1, 1);
    CHECK(!ch::reconcile(typed, shorter, chips[0].commentEnd - 1, k).changed);
    // ...while typing into the excerpt lands after the chip instead.
    std::string inside = typed;
    inside.insert(chips[0].valueBegin + 2, "XYZ");
    const auto moved = ch::reconcile(typed, inside, chips[0].valueBegin + 5, k);
    CHECK(moved.changed);
    CHECK(moved.text == typed.substr(0, chips[0].end) + "XYZ" +
                            typed.substr(chips[0].end));
    CHECK(ch::parse(moved.text, k)[0].comment == "why three calls?");
}

static void test_the_caret_steps_over_a_chip() {
    const auto k = known();
    const std::string s = sentence();
    const auto chips = ch::parse(s, k);
    if (chips.size() != 4) return;
    // Left from just after the thread chip crosses it in one press, and
    // right from just before it does the same.
    CHECK(ch::snap_caret(chips, chips[1].end - 1, chips[1].end) == chips[1].begin);
    CHECK(ch::snap_caret(chips, chips[1].begin + 1, chips[1].begin) == chips[1].end);
    // The comment keeps the caret it was given.
    CHECK(ch::snap_caret(chips, chips[0].commentBegin + 1, chips[0].end) ==
          chips[0].commentBegin + 1);
    // Edges and prose are nobody's business.
    CHECK(ch::snap_caret(chips, chips[1].begin, 0) == chips[1].begin);
    CHECK(ch::snap_caret(chips, 3, 2) == 3);
}

static void test_inserting_at_the_caret() {
    const auto k = known();
    // Mid-sentence, with the spaces the sentence needs on both sides.
    const auto put = ch::insert_at("Compare this today", 8, ch::thread_token("r5"), k);
    CHECK(put.text == "Compare [thread:r5] this today");
    CHECK(ch::parse(put.text, k).size() == 1);
    // At the end of a word, and inside another chip (after it, not in it).
    CHECK(ch::insert_at("Compare", 7, ch::thread_token("r5"), k).text ==
          "Compare [thread:r5] ");
    const std::string s = sentence();
    const auto chips = ch::parse(s, k);
    const auto nested =
        ch::insert_at(s, chips[0].valueBegin + 2, ch::thread_token("r9"), k);
    CHECK(ch::parse(nested.text, k).size() == 5);
    CHECK(nested.tokenBegin >= chips[0].end);
}

static void test_a_wrapped_quote_shows_its_words_on_every_line() {
    const auto k = known();
    const std::string s =
        "x " + ch::quote_token("the retry budget is spent before lunch",
                               "why three?") + " y";
    const auto chips = ch::parse(s, k);
    CHECK(chips.size() == 1);
    if (chips.size() != 1) return;
    const auto label = ch::pieces(s, chips[0]);
    const std::size_t split = s.find("before");
    const std::string first = ch::line_text(label, chips[0].begin, split);
    const std::string second = ch::line_text(label, split, chips[0].end);
    CHECK(first.find("the retry budget is spent") != std::string::npos);
    CHECK(second.find("before lunch") != std::string::npos);
    CHECK(second.find("why three?") != std::string::npos);
    CHECK(first.find("[quote") == std::string::npos);
    // A thread's label is its resolved name, and its id when there isn't one.
    const std::string t = "see [thread:r5]";
    const auto tc = ch::parse(t, k);
    CHECK(ch::line_text(ch::pieces(t, tc[0], "@profiling the disk"),
                        tc[0].begin, tc[0].end) == "@profiling the disk");
    CHECK(ch::line_text(ch::pieces(t, tc[0]), tc[0].begin, tc[0].end) == "@r5");
}

static void test_the_wire_carries_tokens_and_never_a_title() {
    const auto k = known();
    const std::string wire = ch::wire_text(sentence(), k);
    CHECK(wire.find("https://web.example.test/chat/r5") != std::string::npos);
    CHECK(wire.find("[thread:") == std::string::npos);
    CHECK(wire.find("[quote:\"the retry budget is spent\"|why three?]") !=
          std::string::npos);
    CHECK(wire.find("/code-review") != std::string::npos);
    CHECK(wire.find("[file:notes.txt]") != std::string::npos);
    // A title was never in the draft, so it can't be in the send either.
    CHECK(wire.find("profiling") == std::string::npos);
    // With no web base the token stays, rather than an invented host.
    ch::Known bare = k;
    bare.webBase.clear();
    CHECK(ch::wire_text(sentence(), bare).find("[thread:r5]") !=
          std::string::npos);
    // The skill invokes from the front, with the sentence it sat in as
    // its argument. A sent URL reads back as the same chip, so history
    // recall keeps it.
    CHECK(wire.rfind("/code-review Compare ", 0) == 0);
    CHECK(wire.find("and run over") != std::string::npos);
    const auto back = ch::parse(wire, k);
    CHECK(back.size() == 4 && back[2].value == "r5");
    // One input, one invocation: a later skill stays readable in the
    // argument rather than the client claiming two.
    CHECK(ch::wire_text("then /design-crit and /code-review it", k) ==
          "/design-crit then and /code-review it");
    // A skill nobody vouched for doesn't move, and a skill alone is
    // just its slash words.
    CHECK(ch::wire_text("please /nope the ledger", k) ==
          "please /nope the ledger");
    CHECK(ch::wire_text(" /code-review ", k) == "/code-review");
}

static void test_a_secret_inside_a_quote_still_blocks() {
    // In two pieces, because no line of this file should carry a whole
    // key shape. The guard scans the draft, and a token is draft text,
    // so the quote gives a key nowhere to hide.
    const std::string key = std::string("sk-proj-FAKE") + "FAKE00001111";
    const std::string s = "He pasted " +
                          ch::quote_token("deploy with " + key + " please") +
                          " yesterday";
    CHECK(ch::parse(s, known()).size() == 1);
    const auto held = hanabi::redact::quarantine_secrets(s);
    CHECK(!held.labels.empty());
    CHECK(held.text.find(key) == std::string::npos);
    CHECK(held.text.find("FAKE") == std::string::npos);
    // The comment is draft text too.
    const std::string c =
        "x " + ch::quote_token("the budget", "the key is " + key) + " y";
    CHECK(!hanabi::redact::quarantine_secrets(c).labels.empty());
    CHECK(hanabi::redact::quarantine_secrets(c).text.find(key) ==
          std::string::npos);
    // And the wire form of an ordinary sentence holds nothing to block.
    CHECK(hanabi::redact::quarantine_secrets(ch::wire_text(sentence(), known()))
              .labels.empty());
}

int main() {
    test_four_kinds_sit_in_one_sentence();
    test_what_is_not_a_chip_stays_text();
    test_thread_urls_and_spaces_are_chips_too();
    test_escaping_round_trips();
    test_copy_paste_and_stash_round_trips();
    test_deleting_beside_a_chip_takes_the_chip();
    test_the_comment_is_the_one_editable_interior();
    test_the_caret_steps_over_a_chip();
    test_inserting_at_the_caret();
    test_a_wrapped_quote_shows_its_words_on_every_line();
    test_the_wire_carries_tokens_and_never_a_title();
    test_a_secret_inside_a_quote_still_blocks();
    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
