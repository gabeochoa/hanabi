// Where a bare keystroke and a pane click put the caret, tested without a
// window (src/ecs/focus_routing.h).
//
// The two rules share a gate on purpose -- a click and a keystroke both belong
// to the composer only when nothing above it owns the keyboard -- and they part
// on exactly one thing: a modifier. That is the shape the tests below assert,
// rather than each arm on its own, because a rule added later that forgot the
// shared gate would pass an arm-by-arm suite unchanged.
#include <cstdio>
#include <string>

#include "../../src/ecs/focus_routing.h"
#include "../../src/ecs/workspace_areas.h"

static int g_failures = 0;
#define CHECK(value)                                             \
    do {                                                         \
        if (!(value)) {                                          \
            std::printf("FAIL: %s line %d\n", #value, __LINE__); \
            ++g_failures;                                        \
        }                                                        \
    } while (0)

using ecs::model::composer_takes_typing;
using ecs::model::FocusRouting;
using ecs::model::pane_click_takes_caret;

static FocusRouting open_transcript() {
    FocusRouting in;
    in.typingLive = true;
    in.chatView = true;
    return in;
}

static void test_a_transcript_takes_both() {
    const FocusRouting in = open_transcript();
    CHECK(pane_click_takes_caret(in));
    CHECK(composer_takes_typing(in));
}

static void test_an_owner_above_the_composer_takes_neither() {
    FocusRouting in = open_transcript();
    in.typingLive = false;
    CHECK(!pane_click_takes_caret(in));
    CHECK(!composer_takes_typing(in));
}

static void test_a_focused_field_keeps_what_it_has() {
    FocusRouting in = open_transcript();
    in.textFieldFocused = true;
    CHECK(!pane_click_takes_caret(in));
    CHECK(!composer_takes_typing(in));
}

static void test_only_chat_routes() {
    FocusRouting in = open_transcript();
    in.chatView = false;
    CHECK(!pane_click_takes_caret(in));
    CHECK(!composer_takes_typing(in));
}

// The one place the two rules differ. A click with Cmd held is still a click
// at a pane; a keystroke with Cmd held is a chord somebody else answers.
static void test_a_modifier_separates_a_chord_from_typing() {
    FocusRouting in = open_transcript();
    in.modifierHeld = true;
    CHECK(pane_click_takes_caret(in));
    CHECK(!composer_takes_typing(in));
}

// Typing is never routed anywhere a click would not be.
static void test_typing_never_outruns_a_click() {
    for (int bits = 0; bits < 16; ++bits) {
        FocusRouting in;
        in.typingLive = (bits & 1) != 0;
        in.textFieldFocused = (bits & 2) != 0;
        in.chatView = (bits & 4) != 0;
        in.modifierHeld = (bits & 8) != 0;
        if (composer_takes_typing(in)) CHECK(pane_click_takes_caret(in));
    }
}

static void test_control_characters_are_not_text() {
    using ecs::model::typed_char_is_text;
    CHECK(!typed_char_is_text(0));
    CHECK(!typed_char_is_text('\n'));
    CHECK(!typed_char_is_text('\t'));
    CHECK(!typed_char_is_text(27));
    CHECK(!typed_char_is_text(31));
    CHECK(!typed_char_is_text(127));
    CHECK(typed_char_is_text(' '));
    CHECK(typed_char_is_text('a'));
    CHECK(typed_char_is_text('~'));
    CHECK(typed_char_is_text(0x00E9));
}

// A parked character is handed to the field as bytes, so a non-ASCII first
// keystroke has to survive the trip rather than being dropped or truncated.
static void test_a_parked_character_keeps_its_bytes() {
    using ecs::model::append_utf8;
    std::string out;
    append_utf8(out, 'h');
    CHECK(out == "h");
    out.clear();
    append_utf8(out, 0x00E9);  // e-acute
    CHECK(out == "\xC3\xA9");
    out.clear();
    append_utf8(out, 0x4E2D);  // CJK
    CHECK(out == "\xE4\xB8\xAD");
    out.clear();
    append_utf8(out, 0x1F600);  // emoji
    CHECK(out == "\xF0\x9F\x98\x80");
    out.clear();
    append_utf8(out, 'a');
    append_utf8(out, 'b');
    CHECK(out == "ab");
}

static void test_an_emoji_arrives_as_two_units_and_leaves_as_one_character() {
    using ecs::model::TypedRun;
    TypedRun run;
    run.offer(0xD83D);
    CHECK(run.text.empty());
    run.offer(0xDE00);
    CHECK(run.text == "\xF0\x9F\x98\x80");

    TypedRun after_text;
    for (int unit : std::initializer_list<int>{0x68, 0x69, 0xD83D, 0xDE00})
        after_text.offer(unit);
    CHECK(after_text.text == "hi\xF0\x9F\x98\x80");
}

static void test_an_unpaired_surrogate_never_reaches_the_draft() {
    using ecs::model::TypedRun;

    TypedRun trailing;
    trailing.offer('a');
    trailing.offer(0xD83D);
    CHECK(trailing.text == "a");

    TypedRun leading;
    leading.offer(0xDE00);
    leading.offer('a');
    CHECK(leading.text == "a");

    TypedRun abandoned;
    abandoned.offer(0xD83D);
    abandoned.offer('a');
    CHECK(abandoned.text == "a");

    TypedRun restarted;
    restarted.offer(0xD83D);
    restarted.offer(0xD83D);
    restarted.offer(0xDE00);
    CHECK(restarted.text == "\xF0\x9F\x98\x80");

    CHECK(!ecs::model::typed_char_is_text(0xD83D));
    CHECK(!ecs::model::typed_char_is_text(0xDE00));
    CHECK(ecs::model::typed_char_is_text(0xD7FF));
    CHECK(ecs::model::typed_char_is_text(0xE000));
}

using ecs::model::composer_holds_keyboard;
using ecs::model::KeyboardClaim;

static void test_a_composer_alone_owns_the_keyboard() {
    KeyboardClaim claim;
    CHECK(composer_holds_keyboard(claim));
    claim.observe(0, true, false, true);
    CHECK(composer_holds_keyboard(claim));
}

static void test_a_surface_raised_after_the_composer_takes_the_keyboard() {
    KeyboardClaim claim;
    claim.observe(0, true, false, true);
    CHECK(composer_holds_keyboard(claim));
    claim.observe(ecs::model::kSurfaceModalSheet, true, false, false);
    CHECK(!composer_holds_keyboard(claim));
}

static void test_a_composer_claimed_after_a_surface_keeps_the_keyboard() {
    KeyboardClaim claim;
    claim.observe(ecs::model::kSurfaceAskWaiting, false, false, false);
    CHECK(!composer_holds_keyboard(claim));
    claim.observe(ecs::model::kSurfaceAskWaiting, true, false, true);
    CHECK(composer_holds_keyboard(claim));
}

static void test_a_second_surface_outranks_a_reclaimed_composer() {
    KeyboardClaim claim;
    claim.observe(ecs::model::kSurfaceAskWaiting, false, false, false);
    claim.observe(ecs::model::kSurfaceAskWaiting, true, false, true);
    CHECK(composer_holds_keyboard(claim));
    claim.observe(ecs::model::kSurfaceAskWaiting | ecs::model::kSurfaceRowMenu,
                  true, false, false);
    CHECK(!composer_holds_keyboard(claim));
}

static void test_a_surface_leaving_hands_the_keyboard_back() {
    KeyboardClaim claim;
    claim.observe(0, true, false, true);
    claim.observe(ecs::model::kSurfaceModalSheet, true, false, false);
    CHECK(!composer_holds_keyboard(claim));
    claim.observe(0, false, false, false);
    CHECK(composer_holds_keyboard(claim));
}

static void test_only_a_deliberate_caret_is_a_claim() {
    KeyboardClaim grabbed;
    grabbed.observe(ecs::model::kSurfaceModalSheet, false, false, false);
    grabbed.observe(ecs::model::kSurfaceModalSheet, true, false, false);
    CHECK(!composer_holds_keyboard(grabbed));

    KeyboardClaim clicked;
    clicked.observe(ecs::model::kSurfaceModalSheet, false, false, false);
    clicked.observe(ecs::model::kSurfaceModalSheet, true, false, true);
    CHECK(composer_holds_keyboard(clicked));
}

static void test_a_caret_that_never_left_is_not_a_fresh_claim() {
    KeyboardClaim claim;
    claim.observe(0, true, false, true);
    claim.observe(ecs::model::kSurfaceAskWaiting, true, false, false);
    CHECK(!composer_holds_keyboard(claim));
    claim.observe(ecs::model::kSurfaceAskWaiting, true, false, true);
    CHECK(!composer_holds_keyboard(claim));
}

static void test_a_surface_still_up_never_loses_to_an_older_claim() {
    for (int bits = 0; bits < 8; ++bits) {
        KeyboardClaim claim;
        claim.observe(0, (bits & 1) != 0, false, (bits & 2) != 0);
        claim.observe(ecs::model::kSurfaceFind, (bits & 4) != 0, false, false);
        CHECK(!composer_holds_keyboard(claim));
    }
}

// The third claimant. No surface is up in any of these: the sidebar's search
// is the case the surface set cannot describe, and it has to outrank the
// composer on its own.
static void test_a_field_claimed_after_the_composer_takes_the_keyboard() {
    KeyboardClaim claim;
    claim.observe(0, true, false, true);
    CHECK(composer_holds_keyboard(claim));
    claim.observe(0, false, true, true);
    CHECK(!composer_holds_keyboard(claim));
}

static void test_a_composer_clicked_after_a_field_takes_it_back() {
    KeyboardClaim claim;
    claim.observe(0, false, true, true);
    CHECK(!composer_holds_keyboard(claim));
    claim.observe(0, true, false, true);
    CHECK(composer_holds_keyboard(claim));
}

static void test_a_caret_leaving_a_field_hands_the_keyboard_back() {
    KeyboardClaim claim;
    claim.observe(0, true, false, true);
    claim.observe(0, false, true, true);
    CHECK(!composer_holds_keyboard(claim));
    claim.observe(0, false, false, false);
    CHECK(composer_holds_keyboard(claim));
}

static void test_only_a_deliberate_caret_in_a_field_is_a_claim() {
    KeyboardClaim grabbed;
    grabbed.observe(0, true, false, true);
    grabbed.observe(0, false, true, false);
    CHECK(composer_holds_keyboard(grabbed));

    KeyboardClaim clicked;
    clicked.observe(0, true, false, true);
    clicked.observe(0, false, true, true);
    CHECK(!composer_holds_keyboard(clicked));
}

// The order between the two is the whole of it, exactly as it is for a
// surface: a field the reader left and came back to outranks the composer
// again, and a composer clicked after the field outranks the field.
static void test_a_field_and_the_composer_trade_the_keyboard_by_order() {
    KeyboardClaim claim;
    claim.observe(0, false, true, true);
    CHECK(!composer_holds_keyboard(claim));
    claim.observe(0, true, false, true);
    CHECK(composer_holds_keyboard(claim));
    claim.observe(0, false, true, true);
    CHECK(!composer_holds_keyboard(claim));
    claim.observe(0, true, false, true);
    CHECK(composer_holds_keyboard(claim));
}

static void test_a_live_field_never_loses_to_an_older_claim() {
    for (int bits = 0; bits < 4; ++bits) {
        KeyboardClaim claim;
        claim.observe((bits & 1) != 0 ? ecs::model::kSurfaceFind : 0u, true,
                      false, true);
        claim.observe((bits & 2) != 0 ? ecs::model::kSurfaceFind : 0u, false,
                      true, true);
        CHECK(!composer_holds_keyboard(claim));
    }
}

// A field the caret has left stops outranking the composer even while the
// surface that was up when it claimed is still there, so the two claimants are
// read independently rather than as one "somebody else" flag.
static void test_a_surface_and_a_field_are_ranked_separately() {
    KeyboardClaim claim;
    claim.observe(ecs::model::kSurfaceFind, false, false, false);
    claim.observe(ecs::model::kSurfaceFind, true, false, true);
    CHECK(composer_holds_keyboard(claim));
    claim.observe(ecs::model::kSurfaceFind, false, true, true);
    CHECK(!composer_holds_keyboard(claim));
    claim.observe(ecs::model::kSurfaceFind, false, false, false);
    CHECK(composer_holds_keyboard(claim));
}

static void test_a_yielded_caret_returns_to_the_pane_that_yielded_it() {
    using ecs::model::CaretYield;
    using ecs::model::ComposerIds;
    const ComposerIds pane0{85, 84};
    const ComposerIds pane1{100, 99};
    const long long FAKE = -2;
    const auto frame = [](CaretYield& y, long long focus, bool anyComposer, bool owns,
                          const ComposerIds& ids0, const ComposerIds& ids1) {
        struct Out { bool yield0, restore0, yield1, restore1; } o{};
        long long f = focus;
        o.yield0 = y.should_yield(f, ids0, anyComposer, owns);
        if (o.yield0) { y.yield(0); f = -2; }
        o.restore0 = y.should_restore(0, owns, anyComposer && f != -2);
        if (o.restore0) y.settled();
        o.yield1 = y.should_yield(f, ids1, anyComposer && f != -2, owns);
        if (o.yield1) { y.yield(1); f = -2; }
        o.restore1 = y.should_restore(1, owns, anyComposer && f != -2);
        if (o.restore1) y.settled();
        return o;
    };
    (void)FAKE;

    {
        CaretYield y;
        auto o = frame(y, 100, true, false, pane0, pane1);
        CHECK(!o.yield0 && !o.restore0 && o.yield1 && !o.restore1);
        CHECK(y.yielded() && y.pane == 1);
        o = frame(y, -2, false, false, pane0, pane1);
        CHECK(!o.yield0 && !o.restore0 && !o.yield1 && !o.restore1);
        o = frame(y, -2, false, true, pane0, pane1);
        CHECK(!o.restore0 && o.restore1);
        CHECK(!y.yielded());
    }
    {
        CaretYield y;
        auto o = frame(y, 99, true, false, pane0, pane1);
        CHECK(!o.yield0 && o.yield1 && y.pane == 1);
        o = frame(y, -2, false, true, pane0, pane1);
        CHECK(!o.restore0 && o.restore1 && !y.yielded());
    }
    {
        CaretYield y;
        auto o = frame(y, 85, true, false, pane0, pane1);
        CHECK(o.yield0 && !o.yield1 && y.pane == 0);
        o = frame(y, -2, false, true, pane0, pane1);
        CHECK(o.restore0 && !o.restore1 && !y.yielded());
    }
    {
        CaretYield y;
        CHECK(y.should_yield(85, pane0, true, false));
        y.yield(0);
        CHECK(!y.should_restore(0, false, false));
        CHECK(y.should_restore(0, true, false));
        y.settled();
        CHECK(!y.yielded());
    }
    {
        CaretYield y;
        CHECK(!y.should_yield(500, pane0, false, false));
        CHECK(!y.should_yield(100, pane0, true, false));
        CHECK(!y.should_yield(-1, pane0, true, false));
        y.yield(1);
        CHECK(y.should_yield(85, pane0, true, false));
        y.yield(0);
        CHECK(y.pane == 0);
        CHECK(!y.should_restore(1, true, false) && y.should_restore(0, true, false));
    }
    {
        CaretYield y;
        y.yield(1);
        CHECK(!y.should_restore(1, true, true));
        CHECK(!y.should_restore(0, true, true));
        CHECK(y.should_yield(85, pane0, true, false));
        y.yield(0);
        CHECK(!y.should_restore(1, true, false) && y.should_restore(0, true, false));
    }
    {
        using In = CaretYield::ReconcileInputs;
        const auto split = [&](long long focus, int settingsPane = -1, bool owns = false) {
            In in; in.splitView = true; in.settingsPane = settingsPane; in.settingsTab = false;
            in.focusedPane = 1; in.focusIdAtStart = focus; in.composerOwnsInput = owns;
            in.ids = {pane0, pane1}; return in;
        };
        const auto single = [&](long long focus, int focusedPane, bool settingsTab) {
            In in; in.splitView = false; in.settingsPane = settingsTab ? focusedPane : -1;
            in.settingsTab = settingsTab; in.focusedPane = focusedPane; in.focusIdAtStart = focus;
            in.ids = {pane0, pane1}; return in;
        };
        CaretYield y;
        y.yield(1);
        y.reconcile(split(-2, 1));
        CHECK(!y.yielded());
        y.yield(1);
        y.reconcile(single(-2, 1, true));
        CHECK(!y.yielded());
        y.yield(1);
        y.reconcile(single(-2, 0, false));
        CHECK(!y.yielded());
        y.yield(0);
        y.reconcile(single(-2, 0, false));
        CHECK(y.yielded() && y.pane == 0);
        y.settled();
        y.yield(1);
        y.reconcile(split(-2));
        CHECK(y.yielded() && y.pane == 1);
        y.reconcile(split(0));
        CHECK(y.yielded() && y.pane == 1);
        y.reconcile(split(-1));
        CHECK(y.yielded() && y.pane == 1);
        y.reconcile(split(100));
        CHECK(y.yielded() && y.pane == 1);
        y.reconcile(split(99));
        CHECK(y.yielded() && y.pane == 1);
        y.reconcile(split(700));
        CHECK(y.yielded() && y.pane == 1);
        y.reconcile(split(85));
        CHECK(!y.yielded());
        CHECK(!y.should_restore(1, true, true) && !y.should_restore(0, true, true));
        y.yield(1);
        y.reconcile(split(100, -1, true));
        CHECK(!y.yielded());
        y.reconcile(split(0, -1, true));
        CHECK(!y.yielded());
        CHECK(!y.should_restore(1, true, false) && !y.should_restore(0, true, false));
        y.yield(1);
        y.reconcile(split(99, -1, true));
        CHECK(!y.yielded());
        y.yield(1);
        y.reconcile(split(100, -1, false));
        CHECK(y.yielded() && y.pane == 1);
        y.reconcile(split(-2, -1, true));
        CHECK(y.yielded() && y.pane == 1);
        CHECK(y.should_restore(1, true, false));
        y.yield(1);
        y.reconcile(split(84));
        CHECK(!y.yielded());
        CHECK(y.should_yield(84, pane0, true, false));
        y.yield(0);
        CHECK(y.pane == 0);
        CHECK(CaretYield::composer_draws(true, 0, -1, false, 1) && CaretYield::composer_draws(true, 1, -1, false, 1));
        CHECK(!CaretYield::composer_draws(true, 1, 1, false, 0) && CaretYield::composer_draws(true, 0, 1, false, 0));
        CHECK(!CaretYield::composer_draws(false, 1, -1, false, 0) && CaretYield::composer_draws(false, 0, -1, false, 0));
        CHECK(!CaretYield::composer_draws(false, 0, 0, true, 0) && !CaretYield::composer_draws(false, 1, 0, true, 0));
    }
    {
        using In = CaretYield::ReconcileInputs;
        const auto tiled = [&](long long focus, int panes, int settingsPane = -1) {
            In in; in.splitView = true; in.paneCount = panes; in.settingsPane = settingsPane;
            in.focusedPane = 0; in.focusIdAtStart = focus;
            for (int i = 0; i < panes; ++i)
                in.ids.push_back(ecs::model::ComposerIds{200 + i, 300 + i});
            return in;
        };
        CaretYield y;
        y.yield(3);
        y.reconcile(tiled(-2, 4));
        CHECK(y.yielded() && y.pane == 3);
        y.reconcile(tiled(201, 4));
        CHECK(!y.yielded());
        y.yield(3);
        y.reconcile(tiled(303, 4));
        CHECK(y.yielded() && y.pane == 3);
        y.reconcile(tiled(-2, 4, 3));
        CHECK(!y.yielded());
        y.yield(2);
        y.reconcile(tiled(-2, 3, 2));
        CHECK(!y.yielded());
        // Nothing caps a window at 32 panes, and the ids used to be a
        // fixed array the caller filled past its end.
        y.yield(35);
        y.reconcile(tiled(335, 36));
        CHECK(y.yielded() && y.pane == 35);
    }
    {
        ecs::model::KeyboardClaim claim;
        claim.observe(0, true, false, true);
        CHECK(ecs::model::composer_holds_keyboard(claim));
        claim.observe(1, true, false, false);
        CHECK(!ecs::model::composer_holds_keyboard(claim));
        CaretYield y;
        CHECK(y.should_yield(100, pane1, true, ecs::model::composer_holds_keyboard(claim)));
        y.yield(1);
        CHECK(!y.should_restore(0, ecs::model::composer_holds_keyboard(claim), false));
        CHECK(!y.should_restore(1, ecs::model::composer_holds_keyboard(claim), false));
        claim.observe(0, false, false, false);
        CHECK(ecs::model::composer_holds_keyboard(claim));
        CHECK(!y.should_restore(0, ecs::model::composer_holds_keyboard(claim), false));
        CHECK(y.should_restore(1, ecs::model::composer_holds_keyboard(claim), false));
    }
    {
        CaretYield y;
        y.yield(1);
        CHECK(!y.should_restore(1, true, true));
        CHECK(!y.should_restore(0, true, true));
        CHECK(y.should_restore(1, true, false));
    }
    {
        ecs::model::KeyboardClaim claim;
        claim.observe(0, true, false, true);
        claim.observe(1, true, false, false);
        CaretYield y;
        y.yield(1);
        claim.observe(0, false, true, true);
        CHECK(!ecs::model::composer_holds_keyboard(claim));
        CHECK(!y.should_restore(1, ecs::model::composer_holds_keyboard(claim), false));
        CHECK(!y.should_yield(700, pane1, false, ecs::model::composer_holds_keyboard(claim)));
        claim.observe(0, false, false, false);
        CHECK(ecs::model::composer_holds_keyboard(claim));
        CHECK(y.should_restore(1, ecs::model::composer_holds_keyboard(claim), false));
        CHECK(!y.should_restore(0, ecs::model::composer_holds_keyboard(claim), false));
    }
}

using ecs::model::WorkspaceArea;

static void test_the_tree_says_which_area_a_control_is_in() {
    using ecs::model::workspace_area_of;
    CHECK(workspace_area_of({"sb_search_text", "sb_search", "sidebar"}) ==
          WorkspaceArea::Sidebar);
    CHECK(workspace_area_of({"tab_active"}) == WorkspaceArea::Tabs);
    CHECK(workspace_area_of({"session_chip_t2"}) == WorkspaceArea::Tabs);
    CHECK(workspace_area_of({"pane_header_search", "main_pane"}) ==
          WorkspaceArea::Pane);
    // The composer bar sits inside the pane, so the innermost claim wins.
    CHECK(workspace_area_of({"composer_attach", "composer_bar", "main_pane"}) ==
          WorkspaceArea::Composer);
    CHECK(workspace_area_of({"settings_chord_switch_open_settings",
                             "settings_panel"}) == WorkspaceArea::Pane);
    CHECK(workspace_area_of({"companion_tab_1", "companion_panel"}) ==
          WorkspaceArea::Panel);
    // A sheet or a menu is nobody's area, whatever it was opened from.
    CHECK(workspace_area_of({"tab_menu_close", "tab_menu"}) ==
          WorkspaceArea::None);
    CHECK(workspace_area_of({"palette_input"}) == WorkspaceArea::None);
}

static void test_f6_wraps_and_skips_what_is_not_on_screen() {
    using ecs::model::workspace_area_step;
    const std::array<bool, 5> chat{true, true, true, true, false};
    CHECK(workspace_area_step(WorkspaceArea::Sidebar, 1, chat) ==
          WorkspaceArea::Tabs);
    CHECK(workspace_area_step(WorkspaceArea::Composer, 1, chat) ==
          WorkspaceArea::Sidebar);
    CHECK(workspace_area_step(WorkspaceArea::Sidebar, -1, chat) ==
          WorkspaceArea::Composer);
    const std::array<bool, 5> panel{true, true, true, true, true};
    CHECK(workspace_area_step(WorkspaceArea::Composer, 1, panel) ==
          WorkspaceArea::Panel);
    // From nowhere, forward starts first and backward starts last.
    CHECK(workspace_area_step(WorkspaceArea::None, 1, chat) ==
          WorkspaceArea::Sidebar);
    CHECK(workspace_area_step(WorkspaceArea::None, -1, chat) ==
          WorkspaceArea::Composer);
    const std::array<bool, 5> empty{};
    CHECK(workspace_area_step(WorkspaceArea::Pane, 1, empty) ==
          WorkspaceArea::None);
}

static void test_each_area_remembers_where_it_was_left() {
    ecs::model::WorkspaceFocus focus;
    focus.observe(WorkspaceArea::Sidebar, 41, "chat_row");
    focus.observe(WorkspaceArea::Composer, 42, "composer_attach");
    // A sheet over the top doesn't cost the place underneath it.
    focus.observe(WorkspaceArea::None, 43, "palette_input");
    CHECK(focus.current == WorkspaceArea::Composer);
    CHECK(focus.of(WorkspaceArea::Sidebar).entity == 41);
    CHECK(focus.of(WorkspaceArea::Composer).name == "composer_attach");
    // Moving inside an area moves only that area's memory.
    focus.observe(WorkspaceArea::Sidebar, 44, "sb_search_text");
    CHECK(focus.of(WorkspaceArea::Sidebar).entity == 44);
    CHECK(focus.of(WorkspaceArea::Composer).entity == 42);
}

int main() {
    test_a_yielded_caret_returns_to_the_pane_that_yielded_it();
    test_a_transcript_takes_both();
    test_an_owner_above_the_composer_takes_neither();
    test_a_focused_field_keeps_what_it_has();
    test_only_chat_routes();
    test_a_modifier_separates_a_chord_from_typing();
    test_typing_never_outruns_a_click();
    test_control_characters_are_not_text();
    test_a_parked_character_keeps_its_bytes();
    test_an_emoji_arrives_as_two_units_and_leaves_as_one_character();
    test_an_unpaired_surrogate_never_reaches_the_draft();
    test_a_composer_alone_owns_the_keyboard();
    test_a_surface_raised_after_the_composer_takes_the_keyboard();
    test_a_composer_claimed_after_a_surface_keeps_the_keyboard();
    test_a_second_surface_outranks_a_reclaimed_composer();
    test_a_surface_leaving_hands_the_keyboard_back();
    test_only_a_deliberate_caret_is_a_claim();
    test_a_caret_that_never_left_is_not_a_fresh_claim();
    test_a_surface_still_up_never_loses_to_an_older_claim();
    test_a_field_claimed_after_the_composer_takes_the_keyboard();
    test_a_composer_clicked_after_a_field_takes_it_back();
    test_a_caret_leaving_a_field_hands_the_keyboard_back();
    test_only_a_deliberate_caret_in_a_field_is_a_claim();
    test_a_field_and_the_composer_trade_the_keyboard_by_order();
    test_a_live_field_never_loses_to_an_older_claim();
    test_a_surface_and_a_field_are_ranked_separately();
    test_the_tree_says_which_area_a_control_is_in();
    test_f6_wraps_and_skips_what_is_not_on_screen();
    test_each_area_remembers_where_it_was_left();
    if (g_failures == 0) {
        std::printf("OK\n");
        return 0;
    }
    std::printf("%d failure(s)\n", g_failures);
    return 1;
}
