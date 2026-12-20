// The panel comparison fixture, as the mock actually seeds it.
//
// A capture can show that a card drew, but it can't say whether the run
// terminal rode the right row, whether a running tool kept its partial
// output without settling, or whether the attached picture is the
// rectangle table rather than a binary that drifted. Those are the facts
// a comparison against the reference rests on, so they're checked here
// against the seeded sessions rather than against the constants alone.
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "../../src/api/element_ladder.h"
#include "../../src/api/mock_client.h"

static int failures = 0;
#define CHECK(cond)                                               \
    do {                                                          \
        if (!(cond)) {                                            \
            std::printf("FAIL: %s (line %d)\n", #cond, __LINE__); \
            ++failures;                                           \
        }                                                         \
    } while (0)

namespace fix = hanabi::message_fixture;
using api::EventKind;
using api::Role;

static std::uint32_t be32(const std::string& s, std::size_t at) {
    std::uint32_t v = 0;
    for (int i = 0; i < 4; ++i)
        v = (v << 8) | static_cast<unsigned char>(s[at + i]);
    return v;
}

// The stored zlib blocks, unwrapped: the encoder writes no compression, so
// a test can read the pixels without linking a decoder.
static std::string png_rows(const std::string& png) {
    std::string idat;
    for (std::size_t at = 8; at + 8 <= png.size();) {
        const std::size_t n = be32(png, at);
        if (png.compare(at + 4, 4, "IDAT") == 0)
            idat.append(png, at + 8, n);
        at += 12 + n;
    }
    std::string rows;
    std::size_t at = 2;  // the zlib header
    while (at + 5 <= idat.size()) {
        const bool last = idat[at] != 0;
        const std::size_t n = static_cast<unsigned char>(idat[at + 1]) |
                              (static_cast<unsigned char>(idat[at + 2]) << 8);
        rows.append(idat, at + 5, n);
        at += 5 + n;
        if (last) break;
    }
    return rows;
}

static std::uint32_t pixel(const std::string& rows, int x, int y_from_bottom) {
    const int row = fix::kImageH - 1 - y_from_bottom;
    const std::size_t at =
        static_cast<std::size_t>(row) * (1 + fix::kImageW * 3) + 1 + x * 3;
    return (static_cast<std::uint32_t>(
                static_cast<unsigned char>(rows[at]))
            << 16) |
           (static_cast<std::uint32_t>(
                static_cast<unsigned char>(rows[at + 1]))
            << 8) |
           static_cast<unsigned char>(rows[at + 2]);
}

int main() {
    // A pinned now the live offsets can be read against, set before the
    // mock's clock is first asked.
    setenv("HANABI_MOCK_NOW", "1797795030", 1);
    setenv("HANABI_MESSAGE_FIXTURE_DEMO", "1", 1);
    setenv("HANABI_MESSAGE_LIVE_DEMO", "reply", 1);
    api::MockClient mock;
    const int64_t t0 = fix::kT0;
    const int64_t now = 1797795030;

    const auto rich = mock.get_session("rmessages");
    CHECK(rich.ok);
    if (!rich.ok) return 1;
    const auto& m = rich.value.messages;
    CHECK(rich.value.summary.title == fix::kTitle);
    CHECK(m.size() == 12);
    if (m.size() != 12) return 1;

    // The first exchange: attachments in order, the notice the reader can
    // see, and a run that ended interrupted.
    CHECK(m[0].role == Role::User && m[0].text == fix::kUserShort &&
          m[0].created_at == t0);
    CHECK(m[0].attachments.size() == 2);
    CHECK(m[0].attachments[0].name == "north-field.png" &&
          m[0].attachments[0].media_type == "image/png" &&
          m[0].attachments[0].file_id == fix::kImageFileId &&
          m[0].attachments[0].path.empty());
    CHECK(m[0].attachments[1].name == "harvest-notes.pdf" &&
          m[0].attachments[1].media_type == "application/pdf" &&
          m[0].attachments[1].file_id == fix::kNotesFileId);
    CHECK(m[1].kind == EventKind::Notice &&
          m[1].subtitle == "conversation_lost" && m[1].text == fix::kNotice &&
          m[1].created_at == t0 + 5);
    CHECK(m[2].text == fix::kReplyShort && m[2].created_at == t0 + 9 &&
          m[2].run_outcome == "interrupted");

    // Run two, folded: thinking and both tools on the harvest node, then
    // the long reply whole.
    CHECK(m[3].text == fix::kUserQuote && m[3].created_at == t0 + 60);
    CHECK(m[4].kind == EventKind::Thinking && m[4].text == fix::kThinking &&
          m[4].created_at == t0 + 64);
    CHECK(m[5].subtitle == "read" && m[5].text == fix::kToolRead &&
          m[5].tool_node == "cli:harvest" &&
          m[5].tool_settled_ms == (t0 + 66) * 1000 &&
          m[5].tool_result == fix::kToolReadOut);
    CHECK(m[6].subtitle == "bash" && m[6].text == fix::kToolBash &&
          m[6].tool_settled_ms == (t0 + 68) * 1000 &&
          m[6].tool_result == fix::kToolBashOut);
    CHECK(m[5].tool_duration_ms + m[6].tool_duration_ms == 2000);
    CHECK(m[7].text == fix::kReplyLong && m[7].created_at == t0 + 70);

    // The card plans natively, piece by piece, and the widget falls to its
    // own text with a door. Planning them here is what says the trees are
    // annotated rather than projections that happen to mention a table.
    CHECK(m[8].kind == EventKind::Element &&
          m[8].element().element == "std/Card" &&
          m[8].element().instance == "harvest" &&
          m[8].created_at == t0 + 71);
    const auto card = api::elements::plan_cache().plan(
        "rmessages", m[8].element().instance, m[8].element().revision,
        m[8].element().tree_json, {true, true});
    CHECK(card != nullptr);
    if (card) {
        CHECK(card->root.rung == api::elements::Rung::Native);
        CHECK(!card->door);
        CHECK(card->root.children.size() == 4);
        CHECK(card->rungs.at("std/Badge")[0] == 3);
        CHECK(card->rungs.at("std/Table")[0] == 1);
        CHECK(card->rungs.at("std/Actions")[0] == 1);
    }
    CHECK(m[9].kind == EventKind::Element &&
          m[9].element().element == "acme/Widget" &&
          m[9].element().instance == "gadget" &&
          m[9].element().projection == fix::kWidgetProjection &&
          m[9].created_at == t0 + 71);
    const auto widget = api::elements::plan_cache().plan(
        "rmessages", m[9].element().instance, m[9].element().revision,
        m[9].element().tree_json, {true, true});
    CHECK(widget != nullptr);
    if (widget) {
        CHECK(widget->root.rung == api::elements::Rung::Text);
        CHECK(widget->door && !widget->door_answers);
    }
    // Run two's terminal rides its last row; only the final completed run
    // draws a divider, and that's the renderer's rule to apply.
    CHECK(m[9].run_outcome == "completed");
    CHECK(m[10].text == fix::kUserThanks && m[10].created_at == t0 + 120);
    CHECK(m[11].text == fix::kReplyLast && m[11].created_at == t0 + 125 &&
          m[11].run_outcome == "completed");

    const auto brief = mock.get_session("rmessageshort");
    CHECK(brief.ok && brief.value.messages.size() == 2);
    if (brief.ok && brief.value.messages.size() == 2) {
        CHECK(brief.value.messages[0].attachments.empty());
        CHECK(brief.value.messages[1].run_outcome == "completed");
    }

    // The picture comes back through the durable route, and it is the
    // rectangle table: sky, sun, barn under its roof, crates, road.
    const auto picture = mock.fetch_web_image(
        std::string("/api/attachments/view?file_id=") + fix::kImageFileId);
    CHECK(picture.ok);
    if (picture.ok) {
        const std::string& png = picture.value.body;
        CHECK(png.compare(0, 8, "\x89PNG\r\n\x1a\n") == 0);
        CHECK(be32(png, 16) == 900 && be32(png, 20) == 500);
        const std::string rows = png_rows(png);
        CHECK(rows.size() == 500u * (1 + 900 * 3));
        CHECK(pixel(rows, 450, 490) == 0x87B5D6);
        CHECK(pixel(rows, 100, 425) == 0xF2C14E);
        CHECK(pixel(rows, 690, 240) == 0xA44A3F);
        CHECK(pixel(rows, 690, 310) == 0x6B4A3A);
        CHECK(pixel(rows, 450, 100) == 0x5A7D3C);
        CHECK(pixel(rows, 160, 90) == 0xC89B5A);
        CHECK(pixel(rows, 270, 90) == 0xC89B5A);
        CHECK(pixel(rows, 200, 150) == 0xB8894A);
        CHECK(pixel(rows, 450, 10) == 0x8A7A66);
    }

    const auto live = mock.get_session("rmessagelive");
    CHECK(live.ok);
    if (!live.ok) return 1;
    CHECK(live.value.summary.state == api::ThreadState::Running);
    const auto& l = live.value.messages;
    CHECK(l.size() == 6);
    if (l.size() == 6) {
        CHECK(l[0].text == fix::kLiveUser && l[0].created_at == now - 90);
        CHECK(l[1].kind == EventKind::Thinking &&
              l[1].text == fix::kLiveThinking &&
              l[1].created_at == now - 80);
        CHECK(l[2].subtitle == "read" &&
              l[2].tool_intent_ms == (now - 76) * 1000 &&
              l[2].tool_settled_ms == (now - 72) * 1000 &&
              l[2].tool_duration_ms == 4000 &&
              l[2].tool_result == "north = 412\nsouth = 268");
        CHECK(l[3].subtitle == "edit" && l[3].tool_status == "failed" &&
              l[3].tool_duration_ms == 2000 &&
              l[3].tool_result == fix::kLiveEditOut);
        // Partial output, no settled stamp, no invented duration.
        CHECK(l[4].subtitle == "bash" && l[4].text == fix::kLiveBash &&
              l[4].tool_status == "running" &&
              l[4].tool_intent_ms == (now - 64) * 1000 &&
              l[4].tool_settled_ms == 0 && l[4].tool_duration_ms == 0 &&
              l[4].tool_result == fix::kLiveBashOut);
        CHECK(l[5].text == fix::kLiveReply && l[5].created_at == now - 4);
        // Mid-sentence, an incomplete row and an unclosed fence, exactly.
        CHECK(std::string(fix::kLiveReply).find("| South | 268 |\n") !=
              std::string::npos);
        CHECK(std::string(fix::kLiveReply).substr(
                  std::string(fix::kLiveReply).size() - 5) == "count");
    }

    // Without the reply, the same run is the working state on its own. The
    // catalog cache keys on the knob, so the second reading rebuilds it.
    setenv("HANABI_MESSAGE_LIVE_DEMO", "work", 1);
    const auto work = mock.get_session("rmessagelive");
    CHECK(work.ok && work.value.messages.size() == 5);
    if (work.ok && !work.value.messages.empty())
        CHECK(work.value.messages.back().tool_status == "running");
    setenv("HANABI_MESSAGE_LIVE_DEMO", "nonsense", 1);
    CHECK(!mock.get_session("rmessagelive").ok);

    if (failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", failures);
    return 1;
}
