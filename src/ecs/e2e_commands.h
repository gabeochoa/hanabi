#pragma once

// ---------------------------------------------------------------------------
// Scripted-UI commands that only hanabi can implement.
//
// afterhours' e2e vocabulary is deliberately generic: click a point, type a
// key, assert on visible text. Four things this app's scripts need are not
// expressible in it, and all four are the reason a test has read as a
// flake here rather than as a broken app:
//
//   require_thread <id>   A script that asserts on a transcript has a
//                         PRECONDITION -- that thread is open and its
//                         messages are on screen. Until now the only way to
//                         say it was a `# settings:` line the script's own
//                         reader could not see the effect of, and when the
//                         precondition did not hold the script did not say
//                         so: it ran on, and the first content assertion
//                         failed with "text not found" and a dump of the
//                         sidebar. Three investigations in one session read
//                         that dump as a broken feature. This states the
//                         precondition IN the script, waits for it, and
//                         fails naming what was open instead
//                         (afterhours_gaps.md #117, #232).
//
//   click_link <id>       A tracker id is a byte range inside a wrapped
//                         label, not an element, so there is no name to
//                         click (gap #51) and the script pinned the pixel.
//                         The pixel rots every time the transcript's layout
//                         moves -- twice so far, 321px and 26px, each time
//                         read as "the link feature broke". The renderer
//                         derives the rect anyway; this aims at its centre.
//
//   expect_panes <left> <right> <focus>
//                         Assert both pane contents and the focus owner without
//                         relying on which transcript lines are in the
//                         viewport.
//
//   reset_clipboard_probe  Clear the test-only write generation.
//   expect_clipboard <text> Assert that a fresh tab-menu copy reached the
//                           platform clipboard rather than only changing UI.
//
//   expect_not_focused <name>
//                         The inverse of afterhours' expect_focused, which has
//                         no negation. A widget the app deliberately takes OUT
//                         of the focus ring -- an ask option row behind a modal
//                         sheet -- can only be asserted about by naming what
//                         focus_ui failed to move. Without it the scripts said
//                         nothing at all about the removal, and deleting the
//                         disabled/tab-stop treatment left every arm green.
//
// Registered from run_e2e BEFORE register_unknown_handler, which is the
// ordering the unknown handler's own error message asks for.
// ---------------------------------------------------------------------------

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <format>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <map>
#include <memory>
#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <afterhours/src/image.h>
#include <afterhours/src/plugins/clipboard.h>
#include "e2e_coord_args.h"
#include "../lava_gpu.h"
#include "../api/attachments.h"
#include "../api/disk_cache.h"
#include "../api/mock_client.h"
#include "../ui/secondary_surface_geometry.h"
#include "../api/mock_hooks.h"
#include "../util/gpu_mem.h"
#include <mach/mach.h>
#include <malloc/malloc.h>
#include "../api/issue_runner.h"
#include "bug_report_open.h"
#include "../build_stamp.h"
#include "../native_capture_probe.h"
#include "capture_marker_system.h"
#include "../native_menu.h"
#include "../util/capture_clock.h"
#include "../native_snooze_prompt.h"
#include "../native_extras.h"
#include "snooze_store_expect.h"
#include "tab_keep_flash.h"
#include "companion_open.h"
#include "tab_model.h"
#include "pane_zoom_system.h"
#include "ui_clock.h"
#include "../resize_drive.h"
#include "../util/prof.h"
#include "../util/draw_budget.h"
#include "../test_hooks.h"
#include "../api/mock_journal.h"
#include <afterhours/src/plugins/e2e_testing/platform_test_input.h>
#include "../ui/background.h"
#include "../ui/viewport.h"
#include "background_pane.h"
#include "../ui/font_system.h"
#include "../ui/link_detect.h"
#include "../ui/text_select.h"
#include "../ui_context.h"
#include "../util/clipboard.h"
#include "../util/gfx_resize.h"
#include "../util/latency.h"
#include "../util/soak.h"
#include "../util/click_sweep.h"
#include "../ui/control_state.h"
#include "../ui/reply_quote.h"
#include "../ui/tooltip.h"
#include "tooltip_system.h"
#include "../a11y_bridge.h"
#include "catalog_board_data.h"
#include "components.h"
#include "sidebar_buckets.h"
#include "../menu_catalog.h"
#include "../menubar.h"
#include "../ui/settings_catalog.h"
#include "click_observer_system.h"
#include "pane_state.h"
#include "transcript_reconcile.h"
#include "../ui/status_mark.h"
#include "../ui/title_emoji.h"
#include "../plugins/native_plugins.h"
#include "../plugins/plugin_host.h"

extern "C" void metal_graphics_census(void);
extern "C" void metal_draw_buffer_sizes(int* vertices, int* commands);

namespace hanabi::e2e {

// A handler that retries has to give up before the runner's generic 30-frame
// timeout does, or the failure reads "Command 'x' timed out" and says nothing
// about what was wrong. 24 leaves the diagnosis to the command.
inline constexpr int kGiveUpFrame = 24;

inline ecs::AppComponent* app_component() {
    auto q = afterhours::EntityQuery({.force_merge = true})
                 .whereHasComponent<ecs::AppComponent>()
                 .gen();
    if (q.empty()) return nullptr;
    return &q[0].get().get<ecs::AppComponent>();
}

struct HandleRequireThreadCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("require_thread")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("require_thread requires a thread id");
            return;
        }
        const std::string& want = cmd.arg(0);
        const ecs::AppComponent* app = app_component();
        // Any pane will do. The precondition this states is "the thread is
        // on screen with content", and with a split open it is on screen if
        // either pane holds it -- the assertions below read the frame, not
        // the focus.
        const auto holds = [&want](const ecs::Pane& p) {
            return p.openSession && p.openSession->summary.id == want &&
                   !p.openSession->messages.empty();
        };
        bool ok = false;
        if (app != nullptr)
            for (const auto& p : app->panes)
                if (holds(p)) ok = true;
        if (ok) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        std::string open = "nothing";
        size_t msgs = 0;
        if (app != nullptr && app->pane().openSession) {
            open = app->pane().openSession->summary.id;
            msgs = app->pane().openSession->messages.size();
        }
        cmd.fail(std::format(
            "precondition not met: thread '{}' is not open with content "
            "(open={}, messages={}). The assertions below this line would "
            "have been checked against a screen that does not have the "
            "thread on it.",
            want, open, msgs));
    }
};

// expect_palette_tally <visible>: the empty palette's painted tally,
// counted from the sources the palette reads rather than spelled out in
// the script. A script that says "9 of 750" is wrong the day a Settings
// row or a menu command lands, and it stayed wrong on main once already
// while every change around it was blamed for the failure. This counts
// the same admission rules the corpus uses -- enabled menu commands,
// visible threads, tabs, listed panes and rows, views and Spaces --
// so a row the corpus drops still fails here, and a row somebody adds
// doesn't.
struct HandleExpectPaletteTallyCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    static std::size_t empty_palette_rows(ecs::AppComponent& app) {
        std::size_t rows = 1;  // New conversation
        for (const auto command : hanabi::menu_catalog::palette_commands(
                 [](auto c) { return menubar_command_enabled(static_cast<int>(c)); }))
            // The empty palette holds New Conversation back as a command,
            // because its own first row already says it.
            if (command != hanabi::shortcuts::Command::NewTask) ++rows;
        std::vector<std::string> openTabs;
        for (const auto& ref : hanabi::entities_with<ecs::Tab>())
            openTabs.push_back(ref->get<ecs::Tab>().sessionId);
        std::sort(openTabs.begin(), openTabs.end());
        openTabs.erase(std::unique(openTabs.begin(), openTabs.end()),
                       openTabs.end());
        const auto is_tab = [&](std::string_view id) {
            return std::binary_search(openTabs.begin(), openTabs.end(), id);
        };
        ecs::model::VisibilityRules rules;
        rules.showHidden = Settings::get().get_show_hidden_sessions();
        rules.hidePattern = Settings::get().get_hide_sessions_matching();
        rules.showAutomation = app.showAutomation;
        const auto take_session = [&](const auto& session) {
            if (!session.title.empty() &&
                ecs::model::sidebar_visible(session, rules))
                ++rows;
        };
        for (const auto& session : app.sessions) take_session(session);
        app.coldSessions.scan_packed([&](std::string_view packed) {
            take_session(api::catalog_packed::probe(packed));
        });
        // Children join the empty palette only as open tabs; the rest
        // wait for a query.
        const auto take_kid = [&](const auto& kid) {
            if (is_tab(kid.id) && !kid.title.empty() &&
                !ecs::model::is_hidden_session(kid, rules))
                ++rows;
        };
        for (const auto& kid : app.subagentSessions) take_kid(kid);
        for (const std::string& id : openTabs)
            if (const auto kid = app.coldChildren.find(id)) take_kid(*kid);
        namespace cat = hanabi::settings_catalog;
        for (const auto& pane : cat::kPanes)
            if (pane.listed) ++rows;
        for (const auto& row : cat::kRows)
            if (cat::pane_info(row.pane).listed) ++rows;
        for (const auto& shelf : Settings::get().saved_views().shelves())
            if (shelf.id != "spaces" || !app.spaces.empty()) ++rows;
        for (const auto& space : app.spaces)
            if (!space.name.empty()) ++rows;
        return rows;
    }

    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_palette_tally")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_palette_tally requires the visible row count");
            return;
        }
        ecs::AppComponent* app = app_component();
        std::string want;
        if (app != nullptr && app->paletteQuery.empty()) {
            const std::size_t total = empty_palette_rows(*app);
            want = cmd.arg(0) + " of " + std::to_string(total);
            if (afterhours::testing::VisibleTextRegistry::instance().contains(want)) {
                cmd.consume();
                return;
            }
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        std::string painted = "no tally";
        for (const std::string& text :
             afterhours::testing::VisibleTextRegistry::instance().get_texts())
            if (text.find("term:") != std::string::npos) painted = text;
        cmd.fail(std::format(
            "expect_palette_tally: the palette paints '{}', and its sources "
            "hold '{}' (query='{}')",
            painted, want, app != nullptr ? app->paletteQuery : std::string()));
    }
};

struct HandleOpenThreadCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("open_thread")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("open_thread requires a thread id");
            return;
        }
        auto q = afterhours::EntityQuery({.force_merge = true}).whereHasComponent<ecs::AppComponent>().gen();
        if (q.empty()) {
            cmd.fail("open_thread: no app");
            return;
        }
        ecs::AppComponent& app = q[0].get().get<ecs::AppComponent>();
        const std::string& want = cmd.arg(0);
        bool known = false;
        known = app.find_summary(want) != nullptr;
        if (!known) {
            if (cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail(std::format("open_thread: no session '{}' in the list", want));
            return;
        }
        app.requestOpenTab = want;
        cmd.consume();
    }
};

struct HandleClickLinkCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || (!cmd.is("click_link") && !cmd.is("right_click_link") &&
                                  !cmd.is("right_click_beside_link")))
            return;
        if (!cmd.has_args(1)) {
            cmd.fail("click_link requires a link id");
            return;
        }
        const std::string& want = cmd.arg(0);
        const auto& painted = links::painted_rects();
        const auto it = painted.find(want);
        if (it != painted.end()) {
            const auto& r = it->second;
            if (cmd.is("click_link")) {
                afterhours::testing::test_input::simulate_click(
                    r.x + r.width * 0.5f, r.y + r.height * 0.5f);
            } else if (cmd.is("right_click_link")) {
                afterhours::testing::test_input::simulate_right_click(
                    r.x + r.width * 0.5f, r.y + r.height * 0.5f);
            } else {
                afterhours::testing::test_input::simulate_right_click(
                    r.x + r.width + 12.0f, r.y + r.height * 0.5f);
            }
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        std::string seen;
        for (const auto& [id, r] : painted) {
            if (!seen.empty()) seen += ", ";
            seen += id;
        }
        cmd.fail(std::format(
            "no link '{}' painted on screen. Links drawn this run: {}", want,
            seen.empty() ? "(none)" : seen));
    }
};

inline std::string joined_args(
    const afterhours::testing::PendingE2ECommand& cmd, size_t first) {
    std::string out;
    for (size_t i = first; i < cmd.args.size(); ++i) {
        if (!out.empty()) out.push_back(' ');
        out += cmd.arg(i);
    }
    if (out.size() >= 2 &&
        ((out.front() == '"' && out.back() == '"') ||
         (out.front() == '\'' && out.back() == '\'')))
        return out.substr(1, out.size() - 2);
    return out;
}

struct HandleExpectPanesCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_panes")) return;
        if (!cmd.has_args(3)) {
            cmd.fail("expect_panes requires left_id right_id focused_index");
            return;
        }
        const ecs::AppComponent* app = app_component();
        const int focused = cmd.arg_as<int>(2);
        const auto holds = [](const ecs::Pane& pane, const std::string& id) {
            return pane.selectedId == id && pane.openSession &&
                   pane.openSession->summary.id == id;
        };
        if (app != nullptr && app->splitOpen &&
            holds(app->panes[0], cmd.arg(0)) &&
            holds(app->panes[1], cmd.arg(1)) && app->focusedPane == focused) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        const std::string left = app != nullptr && app->panes[0].openSession
                                     ? app->panes[0].openSession->summary.id
                                     : "-";
        const std::string right = app != nullptr && app->panes[1].openSession
                                      ? app->panes[1].openSession->summary.id
                                      : "-";
        cmd.fail(
            std::format("pane mismatch: left={} right={} focused={} split={}",
                        left, right, app != nullptr ? app->focusedPane : -1,
                        app != nullptr && app->splitOpen));
    }
};

// expect_pane_identity
//
// Every visible pane shows the conversation its strip selects: the
// pane's selection matches the layout document's, and a settled
// transcript belongs to that selection rather than to whichever
// thread loaded last. A strip can read perfectly while the body
// under it shows another pane's chat, which is exactly the failure
// a text assertion on titles cannot see.
struct HandleExpectPaneIdentityCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_pane_identity")) return;
        namespace M = ecs::model;
        const ecs::AppComponent* app = app_component();
        const M::LayoutWindow* window =
            app != nullptr ? app->layoutDocument.live_window() : nullptr;
        std::string wrong;
        if (app == nullptr || window == nullptr) {
            wrong = "no app or window";
        } else {
            const auto order = M::shell_pane_order(
                app->layoutDocument, *window, M::effective_pane_zoom(*app));
            if (order.size() != app->active_pane_count())
                wrong = std::format("document shows {} panes, app holds {}",
                                    order.size(), app->active_pane_count());
            for (std::size_t i = 0; wrong.empty() && i < order.size() &&
                                    i < app->panes.size(); ++i) {
                const M::LayoutNode* tabs = M::layout_find(window->root, order[i]);
                const M::LayoutNode* shown =
                    tabs != nullptr ? M::layout_selected_child(*tabs) : nullptr;
                const std::string want =
                    shown != nullptr ? M::layout_tab_id(*shown) : std::string();
                const ecs::Pane& pane = app->panes[i];
                const std::string held = pane.openSession
                                             ? pane.openSession->summary.id
                                             : std::string("-");
                if (pane.layoutTabs != order[i] || pane.selectedId != want)
                    wrong = std::format(
                        "pane {} strip={} (want {}) selected={} (want {}) held={}",
                        i, pane.layoutTabs, order[i], pane.selectedId, want, held);
                else if (!want.empty() && !M::is_reserved_tab(want) &&
                         !M::is_empty_cell(want) &&
                         (pane.transcriptState != ecs::LoadState::Loaded ||
                          held != want))
                    wrong = std::format(
                        "pane {} selected={} held={} state={}", i, want, held,
                        static_cast<int>(pane.transcriptState));
            }
        }
        if (wrong.empty()) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail("pane identity mismatch: " + wrong);
    }
};

inline std::uint64_t fingerprint(std::string_view value) {
    std::uint64_t hash = 1469598103934665603ULL;
    for (const unsigned char c : value) {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    return hash;
}

struct HandleSplitTabCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("split_tab")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("split_tab requires <session> <right|left|down|up>");
            return;
        }
        ecs::AppComponent* app = app_component();
        auto* strip = ecs::find_singleton<ecs::TabStripComponent>();
        if (app == nullptr || strip == nullptr) {
            cmd.fail("split_tab: no app");
            return;
        }
        const std::string& dir = cmd.arg(1);
        const bool vertical = dir == "down" || dir == "up";
        const bool after = dir == "right" || dir == "down";
        if (!vertical && !after && dir != "left") {
            cmd.fail("split_tab: direction is right, left, down or up");
            return;
        }
        // By id through the document, because a panel inside a
        // Multiplex has no tab entity and splitting one of those is
        // half of what this command is for.
        namespace M = ecs::model;
        const M::LayoutDirection direction =
            vertical ? (after ? M::LayoutDirection::Down : M::LayoutDirection::Up)
                     : (after ? M::LayoutDirection::Right : M::LayoutDirection::Left);
        if (!M::layout_place_of(app->layoutDocument, cmd.arg(0)).found) {
            cmd.fail("split_tab: no open tab for " + cmd.arg(0));
            return;
        }
        if (!M::split_panel(*strip, *app, cmd.arg(0), direction))
            cmd.fail("split_tab: " + cmd.arg(0) + " cannot split that way");
        else cmd.consume();
    }
};

struct HandleMoveTabCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("move_tab")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("move_tab requires <session> <group>");
            return;
        }
        ecs::AppComponent* app = app_component();
        auto* strip = ecs::find_singleton<ecs::TabStripComponent>();
        if (app == nullptr || strip == nullptr) {
            cmd.fail("move_tab: no app");
            return;
        }
        for (const auto id : strip->tabOrder) {
            auto opt = afterhours::EntityHelper::getEntityForID(id);
            if (!opt.valid() || !opt->has<ecs::Tab>() || opt->get<ecs::Tab>().sessionId != cmd.arg(0))
                continue;
            ecs::model::move_tab_to_group(*strip, *app, id, cmd.arg_as<int>(1));
            cmd.consume();
            return;
        }
        cmd.fail("move_tab: no open tab for " + cmd.arg(0));
    }
};

struct HandleExpectGroupsCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    static std::string layout() {
        auto* strip = ecs::find_singleton<ecs::TabStripComponent>();
        if (strip == nullptr) return "(no strip)";
        std::map<int, std::string> rows;
        for (const auto id : strip->tabOrder) {
            auto opt = afterhours::EntityHelper::getEntityForID(id);
            if (!opt.valid() || !opt->has<ecs::Tab>()) continue;
            std::string& row = rows[opt->get<ecs::Tab>().group];
            if (!row.empty()) row += ",";
            row += opt->get<ecs::Tab>().sessionId;
        }
        std::string out;
        for (const auto& [group, row] : rows) {
            (void)group;
            if (!out.empty()) out += "|";
            out += row;
        }
        return out;
    }

    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_groups")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_groups requires <a,b|c> [focused_pane] [shown,per,pane]");
            return;
        }
        const ecs::AppComponent* app = app_component();
        const std::string have = layout();
        std::string shown;
        if (app != nullptr)
            for (std::size_t i = 0; i < app->active_pane_count(); ++i) {
                if (i > 0) shown += ",";
                shown += app->panes[i].selectedId;
            }
        bool ok = app != nullptr && have == cmd.arg(0);
        if (ok && cmd.has_args(2)) ok = app->focusedPane == cmd.arg_as<int>(1);
        if (ok && cmd.has_args(3)) ok = shown == cmd.arg(2);
        if (ok) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format(
            "groups mismatch: have '{}' want '{}' focused={} (want {}) shown='{}' (want '{}') groupCount={}",
            have, cmd.arg(0), app != nullptr ? app->focusedPane : -1,
            cmd.has_args(2) ? cmd.arg(1) : std::string("-"), shown,
            cmd.has_args(3) ? cmd.arg(2) : std::string("-"), app != nullptr ? app->groupCount : -1));
    }
};

// expect_layout <shape> [closed_count]
//
// The tree itself, because the panes on screen cannot tell a column inside a
// row from three columns while this client still draws panes in a row. A shape
// reads the way the document does: row(tabs(t1),column(tabs(t2),tabs(t3))).
struct HandleExpectLayoutCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    static std::string shape(const ecs::model::LayoutNode& node) {
        namespace M = ecs::model;
        const auto joined = [&](const char* name) {
            std::string out = std::string(name) + "(";
            for (std::size_t i = 0; i < node.children.size(); ++i)
                out += (i ? "," : "") + shape(node.children[i]);
            return out + ")";
        };
        switch (node.kind) {
            case M::LayoutNode::Kind::Panel:
                // An empty cell's id carries a mint counter, which isn't
                // the shape a script means to assert.
                return M::is_empty_cell(node.item) ? std::string("empty") : node.item;
            case M::LayoutNode::Kind::Tabs: return joined("tabs");
            case M::LayoutNode::Kind::Split:
                return joined(node.axis == M::LayoutAxis::Row ? "row" : "column");
            case M::LayoutNode::Kind::Group: return joined("group");
            case M::LayoutNode::Kind::Unknown: return "unknown";
        }
        return "?";
    }
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_layout")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_layout requires <shape> [closed_count]");
            return;
        }
        const ecs::AppComponent* app = app_component();
        const ecs::model::LayoutWindow* window =
            app != nullptr ? app->layoutDocument.live_window() : nullptr;
        const std::string have = window != nullptr ? shape(window->root) : "(no window)";
        const std::size_t closed = app != nullptr ? app->layoutDocument.closed.size() : 0;
        bool ok = have == cmd.arg(0);
        if (ok && cmd.has_args(2)) ok = closed == static_cast<std::size_t>(cmd.arg_as<int>(1));
        if (ok) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("layout mismatch: have '{}' want '{}' closed={}", have, cmd.arg(0),
                             closed));
    }
};

struct HandleResetClipboardCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("reset_clipboard_probe")) return;
        hanabi::clipboard::reset_test_probe();
        cmd.consume();
    }
};

struct HandleSetClipboardCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        const bool escaped = cmd.is("set_clipboard_escaped");
        if (cmd.is_consumed() || (!cmd.is("set_clipboard") && !escaped)) return;
        std::string text = cmd.has_args(1) ? joined_args(cmd, 0) : std::string();
        if (escaped) {
            std::string unescaped;
            for (std::size_t i = 0; i < text.size(); ++i) {
                if (text[i] == '\\' && i + 1 < text.size() && text[i + 1] == 'n') {
                    unescaped.push_back('\n');
                    ++i;
                } else {
                    unescaped.push_back(text[i]);
                }
            }
            text = std::move(unescaped);
        }
        hanabi::clipboard::set_text(text);
        cmd.consume();
    }
};

struct HandleExpectClipboardCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        // expect_clipboard_contains <text>: the same read, matched as a
        // substring, for a copy whose full text the script cannot spell
        // (the kept-message notice copies a line break the runner has no
        // escape for).
        const bool contains = cmd.is("expect_clipboard_contains");
        const bool escaped = cmd.is("expect_clipboard_escaped");
        if (cmd.is_consumed() || (!cmd.is("expect_clipboard") && !contains && !escaped)) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_clipboard requires text");
            return;
        }
        std::string expected = joined_args(cmd, 0);
        if (escaped) {
            std::string unescaped;
            for (std::size_t i = 0; i < expected.size(); ++i) {
                if (expected[i] == '\\' && i + 1 < expected.size() && expected[i + 1] == 'n') {
                    unescaped.push_back('\n');
                    ++i;
                } else {
                    unescaped.push_back(expected[i]);
                }
            }
            expected = std::move(unescaped);
        }
        const auto& probe = hanabi::clipboard::test_probe();
        std::string actual;
        bool fresh = probe.generation > 0;
        if (fresh) {
            actual = probe.text;
        } else {
            actual = std::string(hanabi::test_hooks::recorded_clipboard_text());
        }
        if (contains ? actual.find(expected) != std::string::npos
                     : actual == expected) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format(
            "clipboard mismatch: fresh={} expected_len={} expected_hash={:016x} "
            "actual_len={} actual_hash={:016x}",
            fresh, expected.size(), fingerprint(expected), actual.size(),
            fingerprint(actual)));
    }
};

struct HandleExpectOutboxCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_outbox")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_outbox requires session id and prompt");
            return;
        }
        const std::string promptText = joined_args(cmd, 1);
        const auto prompts = api::disk_cache::outbox_list(cmd.arg(0));
        for (const auto& prompt : prompts) {
            if (prompt == promptText) {
                cmd.consume();
                return;
            }
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("outbox missing prompt for '{}'", cmd.arg(0)));
    }
};

struct HandleSeedCacheCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("seed_cache")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("seed_cache requires session id and text");
            return;
        }
        api::Session session;
        session.summary.id = cmd.arg(0);
        api::Message message;
        message.id = "seed-message";
        message.role = api::Role::User;
        message.text = joined_args(cmd, 1);
        session.messages.push_back(std::move(message));
        api::disk_cache::save_transcript(session);
        api::disk_cache::save_draft(cmd.arg(0), "draft survives wipe");
        api::disk_cache::outbox_add(cmd.arg(0), "outbox survives wipe");
        cmd.consume();
    }
};

struct HandleExpectCacheWipedCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_cache_wiped")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_cache_wiped requires session id");
            return;
        }
        const std::string& id = cmd.arg(0);
        const auto outbox = api::disk_cache::outbox_list(id);
        const bool ok = api::disk_cache::total_bytes() == 0 &&
                        !api::disk_cache::load_transcript(id).has_value() &&
                        api::disk_cache::load_draft(id) == "draft survives wipe" &&
                        outbox.size() == 1 && outbox[0] == "outbox survives wipe";
        if (ok) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail("cache wipe removed protected data or left transcript bytes");
    }
};

// The retention fixture: invented downloads and logs with real sizes
// and real ages, inside this script's own home. A script can't set a
// file's modification time from the widget tree, and ages are the
// whole subject, so the seeding is a command. The protected files
// are the point as much as the old ones -- an unsent draft's
// attachment and a transcript, both far older than any rule.
struct RetentionFixture {
    static std::filesystem::path cache() {
        return api::disk_cache::cache_dir();
    }
    static std::filesystem::path place(const char* env,
                                       std::filesystem::path fallback) {
        if (const char* p = std::getenv(env); p && *p) return p;
        const char* home = std::getenv("HOME");
        return home && *home ? std::filesystem::path(home) / fallback
                             : std::filesystem::path{};
    }
    static std::filesystem::path state() {
        return place("HANABI_STATE_DIR", ".local/state/hanabi");
    }
    static std::filesystem::path config() {
        return place("HANABI_MUSE_CONFIG_DIR", ".config/hanabi");
    }
    static void write(const std::filesystem::path& path, std::size_t bytes,
                      int age_days) {
        std::filesystem::create_directories(path.parent_path());
        {
            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            const std::string block(8192, 'x');
            for (std::size_t left = bytes; left > 0;) {
                const std::size_t part = std::min(left, block.size());
                out.write(block.data(), static_cast<std::streamsize>(part));
                left -= part;
            }
        }
        const std::time_t when =
            std::time(nullptr) - static_cast<std::time_t>(age_days) * 86400;
        const timespec times[2] = {{when, 0}, {when, 0}};
        ::utimensat(AT_FDCWD, path.c_str(), times, 0);
    }
    static std::vector<std::filesystem::path> old_artifacts() {
        return {cache() / "artifacts/harvest-report.pdf",
                cache() / "artifacts/crate-chart.png",
                cache() / "people/grower.jpg",
                // The flat cache base is this script's cache dir, so a
                // namespace beside it is another backend's downloads.
                cache() / "0123456789abcdef/artifacts/orchard-tour.mov",
                cache() / "0123456789abcdef/artifacts/pruning-notes.txt"};
    }
    static void seed() {
        write(old_artifacts()[0], 2500000, 74);
        write(old_artifacts()[1], 1150000, 52);
        write(old_artifacts()[2], 180000, 90);
        write(old_artifacts()[3], 18000000, 61);
        write(old_artifacts()[4], 420000, 61);
        write(cache() / "artifacts/fresh-sketch.png", 600000, 2);
        write(cache() / "attachments/unsent-delivery-notes.md", 9000, 900);
        write(state() / "butterfly.log", 1350000, 23);
        write(state() / "hanabi.log.1", 430000, 23);
        write(state() / "hanabi.log", 12000, 0);
        write(config() / "muse-bridge.log", 260000, 23);
        write(config() / "token.json", 300, 900);
    }
};

struct HandleRetentionFixtureCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() ||
            (!cmd.is("seed_old_artifacts_and_logs") &&
             !cmd.is("expect_retention_fixture")))
            return;
        if (cmd.is("seed_old_artifacts_and_logs")) {
            RetentionFixture::seed();
            cmd.consume();
            return;
        }
        namespace fs = std::filesystem;
        const bool cleaned = cmd.has_args(1) && cmd.arg(0) == "cleaned";
        bool ok = true;
        for (const fs::path& path : RetentionFixture::old_artifacts())
            ok = ok && (fs::exists(path) != cleaned);
        const fs::path helper = RetentionFixture::state() / "butterfly.log";
        ok = ok && fs::exists(RetentionFixture::cache() /
                              "artifacts/fresh-sketch.png") &&
             fs::exists(RetentionFixture::cache() /
                        "attachments/unsent-delivery-notes.md") &&
             fs::exists(RetentionFixture::config() / "token.json") &&
             fs::exists(RetentionFixture::state() / "hanabi.log") &&
             // The current helper log keeps its file either way; only
             // its contents go.
             fs::exists(helper) &&
             (cleaned ? fs::file_size(helper) == 0 &&
                            !fs::exists(RetentionFixture::state() /
                                        "hanabi.log.1")
                      : fs::file_size(helper) == 1350000);
        if (ok) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(cleaned ? "the cleanup took the wrong files"
                         : "the dry run changed the disk");
    }
};

struct HandleSeedReplyDraftCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("seed_reply_draft")) return;
        if (!cmd.has_args(3)) {
            cmd.fail("seed_reply_draft requires session id, pane, and text");
            return;
        }
        const int pane = std::stoi(cmd.arg(1));
        const std::string key = ecs::model::persisted_reply_key(pane, cmd.arg(0));
        api::disk_cache::save_draft(key, joined_args(cmd, 2));
        ecs::model::pane_states().forget(ecs::model::pane_key(pane, cmd.arg(0)));
        cmd.consume();
    }
};

struct HandleExpectReplyDraftCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_reply_draft")) return;
        if (!cmd.has_args(3)) {
            cmd.fail("expect_reply_draft requires session id, pane, and text");
            return;
        }
        const int pane = std::stoi(cmd.arg(1));
        const std::string key =
            ecs::model::persisted_reply_key(pane, cmd.arg(0));
        const std::string actual = api::disk_cache::load_draft(key);
        const std::string expected =
            cmd.arg(2) == "<empty>" ? std::string() : joined_args(cmd, 2);
        if (actual == expected) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("persisted reply draft '{}' did not match '{}'",
                             actual, expected));
    }
};

struct HandleExpectNotFocusedCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_not_focused")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_not_focused requires component name");
            return;
        }
        auto* ctx = afterhours::EntityHelper::get_singleton_cmp<
            ui_imm::UIContextType>();
        if (ctx == nullptr) {
            cmd.fail("UIContext not found");
            return;
        }
        const std::string name = cmd.arg(0);
        auto q = afterhours::EntityQuery({.force_merge = true})
                     .whereHasComponent<afterhours::ui::UIComponent>()
                     .whereHasComponent<afterhours::ui::UIComponentDebug>()
                     .whereLambda([&](const afterhours::Entity& e) {
                         return e.get<afterhours::ui::UIComponentDebug>()
                                    .name() == name;
                     })
                     .gen();
        for (auto& ref : q) {
            const auto& cmp = ref.get().get<afterhours::ui::UIComponent>();
            if (ctx->has_focus(cmp.id)) {
                cmd.fail(std::format("'{}' holds focus but should not. "
                                     "Focus set by {}",
                                     name, ctx->focus_origin()));
                return;
            }
            for (int child_id : cmp.children) {
                auto child = afterhours::ui::UICollectionHolder::
                    getEntityForID(child_id);
                if (child.valid() &&
                    child.asE().has<afterhours::ui::InFocusCluster>() &&
                    ctx->has_focus(child_id)) {
                    cmd.fail(std::format("a focus-cluster child of '{}' holds "
                                         "focus but should not. Focus set "
                                         "by {}",
                                         name, ctx->focus_origin()));
                    return;
                }
            }
        }
        cmd.consume();
    }
};

struct HandleSubmitThenFocusCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("submit_then_focus")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("submit_then_focus requires pane and text");
            return;
        }
        ecs::AppComponent* app = app_component();
        if (app == nullptr || !app->splitOpen) {
            cmd.fail("submit_then_focus requires an open split");
            return;
        }
        const api::OutgoingTarget target = app->current_composer_target();
        auto& state = ecs::model::pane_states().touch(
            ecs::model::pane_key(target.pane_index, target.draft_key));
        const std::string text = joined_args(cmd, 1);
        state.replyDraft = text;
        state.slashArmed = true;  // the command stands in for typing it
        ecs::AppComponent::ComposerSubmission submitted;
        submitted.message = ecs::model::snapshot_outgoing(
            state, text, target,
            app->client && app->client->supports_attachments());
        app->composerSubmit = std::move(submitted);
        app->focusedPane = app->clamp_pane(cmd.arg_as<int>(0));
        cmd.consume();
    }
};

struct HandleSubmitThenRetargetCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("submit_then_retarget")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("submit_then_retarget requires session and text");
            return;
        }
        ecs::AppComponent* app = app_component();
        if (app == nullptr || !app->client) {
            cmd.fail("submit_then_retarget needs an app client");
            return;
        }
        const api::OutgoingTarget target = app->current_composer_target();
        auto& state = ecs::model::pane_states().touch(
            ecs::model::pane_key(target.pane_index, target.draft_key));
        const std::string text = joined_args(cmd, 1);
        state.replyDraft = text;
        state.slashArmed = true;  // the command stands in for typing it
        ecs::AppComponent::ComposerSubmission submitted;
        submitted.message = ecs::model::snapshot_outgoing(
            state, text, target, app->client->supports_attachments());
        app->composerSubmit = std::move(submitted);
        auto replacement = app->client->get_session(cmd.arg(0));
        if (!replacement.ok) {
            cmd.fail("submit_then_retarget could not open the replacement session");
            return;
        }
        ecs::Pane& pane = app->panes[static_cast<std::size_t>(target.pane_index)];
        pane.selectedId = cmd.arg(0);
        pane.openSession = std::move(replacement.value);
        pane.note_transcript_reset();
        app->view = ecs::SmartView::Chat;
        cmd.consume();
    }
};

struct HandleKickoffThenFocusCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("kickoff_then_focus")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("kickoff_then_focus requires pane and text");
            return;
        }
        ecs::AppComponent* app = app_component();
        if (app == nullptr || !app->client || !app->splitOpen) {
            cmd.fail("kickoff_then_focus requires an open split");
            return;
        }
        const int owner = app->clamp_pane(app->focusedPane);
        const api::OutgoingTarget target{owner, "", "__kickoff__"};
        auto& state = ecs::model::pane_states().touch(
            ecs::model::pane_key(target.pane_index, target.draft_key));
        const std::string text = joined_args(cmd, 1);
        state.replyDraft = text;
        app->request_kickoff(ecs::model::snapshot_outgoing(
            state, text, target, app->client->supports_attachments()));
        app->focusedPane = app->clamp_pane(cmd.arg_as<int>(0));
        cmd.consume();
    }
};

struct HandleExpectBackendMessageCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() ||
            (!cmd.is("expect_backend_message") &&
             !cmd.is("expect_backend_no_message") &&
             !cmd.is("expect_backend_attachment")))
            return;
        if (!cmd.has_args(2)) {
            cmd.fail("backend assertion requires session and value");
            return;
        }
        ecs::AppComponent* app = app_component();
        if (app == nullptr || !app->client) {
            cmd.fail("backend message assertion needs an app client");
            return;
        }
        const std::string expected = joined_args(cmd, 1);
        const auto session = app->client->get_session(cmd.arg(0));
        bool found = false;
        if (session.ok) {
            if (cmd.is("expect_backend_attachment")) {
                for (const auto& message : session.value.messages)
                    for (const auto& attachment : message.attachments)
                        if (attachment.name == expected) found = true;
            } else {
                for (const auto& message : session.value.messages)
                    if (message.role == api::Role::User &&
                        message.text == expected) {
                        found = true;
                        break;
                    }
            }
        }
        const bool want = !cmd.is("expect_backend_no_message");
        if (found == want) {
            cmd.consume();
            return;
        }
        if (want && cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("session '{}' {} message '{}'",
                             cmd.arg(0), found ? "unexpectedly contains"
                                              : "does not contain",
                             expected));
    }
};

// expect_backend_state <session> <running|ready|...>: the thread's state as
// the BACKEND reports it, so a script can prove a control reached the server
// (the composer's Stop) rather than only repainted.
struct HandleExpectBackendStateCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    static const char* name_of(api::ThreadState s) {
        switch (s) {
            case api::ThreadState::Unknown: return "unknown";
            case api::ThreadState::Attention: return "attention";
            case api::ThreadState::Ready: return "ready";
            case api::ThreadState::Running: return "running";
            case api::ThreadState::Parked: return "parked";
            case api::ThreadState::Archived: return "archived";
            case api::ThreadState::Working: return "working";
        }
        return "unknown";
    }
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_backend_state")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_backend_state requires session and state");
            return;
        }
        ecs::AppComponent* app = app_component();
        if (app == nullptr || !app->client) {
            cmd.fail("backend state assertion needs an app client");
            return;
        }
        const auto session = app->client->get_session(cmd.arg(0));
        const std::string actual =
            session.ok ? name_of(session.value.summary.state) : "(no session)";
        if (actual == cmd.arg(1)) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("session '{}' is {}, not {}", cmd.arg(0), actual,
                             cmd.arg(1)));
    }
};

// expect_no_ui <name>: no widget carrying that debug name was drawn this
// frame. assert_ui can only speak about a widget that exists; this is the
// other half, for a control that must be ABSENT (the other pane's attachment
// strip, say). Waits a few frames the way assert_ui does before failing, so
// a widget that is about to disappear is not read as present.
struct HandleExpectNoUiCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_no_ui")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_no_ui requires <name>");
            return;
        }
        const std::string name = cmd.arg(0);
        auto opt = afterhours::testing::ui_commands::ui_query()
                       .whereHasComponent<afterhours::ui::UIComponent>()
                       .whereHasComponent<afterhours::ui::UIComponentDebug>()
                       .whereLambda([&](const afterhours::Entity& e) {
                           return e.get<afterhours::ui::UIComponentDebug>()
                                          .name_value == name &&
                                  e.get<afterhours::ui::UIComponent>()
                                      .was_rendered_to_screen;
                       })
                       .gen_first();
        if (!opt.has_value()) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("expect_no_ui: '{}' is on screen", name));
    }
};

struct HandleExpectUploadCancelledCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_upload_cancelled")) return;
        const ecs::AppComponent* app = app_component();
        if (app != nullptr && app->transfer && app->transfer->cancel.load()) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail("upload cancellation was not requested");
    }
};

// `resize W H`, taken over from afterhours' builtin.
//
// The builtin destroys and recreates the headless render target inline, from
// inside a System -- which runs mid-pass, with that target's own pass open and
// its draw commands recorded. That is a teardown of live pass attachments and
// sokol aborts on it. This consumes the command first and splits it: the
// resolution moves now, the render target moves at the next frame boundary.
// src/util/gfx_resize.h has the full account.
//
// Consuming it is what keeps the builtin out: HandleResizeCommand returns
// early on cmd.is_consumed(). Registration therefore has to come BEFORE
// register_builtin_handlers -- SystemManager::run walks update_systems_ in
// registration order -- and `expect_resizes_applied` is the planted control
// that proves this handler, not the builtin, did the work.
struct HandleResizeDeferredCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    // SystemManager::tick merges newly created entities AFTER each system
    // runs (core/system.h, `EntityHelper::merge_entity_arrays()` at the foot
    // of the per-system block), so the FIRST system in the list never sees an
    // entity created since the previous system -- and the runner creates the
    // PendingE2ECommand between frames, in runner.tick(). Registering ahead of
    // the builtins is therefore not enough on its own: without this the
    // handler runs, iterates an entity list that does not hold the command
    // yet, and the builtin picks the command up one system later. Merging here
    // is what makes "registered first" mean "sees it first": tick() reads
    // entities.size() after once() returns.
    void once(float) override { afterhours::EntityHelper::merge_entity_arrays(); }
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("resize")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("resize requires width height arguments");
            return;
        }
        const int w = cmd.arg_as<int>(0);
        const int h = cmd.arg_as<int>(1);
        if (w <= 0 || h <= 0) {
            cmd.fail("resize: invalid dimensions");
            return;
        }
        hanabi::gfx::request_resize(w, h);
        cmd.consume();
    }
};

// `expect_resizes_applied N` -- the planted control for the deferral. It reads
// the count of resizes applied AT A FRAME BOUNDARY, so it fails both ways: if
// the deferral regresses and the builtin resizes inline the count stays 0, and
// if a script's resize silently stopped happening the count stays 0 too.
// ---------------------------------------------------------------------------
// The NATIVE input segment of a script (resize_drive.h's bridge).
//
//   native_mode on|off      -- leave (or re-enter) the harness's injected
//                              input: while off, afterhours reads the
//                              backend's own mouse and keys, i.e. what real
//                              NSEvents produced through sokol and the
//                              letterbox. `click`/`type`/`key` do nothing in
//                              this mode; the native_* commands below do.
//   native_move x y         -- post a mouse-moved at content point (x, y)
//   native_click x y        -- mouse-moved + left down now, left up two frames
//                              later (so press-activated and release-activated
//                              widgets both see their edge on a frame)
//   native_right_click x y
//   native_tap x y / native_tap_ui <name> / native_tap_text "<text>"
//                        -- move + down + up in ONE batch, so both edges
//                           arrive before any frame can sample the button:
//                           a trackpad tap, or a click inside one slow
//                           frame. The ordinary native_click holds the
//                           button across frames and cannot reproduce it.
//   native_drag_resize dw dh [steps]
//                           -- drag the bottom-right corner through AppKit's
//                              tracking loop; the window ends (dw, dh) larger
//   native_cg_press x y / native_cg_press_ui <name>, native_cg_drag_to x y
//   [steps], native_cg_release, native_cg_restore_cursor
//                           -- the pointer itself, through CGEvent, over
//                              real milliseconds; the only way a tab drag
//                              takes a hand's route into the app
//   native_file_drag x y <path...>
//                           -- files dragged in from another process's
//                              window, so AppKit builds the dragging info
//                              and resolves the destination itself
//   native_key <keycode> [chars] [shift|ctrl|alt|cmd ...]
//   expect_content_size w h -- the window's CONTENT size as AppKit reports it
//   note_content_size label / expect_content_size_changed label [points]
//                           -- a size the script can't name in advance (a zoom
//                              lands wherever the screen says), held and then
//                              required to have moved
//   windowed_smoke_begin / windowed_smoke_expect seconds presented backdrop
//                           -- presented Metal drawables and backdrop installs
//                              over a real stretch of the windowed loop, the
//                              two numbers a headless run can't produce at all
//
// Coordinates are content-space logical points, origin top-left of the
// contentView -- the same space assert_ui reports. Nothing here corrects
// anything: a script picks a point from a painted rect and the click has to
// land where the paint says.
// Whether a script has handed input over to the native path. Read by the
// native commands (which refuse without a window) and by the injected ones
// (which refuse while it is on, rather than quietly doing nothing).
// The visible-text registry in NATIVE mode. afterhours both clears and FILLS
// that registry only under test_mode (rendering.h:743/2480 register a label
// inside `if (test_mode)`; utilities.h:375 clears there too), and native
// mode turns test_mode off so the backend's real pointer is read. So in
// native mode nothing was ever registered: the thousands-long visible list
// the first run showed was the LAST test-mode frame's, frozen (and a plain
// clear left every text assertion staring at an empty registry). This pass
// is the registration afterhours would have done, scoped to native mode and
// to RENDER data only -- no synthetic input is enabled, nothing about the
// pointer or keys changes: after the frame's layout, clear the registry and
// register each painted label's visible rect (its screen rect intersected
// with its clip, the same rule rendering.h applies) against the viewport.
// Validated by the paired control (absent text advances; drawn text still
// fails expect_no_text) and by the native pointer/key scripts, whose text
// assertions read this registry.
struct NativeModeTextRegistrySystem
    : afterhours::System<afterhours::ui::UIContext<InputAction>> {
    void for_each_with(afterhours::Entity&, afterhours::ui::UIContext<InputAction>& ctx,
                       float) override;
};

inline bool& native_mode_on() {
    static bool on = false;
    return on;
}
inline void NativeModeTextRegistrySystem::for_each_with(
    afterhours::Entity&, afterhours::ui::UIContext<InputAction>& ctx, float) {
    if (!native_mode_on()) return;
    auto& reg = afterhours::testing::VisibleTextRegistry::instance();
    reg.clear();
    for (const auto& e :
         afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
        if (!e || !e->has<afterhours::ui::UIComponent>() ||
            !e->has<afterhours::ui::HasLabel>())
            continue;
        const auto& cmp = e->get<afterhours::ui::UIComponent>();
        // `was_rendered_to_screen` is set by the render pass, which runs AFTER
        // this update system: the registry describes the PREVIOUS frame's
        // paint, one frame behind -- the text assertions retry across frames,
        // and the paired control proves both directions still decide.
        if (!cmp.was_rendered_to_screen) continue;
        const std::string& label = e->get<afterhours::ui::HasLabel>().label;
        if (label.empty()) continue;
        RectangleType vis = afterhours::testing::ui_commands::get_screen_rect(*e);
        const auto [hasClip, clip] = afterhours::ui::detail::compute_intersected_clip_rect(*e);
        if (hasClip) vis = afterhours::ui::detail::intersect_rects(vis, clip);
        reg.register_text_if_visible(label, vis.x, vis.y, vis.width, vis.height,
                                     ctx.screen_width, ctx.screen_height);
    }
}

// expect_open <id>: the focused pane's SELECTED session is <id>, its loaded
// session is <id>, and the view is Chat -- the single-pane counterpart of
// expect_panes, so a script can prove what a click OPENED rather than what
// is highlighted. `expect_open -` asserts nothing is open (Home).
struct HandleExpectOpenCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_open")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_open requires <session id> or -");
            return;
        }
        const ecs::AppComponent* app = app_component();
        const std::string& want = cmd.arg(0);
        bool ok = false;
        std::string actual = "(no app)";
        if (app != nullptr) {
            const ecs::Pane& pane = app->panes[static_cast<std::size_t>(
                app->clamp_pane(app->focusedPane))];
            const bool open = pane.openSession &&
                              pane.openSession->summary.id == pane.selectedId &&
                              app->view == ecs::SmartView::Chat;
            actual = open ? pane.selectedId : std::string("-");
            ok = want == "-" ? (!open || pane.selectedId.empty())
                             : (open && pane.selectedId == want);
        }
        if (ok) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("expect_open: the focused pane has '{}' open, not '{}'",
                             actual, want));
    }
};

struct HandleNativeModeCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("native_mode")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("native_mode requires on|off");
            return;
        }
        const bool on = cmd.arg(0) == "on";
        // A test-only hook that posts input into a REAL window must not be
        // able to drive the app against anyone's real backend: it would send
        // messages to live threads. The gate is the app's own backend label,
        // checked here rather than left to the runner's environment.
        if (on) {
            const ecs::AppComponent* app = app_component();
            const std::string backend = app ? app->backend_label : std::string("none");
            if (backend != "mock") {
                cmd.fail(std::format(
                    "native_mode refuses a '{}' backend: these hooks post real "
                    "input into a real window, and the only destination that "
                    "cannot reach anyone's real threads is the offline mock "
                    "(HANABI_BACKEND=mock).",
                    backend));
                return;
            }
        }
        if (on && !hanabi_native_has_window()) {
            cmd.fail(
                "native_mode on needs a real window: this run is headless. "
                "A native script must be run with HANABI_E2E_WINDOWED=1 "
                "(scripts carry it in their `# env:` line).");
            return;
        }
        // Frontmost, because that is the state a person's input arrives in:
        // menu key equivalents (Cmd+W, Cmd+digit) are dispatched by
        // NSApplication to the main menu and a background app's menu never
        // answers.
        if (on) {
            hanabi_native_activate();
            // Drop anything the injected path was still holding, so a key
            // "held" by a previous command cannot colour what the native
            // events produce.
            afterhours::testing::test_input::clear_queue();
            afterhours::testing::input_injector::detail::mouse = {};
        }
        native_mode_on() = on;
        hanabi::native_snooze_prompt::set_dispatch_hold_for_test(false);
        // Leaving test mode also drops the injector's mouse override, so the
        // backend position -- the letterboxed one -- is what gets read.
        afterhours::testing::platform_input::set_test_mode(!on);
        afterhours::testing::input_injector::detail::mouse.active = false;
        cmd.consume();
    }
};

struct HandleNativeMouseCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        const bool click = cmd.is("native_click") || cmd.is("native_tap");
        const bool tap = cmd.is("native_tap");
        const bool rclick = cmd.is("native_right_click");
        const bool move = cmd.is("native_move");
        if (!click && !rclick && !move) return;
        if (!cmd.has_args(2)) {
            cmd.fail("native mouse commands require x y");
            return;
        }
        if (!hanabi_native_has_window() || !native_mode_on()) {
            cmd.fail("a native input command needs `native_mode on` in a "
                     "windowed run (HANABI_E2E_WINDOWED=1)");
            return;
        }
        const float x = std::strtof(cmd.arg(0).c_str(), nullptr);
        const float y = std::strtof(cmd.arg(1).c_str(), nullptr);
        if (cmd.frames_alive == 0) {
            hanabi_native_mouse_move(x, y);
            if (move) {
                cmd.consume();
                return;
            }
            hanabi_native_mouse_down(x, y, rclick ? 1 : 0);
            if (tap) {
                hanabi_native_mouse_up(x, y, 0);
                cmd.consume();
                return;
            }
            cmd.retry();
            return;
        }
        if (cmd.frames_alive < 2) {
            cmd.retry();
            return;
        }
        hanabi_native_mouse_up(x, y, rclick ? 1 : 0);
        cmd.consume();
    }
};

// native_click_ui <name> / native_click_text "<text>": the SAME native click,
// aimed at the centre of a widget's PAINTED rect (the rect afterhours laid it
// out at last frame -- assert_ui's numbers). The lookup only picks the point;
// the event still enters through NSApp and is mapped by the backend, so a
// wrong mapping still lands the click somewhere else and the assertion that
// follows (what opened, what was sent) says so.
struct HandleNativeClickTargetCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    std::optional<std::pair<float, float>> target_;
    bool quick_ = false;
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        // native_right_click_ui/_text: the same native press/release, secondary
        // button -- the path a context menu opens on.
        // The right-click's release is posted two frames after the press --
        // the realistic gesture: the button is still down when the queued
        // NSMenu appears (the app pops it on the next run-loop turn), so the
        // release lands INSIDE AppKit's tracking. Opened with the press
        // (popUpContextMenu:withEvent:), a stationary release keeps the menu
        // up; the scripts assert that. `native_right_click_ui_quick` releases
        // on the next frame instead -- before the menu tracks -- and must
        // open and hold the menu too.
        const bool rightByName = cmd.is("native_right_click_ui") || cmd.is("native_right_click_ui_quick");
        const bool rightByText = cmd.is("native_right_click_text");
        const bool rightByLink = cmd.is("native_right_click_link");
        const bool tap = cmd.is("native_tap_ui") || cmd.is("native_tap_text");
        const bool byName = cmd.is("native_click_ui") || cmd.is("native_tap_ui") || rightByName;
        const bool byText = cmd.is("native_click_text") || cmd.is("native_tap_text") || rightByText;
        if (!byName && !byText && !rightByLink) return;
        const int right = (rightByName || rightByText || rightByLink) ? 1 : 0;
        if (!cmd.has_args(1)) {
            cmd.fail("native_click_ui/native_right_click_ui/native_click_text require a target");
            return;
        }
        if (!hanabi_native_has_window() || !native_mode_on()) {
            cmd.fail("a native input command needs `native_mode on` in a "
                     "windowed run (HANABI_E2E_WINDOWED=1)");
            return;
        }
        if (cmd.frames_alive == 0) {
            // The runner splits an unlisted command's line on whitespace, so a
            // quoted title arrives as several args: join them and drop the
            // quotes (click_text gets this from the runner itself).
            std::string target = byName ? cmd.arg(0) : joined_args(cmd, 0);
            if (target.size() >= 2 && target.front() == '"' && target.back() == '"')
                target = target.substr(1, target.size() - 2);
            std::optional<afterhours::testing::Position> pos;
            if (rightByLink) {
                const auto& painted = links::painted_rects();
                if (const auto it = painted.find(target); it != painted.end())
                    pos = afterhours::testing::Position{it->second.x + it->second.width * 0.5f,
                                                        it->second.y + it->second.height * 0.5f};
            } else {
                pos = byName ? afterhours::testing::ui_commands::find_component_center<InputAction>(target)
                             : afterhours::testing::ui_commands::find_component_with_text<InputAction>(target);
            }
            if (!pos.has_value()) {
                cmd.fail(std::format("native click target not on screen: {}", target));
                return;
            }
            target_ = std::make_pair(static_cast<float>(pos->x), static_cast<float>(pos->y));
            hanabi_native_mouse_move(target_->first, target_->second);
            hanabi_native_mouse_down(target_->first, target_->second, right);
            if (tap) {
                hanabi_native_mouse_up(target_->first, target_->second, right);
                target_.reset();
                cmd.consume();
                return;
            }
            if (right && cmd.is("native_right_click_ui_quick")) {
                // The FAST click: release on the very next frame, so the row's
                // release-activated hit test (`is_right_click` needs one frame
                // with the button down and the next with it up) sees a real
                // press edge, yet the release still lands before the NSMenu --
                // popped on the run-loop turn after the request -- is
                // tracking. A same-TURN down+up shows the UI no down-frame at
                // all and opens nothing (measured), which is not a click a
                // person can make; this is the fastest one that is.
                quick_ = true;
            }
            cmd.retry();
            return;
        }
        if (quick_ && cmd.frames_alive == 1) {
            if (target_) hanabi_native_mouse_up(target_->first, target_->second, right);
            target_.reset();
            quick_ = false;
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < 2) {
            cmd.retry();
            return;
        }
        if (target_) hanabi_native_mouse_up(target_->first, target_->second, right);
        target_.reset();
        cmd.consume();
    }
};

struct HandleNativeDragResizeCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("native_drag_resize")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("native_drag_resize requires dw dh [steps]");
            return;
        }
        if (!hanabi_native_has_window() || !native_mode_on()) {
            cmd.fail("a native input command needs `native_mode on` in a "
                     "windowed run (HANABI_E2E_WINDOWED=1)");
            return;
        }
        const int dw = std::atoi(cmd.arg(0).c_str());
        const int dh = std::atoi(cmd.arg(1).c_str());
        const int steps = cmd.has_args(3) ? std::max(1, std::atoi(cmd.arg(2).c_str())) : 12;
        hanabi_native_drag_resize(dw, dh, steps);
        cmd.consume();
    }
};


// Real drags, over wall time. A person doesn't move the pointer in one frame
// and neither does a script here: the press, every step of the drag and the
// release are separated by real milliseconds, because the defects worth
// catching live in that spacing -- a drag manager that hasn't caught up, a
// frame loop that skips the intermediate positions, a candidate the first
// system to see the press already spent. Commands hold themselves open with
// start_running, so the app keeps rendering between events exactly as it
// would under a hand.
//
//   native_cg_press x y / native_cg_press_ui <name>
//   native_cg_drag_to x y [steps]
//   native_cg_release
//   native_cg_restore_cursor
//   native_file_drag x y <path...>
//
// Tab drags assert their preview between drag_to and release, which is why
// those are separate commands. The file drag is one command because its
// source is another process with its own timing, and a script shouldn't be
// able to forget to wait for it.
struct NativeCgCursor {
    bool down = false;
    float x = 0.0f, y = 0.0f;
};
inline NativeCgCursor& native_cg_cursor() {
    static NativeCgCursor cursor;
    return cursor;
}

struct HandleNativeDragCommands
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    using Clock = std::chrono::steady_clock;
    Clock::time_point stageAt_{};
    int stage_ = 0;
    int step_ = 0;
    float fromX_ = 0.0f, fromY_ = 0.0f, toX_ = 0.0f, toY_ = 0.0f;

    double stage_ms() const {
        return std::chrono::duration<double, std::milli>(Clock::now() - stageAt_).count();
    }
    void next_stage(int stage) {
        stage_ = stage;
        step_ = 0;
        stageAt_ = Clock::now();
    }
    // One interpolated step every 35ms. Returns true once the last step has
    // had 90ms to land, so the caller never releases into a stale frame.
    bool drag_steps(int steps) {
        while (step_ < steps && stage_ms() >= step_ * 35.0) {
            ++step_;
            const float f = static_cast<float>(step_) / static_cast<float>(steps);
            NativeCgCursor& c = native_cg_cursor();
            c.x = fromX_ + (toX_ - fromX_) * f;
            c.y = fromY_ + (toY_ - fromY_) * f;
            hanabi_native_cg_mouse(2, c.x, c.y);
        }
        return step_ >= steps && stage_ms() >= steps * 35.0 + 90.0;
    }

    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        const bool press = cmd.is("native_cg_press") || cmd.is("native_cg_press_ui") ||
                           cmd.is("native_cg_press_and_drag_to");
        const bool drag = cmd.is("native_cg_drag_to");
        const bool release = cmd.is("native_cg_release");
        const bool restore = cmd.is("native_cg_restore_cursor");
        const bool file = cmd.is("native_file_drag");
        if (cmd.is("native_raise_window")) {
            if (!hanabi_native_has_window() || !native_mode_on()) {
                cmd.fail("native_raise_window needs `native_mode on` in a windowed run");
                return;
            }
            hanabi_native_raise_window();
            cmd.consume();
            return;
        }
        if (!press && !drag && !release && !restore && !file) return;
        if (!hanabi_native_has_window() || !native_mode_on()) {
            cmd.fail("a real drag needs `native_mode on` in a windowed run "
                     "(HANABI_E2E_WINDOWED=1): the injected pointer never "
                     "reaches the window server");
            return;
        }
        if (!hanabi_native_cg_can_post()) {
            cmd.fail("this process can't post CGEvents (no Accessibility "
                     "grant), so a real drag would move nothing; run the "
                     "windowed smoke on a machine that grants it");
            return;
        }
        if (restore) {
            hanabi_native_cg_restore_cursor();
            cmd.consume();
            return;
        }
        NativeCgCursor& cursor = native_cg_cursor();
        if (cmd.frames_alive == 0) {
            cmd.start_running(20.0f);
            next_stage(0);
            if (press) {
                if (cursor.down) {
                    cmd.fail("native_cg_press while the button is already down");
                    return;
                }
                if (cmd.is("native_cg_press_ui")) {
                    if (!cmd.has_args(1)) {
                        cmd.fail("native_cg_press_ui requires a widget name");
                        return;
                    }
                    const auto pos =
                        afterhours::testing::ui_commands::find_component_center<InputAction>(
                            cmd.arg(0));
                    if (!pos.has_value()) {
                        cmd.fail(std::format("native_cg_press_ui: {} isn't on screen",
                                             cmd.arg(0)));
                        return;
                    }
                    toX_ = static_cast<float>(pos->x);
                    toY_ = static_cast<float>(pos->y);
                } else {
                    if (!cmd.has_args(2)) {
                        cmd.fail("native_cg_press requires x y");
                        return;
                    }
                    toX_ = std::strtof(cmd.arg(0).c_str(), nullptr);
                    toY_ = std::strtof(cmd.arg(1).c_str(), nullptr);
                }
                cursor.x = toX_;
                cursor.y = toY_;
                std::printf("[native-drag] press at %.0f,%.0f\n", toX_, toY_);
                std::fflush(stdout);
                hanabi_native_cg_mouse(0, toX_, toY_);
                if (cmd.is("native_cg_press_and_drag_to")) {
                    // The press and the first moves in one batch, while this
                    // frame is still running. AppKit dispatches them in
                    // order afterwards, and by the next frame the live
                    // pointer is already at the far end -- a slow frame,
                    // spelled deterministically instead of waited for.
                    if (!cmd.has_args(4)) {
                        cmd.fail("native_cg_press_and_drag_to requires x y x2 y2");
                        return;
                    }
                    const float x2 = std::strtof(cmd.arg(2).c_str(), nullptr);
                    const float y2 = std::strtof(cmd.arg(3).c_str(), nullptr);
                    hanabi_native_cg_mouse(1, toX_, toY_);
                    cursor.down = true;
                    for (int i = 1; i <= 8; ++i) {
                        const float f = static_cast<float>(i) / 8.0f;
                        cursor.x = toX_ + (x2 - toX_) * f;
                        cursor.y = toY_ + (y2 - toY_) * f;
                        hanabi_native_cg_mouse(2, cursor.x, cursor.y);
                    }
                    next_stage(1);
                }
            } else if (drag) {
                if (!cursor.down || !cmd.has_args(2)) {
                    cmd.fail("native_cg_drag_to requires x y [steps], after a press");
                    return;
                }
                fromX_ = cursor.x;
                fromY_ = cursor.y;
                toX_ = std::strtof(cmd.arg(0).c_str(), nullptr);
                toY_ = std::strtof(cmd.arg(1).c_str(), nullptr);
            } else if (release) {
                if (!cursor.down) {
                    cmd.fail("native_cg_release with no button down");
                    return;
                }
                hanabi_native_cg_mouse(3, cursor.x, cursor.y);
                cursor.down = false;
                std::printf("[native-drag] release at %.0f,%.0f\n", cursor.x, cursor.y);
                std::fflush(stdout);
            } else if (file) {
                if (cursor.down || !cmd.has_args(3)) {
                    cmd.fail("native_file_drag requires x y <path...>, button up");
                    return;
                }
                toX_ = std::strtof(cmd.arg(0).c_str(), nullptr);
                toY_ = std::strtof(cmd.arg(1).c_str(), nullptr);
                std::string paths;
                for (std::size_t i = 2; i < cmd.args.size(); ++i) {
                    std::error_code ec;
                    const std::filesystem::path path =
                        std::filesystem::absolute(cmd.args[i], ec);
                    if (!std::filesystem::is_regular_file(path)) {
                        cmd.fail(std::format("native_file_drag: no file at {}", path.string()));
                        return;
                    }
                    paths += (paths.empty() ? "" : "\n") + path.string();
                }
                hanabi_native_drop_destination_report(toX_, toY_);
                // The source window overlaps the sidebar, the way a file
                // manager window overlaps whatever it's dragged onto. Its
                // centre is where the press lands.
                fromX_ = 90.0f;
                fromY_ = 320.0f;
                if (!hanabi_native_file_source_start(paths.c_str(), fromX_, fromY_)) {
                    cmd.fail("native_file_drag: couldn't start the drag source process");
                    return;
                }
            }
        }
        cmd.report_progress(std::format("{} stage {} step {}", cmd.name, stage_, step_));
        if (press) {
            if (stage_ == 0 && stage_ms() >= 90.0) {
                hanabi_native_cg_mouse(1, toX_, toY_);
                cursor.down = true;
                next_stage(1);
            } else if (stage_ == 1 && stage_ms() >= 120.0) {
                cmd.consume();
            }
            return;
        }
        if (drag) {
            const int steps = cmd.has_args(3) ? std::max(1, std::atoi(cmd.arg(2).c_str())) : 18;
            if (drag_steps(steps)) cmd.consume();
            return;
        }
        if (release) {
            if (stage_ms() >= 150.0) cmd.consume();
            return;
        }
        // The file drag: source up, press it, drag across, hover where the
        // drop would land, let go, then read what AppKit told the source.
        if (stage_ == 0) {
            if (hanabi_native_file_source_ready()) {
                cursor.x = fromX_;
                cursor.y = fromY_;
                hanabi_native_cg_mouse(0, fromX_, fromY_);
                next_stage(1);
            } else if (stage_ms() > 6000.0) {
                hanabi_native_file_source_stop();
                cmd.fail("native_file_drag: the drag source never came up");
            }
        } else if (stage_ == 1 && stage_ms() >= 120.0) {
            hanabi_native_cg_mouse(1, fromX_, fromY_);
            cursor.down = true;
            next_stage(2);
        } else if (stage_ == 2) {
            if (stage_ms() >= 120.0) next_stage(3);
        } else if (stage_ == 3) {
            if (drag_steps(24)) next_stage(4);
        } else if (stage_ == 4 && stage_ms() >= 350.0) {
            hanabi_native_cg_mouse(3, toX_, toY_);
            cursor.down = false;
            next_stage(5);
        } else if (stage_ == 5) {
            char result[512] = {};
            if (hanabi_native_file_source_finished(result, sizeof(result))) {
                std::printf("[native-drag] file drag to %.0f,%.0f: %s", toX_, toY_, result);
                std::fflush(stdout);
                hanabi_native_file_source_stop();
                // The other process stays in front, as it does for a person.
                // Reactivating here would hide the first press that follows,
                // which is exactly the press an inactive canvas used to eat.
                if (std::string(result).find("operation=1 ") != 0) {
                    cmd.fail(std::format(
                        "native_file_drag: AppKit ended the session with '{}' -- "
                        "the destination never took the drop (operation=1 is copy)",
                        result));
                    return;
                }
                cmd.consume();
            } else if (stage_ms() > 6000.0) {
                hanabi_native_file_source_stop();
                cmd.fail("native_file_drag: the source session never ended");
            }
        }
    }
};

inline std::vector<unsigned short>& native_walk_queue() {
    static std::vector<unsigned short> q;
    return q;
}
inline bool native_walk_draining() { return !native_walk_queue().empty(); }

struct HandleNativeKeyCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("native_key")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("native_key requires <keycode> [chars] [shift|ctrl|alt|cmd...]");
            return;
        }
        if (native_walk_draining()) {
            cmd.frames_alive = 0;  // the budget starts when the walk has landed
            cmd.retry();
            return;
        }
        if (!hanabi_native_has_window() || !native_mode_on()) {
            cmd.fail("a native input command needs `native_mode on` in a "
                     "windowed run (HANABI_E2E_WINDOWED=1)");
            return;
        }
        const unsigned short code =
            static_cast<unsigned short>(std::atoi(cmd.arg(0).c_str()));
        std::string chars;
        unsigned mods = 0;
        bool flagsOnly = false;
        for (std::size_t i = 1; cmd.has_args(i + 1); ++i) {
            const std::string& a = cmd.arg(i);
            if (a == "shift") mods |= 1u;
            else if (a == "ctrl") mods |= 2u;
            else if (a == "alt") mods |= 4u;
            else if (a == "cmd") mods |= 8u;
            else if (a == "flags-only") flagsOnly = true;
            else if (a == "minus") chars = "-";
            else chars = a == "-" ? std::string() : a;
        }
        // `flags-only` posts the press right away with its flags on
        // the key event and nothing held, the way automation does.
        if (flagsOnly) {
            hanabi_native_key_flags_only(code, chars.c_str(), mods);
            cmd.consume();
            return;
        }
        // Three frames, because a modifier is STATE: the app polls "is Cmd
        // down" during a frame (keys.h cmd_down), so pressing and releasing
        // in one batch -- every event consumed before the next frame runs --
        // leaves every poll reading false. Hold, let a frame see it, press
        // the key, then release on a later frame. (The menu path answers
        // synchronously inside performKeyEquivalent, which is why chords
        // worked even when the poll could not see them.)
        if (cmd.frames_alive == 0) {
            if (mods != 0) hanabi_native_mods_down(mods);
            cmd.retry();
            return;
        }
        if (cmd.frames_alive == 1) {
            hanabi_native_key(code, chars.c_str(), mods);
            cmd.retry();
            return;
        }
        if (cmd.frames_alive < 3) {
            cmd.retry();
            return;
        }
        if (mods != 0) hanabi_native_mods_up(mods);
        cmd.consume();
    }
};

// Was this UI entity BUILT by the most recent UI build? The library clears
// `was_rendered_to_screen` every frame but never clears an element's rect,
// and an element whose imm call stopped survives with its old rect and label
// for `ui_retire_grace_frames` (90) frames before it is retired -- so "has a
// rect" is stale for a second and a half. The build ledger is the truth:
// `existing_ui_elements` records each element's `last_built_frame`, stamped
// with `ui_build_frame`, which advances once per frame in the UI post-layout
// pass. Whether an E2E handler runs before or after this frame's build, the
// element's most recent stamp is `ui_build_frame` (built this frame, handler
// after the build) or `ui_build_frame - 1` (handler before the build); a
// withdrawn element's stamp is older than both by the frame after. A row
// scrolled below the viewport was built (its imm call ran) and passes.
inline bool built_last_frame(afterhours::EntityID id) {
    using namespace afterhours::ui::imm;
    const size_t floor = ui_build_frame == 0 ? 0 : ui_build_frame - 1;
    for (const auto& [hash, rec] : existing_ui_elements)
        if (rec.id == id) return rec.last_built_frame >= floor;
    return false;
}

// double_click_word "<line substring>" <word> [nth=1]: a double-click ON A WORD
// of a transcript line, placed by the same layout the selection code uses
// (text_select::detail::layout_of over the active face at the line's own
// size), so a script names the word it means -- "ledger" -- instead of the
// pixel a given face put it at. The line is the one painted label whose text
// contains <line substring>; the <nth> occurrence of <word> in it is the
// target and the click lands on that word's centre. Two clicks three frames
// apart, exactly as `double_click` does.
struct HandleDoubleClickWordCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    int phase = 0;
    float sx = 0, sy = 0;
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("double_click_word")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("double_click_word requires \"<line substring>\" <word> [nth]");
            return;
        }
        if (phase == 0) {
            // The runner hands a custom command its tokens as typed and split
            // on spaces, quotes included: the WORD is the last token, an
            // all-digit final token before it is <nth>, and everything
            // earlier re-joined with spaces and stripped of its quote pair is
            // the line text.
            // The line text is the QUOTED run: from the first token that opens
            // a quote to the token that closes it (a word can be all digits,
            // so the quotes, not a digit test, decide where the text ends).
            // Then the word; then an optional all-digit <nth>.
            const std::string needle = cmd.arg(0);
            const size_t after = 1;
            if (after >= cmd.args.size()) {
                cmd.fail("double_click_word requires \"<line substring>\" <word> [nth]");
                return;
            }
            const std::string word = cmd.arg(after);
            int nth = 1;
            if (after + 1 < cmd.args.size()) {
                const std::string& t = cmd.arg(after + 1);
                if (t.empty() || !std::all_of(t.begin(), t.end(), ::isdigit)) {
                    cmd.fail(std::format("double_click_word: <nth> must be digits, got '{}'", t));
                    return;
                }
                nth = std::atoi(t.c_str());
            }
            if (needle.empty() || word.empty()) {
                cmd.fail("double_click_word requires \"<line substring>\" <word> [nth]");
                return;
            }
            const afterhours::Entity* line = nullptr;
            for (const auto& e :
                 afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
                if (!e || !e->has<afterhours::ui::UIComponent>() ||
                    !e->has<afterhours::ui::HasLabel>())
                    continue;
                if (!e->get<afterhours::ui::UIComponent>().was_rendered_to_screen) continue;
                if (e->get<afterhours::ui::HasLabel>().label.find(needle) == std::string::npos)
                    continue;
                line = e.get();
                break;
            }
            if (line == nullptr) {
                if (cmd.frames_alive < kGiveUpFrame) {
                    cmd.retry();
                    return;
                }
                cmd.fail(std::format("double_click_word: no painted line containing \"{}\"", needle));
                return;
            }
            const std::string& text = line->get<afterhours::ui::HasLabel>().label;
            size_t at = std::string::npos, from = 0;
            for (int k = 0; k < nth; ++k) {
                at = text.find(word, from);
                if (at == std::string::npos) break;
                from = at + 1;
            }
            if (at == std::string::npos) {
                cmd.fail(std::format("double_click_word: \"{}\" has no #{} \"{}\"", text, nth, word));
                return;
            }
            const auto& cmp = line->get<afterhours::ui::UIComponent>();
            const RectangleType r = cmp.rect();
            const float fontPx = cmp.font_size.value;
            // The line's own face, not the active one: a message side can
            // wear another family or weight, and measuring its words in
            // chrome lands the click a word away near a line's end.
            auto* fm0 = afterhours::EntityHelper::get_singleton_cmp<afterhours::ui::FontManager>();
            const std::string face = fm0 == nullptr ? cmp.resolved_font_name()
                : fm0->resolve_weighted(cmp.resolved_font_name(), cmp.font_weight);
            const auto lay = hanabi::text_select::detail::layout_of(
                r, text, fontPx, {}, {}, 0.0f, face);
            if (!lay.ok) {
                cmd.fail("double_click_word: the line has no layout this frame");
                return;
            }
            // Which wrapped row holds the word, and where along it.
            size_t consumed = 0;
            int row = 0;
            size_t col = at;
            for (size_t li = 0; li < lay.lines.size(); ++li) {
                const size_t n = lay.lines[li].size();
                if (at < consumed + n) {
                    row = static_cast<int>(li);
                    col = at - consumed;
                    break;
                }
                consumed += n;
                // wrap_text_to_width drops the break's whitespace; skip it
                while (consumed < text.size() && std::isspace(static_cast<unsigned char>(text[consumed]))) ++consumed;
            }
            auto* fm = afterhours::EntityHelper::get_singleton_cmp<afterhours::ui::FontManager>();
            const afterhours::Font font = fm->get_font(face);
            const std::string& ln = lay.lines[static_cast<size_t>(row)];
            const float xa = lay.x0 + afterhours::measure_text(font, ln.substr(0, col).c_str(), fontPx, 1.0f).x;
            const float xb = lay.x0 + afterhours::measure_text(font, ln.substr(0, col + word.size()).c_str(), fontPx, 1.0f).x;
            sx = (xa + xb) * 0.5f;
            sy = lay.y0 + lay.lineH * (static_cast<float>(row) + 0.5f);
            std::printf("[double_click_word] \"%s\" in \"%s\" -> row %d col %zu at (%.1f,%.1f)\n",
                        word.c_str(), needle.c_str(), row, col, sx, sy);
            afterhours::testing::test_input::simulate_click(sx, sy);
            phase = 1;
            cmd.retry();
            return;
        }
        if (phase < 3) {
            ++phase;
            cmd.retry();
            return;
        }
        afterhours::testing::test_input::simulate_click(sx, sy);
        phase = 0;
        cmd.consume();
    }
};

// expect_text_left_of "<a>" "<b>": two painted labels on one line, in
// that visual order. expect_ui_rel addresses widgets by debug name, and
// a name here is a kind rather than an identity, so it can't say which
// of a card's text runs came first -- the whole question where a line's
// order is the feature. Each substring has to name exactly one label
// the most recent build produced, and the two have to be different
// labels: one label holding both words is what the old renderer did,
// and it shouldn't be able to pass an ordering test by containing them.
struct HandleExpectTextLeftOfCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_text_left_of")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_text_left_of requires \"<a>\" \"<b>\"");
            return;
        }
        if (afterhours::testing::render_checkpoint_pending(cmd)) return;
        const auto find = [](const std::string& needle) {
            std::vector<std::pair<afterhours::EntityID, RectangleType>> hits;
            for (const auto& e :
                 afterhours::ui::UICollectionHolder::get()
                     .collection.get_entities()) {
                if (!e || !e->has<afterhours::ui::UIComponent>() ||
                    !e->has<afterhours::ui::HasLabel>())
                    continue;
                if (!built_last_frame(e->id)) continue;
                if (e->get<afterhours::ui::HasLabel>().label.find(needle) ==
                    std::string::npos)
                    continue;
                hits.push_back(
                    {e->id, afterhours::testing::ui_commands::get_screen_rect(*e)});
            }
            return hits;
        };
        const auto a = find(cmd.arg(0));
        const auto b = find(cmd.arg(1));
        if (a.size() != 1 || b.size() != 1) {
            if (cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail(std::format(
                "expect_text_left_of: '{}' named {} labels and '{}' named {}, wanted one each",
                cmd.arg(0), a.size(), cmd.arg(1), b.size()));
            return;
        }
        const RectangleType left = a[0].second;
        const RectangleType right = b[0].second;
        if (a[0].first != b[0].first &&
            std::fabs(left.y - right.y) <= 2.0f &&
            left.x + left.width <= right.x + 1.0f) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format(
            "expect_text_left_of: '{}' [{:.0f},{:.0f} {:.0f}x{:.0f}] is not left of '{}' [{:.0f},{:.0f} {:.0f}x{:.0f}]{}",
            cmd.arg(0), left.x, left.y, left.width, left.height, cmd.arg(1),
            right.x, right.y, right.width, right.height,
            a[0].first == b[0].first ? " (one label holds both)" : ""));
    }
};

// expect_ui_rel <a> <relation> <b> [tolerance=1]: a GEOMETRIC RELATION between
// two named widgets, so a script states the invariant it means ("the bubble
// hugs the pane's right edge", "the last row is below the viewport", "after
// the scroll it is inside it") instead of a pixel a given face produced.
// Both widgets must have been built by the most recent UI build (a row below
// the fold counts: its builder ran; a widget whose builder stopped does not,
// whatever rect it still carries). Relations:
//   inside        a's rect lies within b's (each edge, within tolerance)
//   outside_below a's top edge is at or below b's bottom edge
//   above         a's bottom edge is at or above b's top edge
//   right_edge    a.right == b.right   (within tolerance)
//   left_edge     a.left  == b.left
//   left_of_by:N  a.right + N == b.left  (a sits N px clear, left of b)
//   clear_right_by:N  a.right + N <= b.right  (a leaves b a trailing strip)
//   same_y        a.y == b.y            same_h  a.h == b.h
//   centered_y    a's vertical centre == b's, so the padding splits evenly
// A missing widget retries until the give-up frame, then fails by name.
struct HandleExpectUiRelCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    // Built by the most recent build (see built_last_frame): an off-screen
    // row qualifies, a retired-in-grace one does not. The rect is the SCREEN
    // rect -- modifiers and the enclosing scroll offset applied, the same
    // `get_screen_rect` assert_ui reads -- so a row inside a scrolled body is
    // where it is drawn, not where it was laid out.
    static std::optional<RectangleType> find(const std::string& name) {
        std::optional<RectangleType> out;
        for (const auto& e :
             afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
            if (!e || !e->has<afterhours::ui::UIComponent>() ||
                !e->has<afterhours::ui::UIComponentDebug>())
                continue;
            if (e->get<afterhours::ui::UIComponentDebug>().name() != name) continue;
            if (!built_last_frame(e->id)) continue;
            out = afterhours::testing::ui_commands::get_screen_rect(*e);
        }
        return out;
    }
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_ui_rel")) return;
        if (!cmd.has_args(3)) {
            cmd.fail("expect_ui_rel requires <a> <relation> <b> [tolerance]");
            return;
        }
        const float tol = cmd.args.size() >= 4 ? std::atof(cmd.arg(3).c_str()) : 1.0f;
        const auto A = find(cmd.arg(0));
        const auto B = find(cmd.arg(2));
        if (!A || !B) {
            if (cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail(std::format("expect_ui_rel: no widget named '{}'",
                                 !A ? cmd.arg(0) : cmd.arg(2)));
            return;
        }
        const auto a = *A;
        const auto b = *B;
        const std::string& rel = cmd.arg(1);
        const auto eq = [tol](float p, float q) { return std::fabs(p - q) <= tol; };
        bool ok = false;
        if (rel == "inside")
            ok = a.x >= b.x - tol && a.y >= b.y - tol &&
                 a.x + a.width <= b.x + b.width + tol &&
                 a.y + a.height <= b.y + b.height + tol;
        else if (rel == "outside_below")
            ok = a.y >= b.y + b.height - tol;
        else if (rel == "above")
            ok = a.y + a.height <= b.y + tol;
        else if (rel == "right_edge")
            ok = eq(a.x + a.width, b.x + b.width);
        else if (rel == "left_edge")
            ok = eq(a.x, b.x);
        else if (rel == "same_y")
            ok = eq(a.y, b.y);
        else if (rel == "same_h")
            ok = eq(a.height, b.height);
        else if (rel == "centered_y")
            ok = eq(a.y + a.height * 0.5f, b.y + b.height * 0.5f);
        else if (rel.rfind("left_of_by:", 0) == 0)
            ok = eq(a.x + a.width + std::atof(rel.c_str() + 11), b.x);
        else if (rel.rfind("clear_right_by:", 0) == 0)
            ok = a.x + a.width + std::atof(rel.c_str() + 15) <=
                 b.x + b.width + tol;
        else {
            cmd.fail(std::format("expect_ui_rel: unknown relation '{}'", rel));
            return;
        }
        if (ok) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format(
            "expect_ui_rel: '{}' [{:.0f},{:.0f} {:.0f}x{:.0f}] is not {} '{}' [{:.0f},{:.0f} {:.0f}x{:.0f}] (tol {})",
            cmd.arg(0), a.x, a.y, a.width, a.height, rel, cmd.arg(2), b.x, b.y, b.width,
            b.height, tol));
    }
};

// expect_label_fits <name>: every rendered widget carrying that debug name
// drew its whole label. expect_text can't say this -- the registry holds the
// label as written, so a clipped "Manage…" and one that fits register
// the same string. The renderer already knows: it leaves the answer in
// HasLabel::truncated for the tooltip, and this reads that flag from the
// frame that just painted. A missing or clipped label retries to the
// give-up frame, because a layout that's still settling may earn the room
// on its next pass; one that never does fails with the words and the box.
struct HandleExpectLabelFitsCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_label_fits")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_label_fits requires <name>");
            return;
        }
        const std::string name = cmd.arg(0);
        int labels = 0;
        std::string clipped;
        for (const auto& e :
             afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
            if (!e || !e->has<afterhours::ui::UIComponent>() ||
                !e->has<afterhours::ui::UIComponentDebug>() ||
                !e->has<afterhours::ui::HasLabel>())
                continue;
            if (e->get<afterhours::ui::UIComponentDebug>().name() != name)
                continue;
            if (!built_last_frame(e->id)) continue;
            const auto& cmp = e->get<afterhours::ui::UIComponent>();
            if (!cmp.was_rendered_to_screen || cmp.should_hide) continue;
            const auto& label = e->get<afterhours::ui::HasLabel>();
            ++labels;
            if (!label.truncated) continue;
            const auto r =
                afterhours::testing::ui_commands::get_screen_rect(*e);
            if (!clipped.empty()) clipped += ", ";
            clipped += std::format("\"{}\" in {:.0f}x{:.0f}", label.label,
                                   r.width, r.height);
        }
        if (labels > 0 && clipped.empty()) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        if (labels == 0) {
            cmd.fail(std::format(
                "expect_label_fits: no rendered label named '{}'", name));
            return;
        }
        cmd.fail(std::format("expect_label_fits: '{}' clips {}", name,
                             clipped));
    }
};

// mark_ui <label> <name[#n]>... / expect_ui_mark <label> same
// expect_ui_mark <label> <name[#n]> <x|y|w|h> <min-delta> <max-delta>
// trace_ui_gap <frames> <a> <b> / trace_scroll <frames> <name> <min-steps>
//
// Geometry across TIME, which assert_ui cannot say: it retries until a rect
// matches or the give-up frame, so a composer that grows a frame before the
// transcript follows -- or a transcript that jumps 60pt on a keystroke and
// jumps back when the draft clears -- passes every assertion written after
// a wait. These read the most recent build ONCE, immediately, and fail with
// the rects they saw. A name may carry #n to pick the nth built match in
// x-then-y order (three panes build three transcript_bottom_pads).
//
// trace_ui_gap samples b.y-(a.y+a.h) on every frame of its window and fails
// if the gap ever changes, which is "the two move in the same frame" stated
// as a thing a frame can break. trace_scroll counts the frames on which a
// scroll view's rendered offset actually moved, so a glide that collapses
// into one step fails by count rather than by somebody watching it.
struct HandleUiMarkCommands
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    static std::optional<RectangleType> find(const std::string& spec) {
        std::string name = spec;
        std::size_t nth = 1;
        if (const std::size_t hash = spec.rfind('#'); hash != std::string::npos) {
            name = spec.substr(0, hash);
            nth = static_cast<std::size_t>(std::max(1, std::atoi(spec.c_str() + hash + 1)));
        }
        std::vector<RectangleType> hits;
        for (const auto& e :
             afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
            if (!e || !e->has<afterhours::ui::UIComponent>() ||
                !e->has<afterhours::ui::UIComponentDebug>())
                continue;
            if (e->get<afterhours::ui::UIComponentDebug>().name() != name) continue;
            if (!built_last_frame(e->id)) continue;
            hits.push_back(afterhours::testing::ui_commands::get_screen_rect(*e));
        }
        std::sort(hits.begin(), hits.end(), [](const RectangleType& a, const RectangleType& b) {
            return a.x != b.x ? a.x < b.x : a.y < b.y;
        });
        if (nth > hits.size()) return std::nullopt;
        return hits[nth - 1];
    }
    static std::string show(const RectangleType& r) {
        return std::format("[{:.1f},{:.1f} {:.1f}x{:.1f}]", r.x, r.y, r.width, r.height);
    }
    std::map<std::string, std::vector<std::pair<std::string, RectangleType>>> marks_;
    // One trace runs at a time; the runner dispatches one command at a time.
    int traceLeft_ = 0;
    float traceGap_ = 0.0f;
    std::vector<float> traceOffsets_;

    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        if (cmd.is("mark_ui")) {
            if (!cmd.has_args(2)) { cmd.fail("mark_ui requires <label> <name>..."); return; }
            std::vector<std::pair<std::string, RectangleType>> rects;
            for (std::size_t i = 1; i < cmd.args.size(); ++i) {
                const auto r = find(cmd.arg(i));
                if (!r) { cmd.fail(std::format("mark_ui: no built widget '{}'", cmd.arg(i))); return; }
                rects.emplace_back(cmd.arg(i), *r);
            }
            marks_[cmd.arg(0)] = std::move(rects);
            cmd.consume();
            return;
        }
        if (cmd.is("expect_ui_mark")) {
            if (!cmd.has_args(2)) { cmd.fail("expect_ui_mark requires <label> same|<name> <field> <lo> <hi>"); return; }
            const auto it = marks_.find(cmd.arg(0));
            if (it == marks_.end()) { cmd.fail(std::format("expect_ui_mark: no mark '{}'", cmd.arg(0))); return; }
            if (cmd.arg(1) == "same") {
                for (const auto& [spec, was] : it->second) {
                    const auto now = find(spec);
                    if (!now) { cmd.fail(std::format("expect_ui_mark {}: '{}' is no longer built", cmd.arg(0), spec)); return; }
                    if (std::fabs(now->x - was.x) > 0.5f || std::fabs(now->y - was.y) > 0.5f ||
                        std::fabs(now->width - was.width) > 0.5f ||
                        std::fabs(now->height - was.height) > 0.5f) {
                        cmd.fail(std::format("expect_ui_mark {}: '{}' moved {} -> {}",
                                             cmd.arg(0), spec, show(was), show(*now)));
                        return;
                    }
                }
                cmd.consume();
                return;
            }
            if (!cmd.has_args(5)) { cmd.fail("expect_ui_mark requires <label> <name> <field> <lo> <hi>"); return; }
            for (const auto& [spec, was] : it->second) {
                if (spec != cmd.arg(1)) continue;
                const auto now = find(spec);
                if (!now) { cmd.fail(std::format("expect_ui_mark: '{}' is no longer built", spec)); return; }
                const std::string& f = cmd.arg(2);
                const float a = f == "x" ? was.x : f == "y" ? was.y : f == "w" ? was.width : was.height;
                const float b = f == "x" ? now->x : f == "y" ? now->y : f == "w" ? now->width : now->height;
                const float lo = std::atof(cmd.arg(3).c_str()), hi = std::atof(cmd.arg(4).c_str());
                if (b - a < lo || b - a > hi) {
                    cmd.fail(std::format("expect_ui_mark {}: '{}' {} changed {:.1f} ({} -> {}), wanted [{}, {}]",
                                         cmd.arg(0), spec, f, b - a, show(was), show(*now), lo, hi));
                    return;
                }
                cmd.consume();
                return;
            }
            cmd.fail(std::format("expect_ui_mark {}: '{}' was not in the mark", cmd.arg(0), cmd.arg(1)));
            return;
        }
        if (cmd.is("trace_ui_gap") || cmd.is("trace_scroll")) {
            if (!cmd.has_args(3)) { cmd.fail("trace_ui_gap <frames> <a> <b> / trace_scroll <frames> <name> <min-steps>"); return; }
            if (traceLeft_ == 0) {
                traceLeft_ = std::max(1, std::atoi(cmd.arg(0).c_str()));
                traceOffsets_.clear();
                traceGap_ = 1e9f;
                cmd.start_running(30.0f, [] {});
            }
            if (cmd.is("trace_ui_gap")) {
                const auto a = find(cmd.arg(1));
                const auto b = find(cmd.arg(2));
                if (!a || !b) { traceLeft_ = 0; cmd.fail("trace_ui_gap: a widget stopped being built"); return; }
                const float gap = b->y - (a->y + a->height);
                if (traceGap_ == 1e9f) traceGap_ = gap;
                if (std::fabs(gap - traceGap_) > 0.5f) {
                    traceLeft_ = 0;
                    cmd.fail(std::format("trace_ui_gap: '{}' {} and '{}' {} left a {:.1f} gap, the trace began at {:.1f} -- they did not move in the same frame",
                                         cmd.arg(1), show(*a), cmd.arg(2), show(*b), gap, traceGap_));
                    return;
                }
            } else {
                bool found = false;
                for (const auto& e : afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
                    if (!e || !e->has<afterhours::ui::HasScrollView>() ||
                        !e->has<afterhours::ui::UIComponentDebug>())
                        continue;
                    if (e->get<afterhours::ui::UIComponentDebug>().name() != cmd.arg(1)) continue;
                    if (!built_last_frame(e->id)) continue;
                    traceOffsets_.push_back(e->get<afterhours::ui::HasScrollView>().scroll_offset.y);
                    found = true;
                    break;
                }
                if (!found) { traceLeft_ = 0; cmd.fail(std::format("trace_scroll: no scroll view '{}'", cmd.arg(1))); return; }
            }
            if (--traceLeft_ > 0) { cmd.retry(); return; }
            if (cmd.is("trace_scroll")) {
                int steps = 0;
                float worst = 0.0f;
                for (std::size_t i = 1; i < traceOffsets_.size(); ++i) {
                    const float d = std::fabs(traceOffsets_[i] - traceOffsets_[i - 1]);
                    if (d > 0.5f) ++steps;
                    worst = std::max(worst, d);
                }
                const float total = traceOffsets_.empty() ? 0.0f
                    : std::fabs(traceOffsets_.back() - traceOffsets_.front());
                const int want = std::atoi(cmd.arg(2).c_str());
                if (steps < want || total < 10.0f) {
                    cmd.fail(std::format("trace_scroll '{}': {} moving frames over {:.1f}pt (worst single step {:.1f}), wanted at least {} moving frames",
                                         cmd.arg(1), steps, total, worst, want));
                    return;
                }
            }
            cmd.consume();
            return;
        }
    }
};

// expect_ui_rows_join <prefix> <text...>: the labels of <prefix>_0, _1, ...
// (every row BUILT this frame, in index order -- a row scrolled below the
// viewport counts: it exists and is reachable, which is the opposite of
// clipped) hold the given text, allowing ONLY what a line wrapper is allowed
// to do: at a row boundary the text's whitespace may be dropped (a break at a
// space) or a token may continue on the next row (a break inside a long
// token). Whitespace INSIDE a row is compared as written -- a space lost or
// added inside a row fails; a space lost exactly AT a break point is not
// observable from rendered rows (see `mismatch`). Nothing clipped: every
// character present; nothing invented: no character extra; an ellipsised
// last row fails (the ellipsis is not in the text). `<text>` = `-` asserts
// that NO row under the prefix was built by the most recent build.
struct HandleExpectUiRowsJoinCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    // Match `rows` against `want`: rows concatenate exactly, except that at
    // each row boundary any run of whitespace in `want` may be absent from the
    // rows (the wrapper dropped it). Returns the first mismatch description or
    // "" on success.
    struct Row {
        float y, x;
        std::string label;
    };
    // Match `rows` against `want`. Rows concatenate exactly; at a row boundary
    // the wrapper is allowed to have dropped whitespace that is in `want`, or
    // to have continued a token onto the next row. What the rendered rows
    // CANNOT tell is whether a boundary with no whitespace in `want` was a
    // break inside a token or a space the text lost: two source strings that
    // differ only by a space at a break point render the same rows. rows_join
    // asserts rendered content and order; a space's presence is provable only
    // where both sides of it are inside ONE row, and a control for that first
    // asserts the pair is visible on one row (expect_text) before asserting
    // the lost-space text. Exact source semantics beyond that come from a
    // source receipt (the backend's own copy of the command), not the rows.
    // Returns "" on success.
    static std::string mismatch(const std::vector<Row>& rows, const std::string& want) {
        size_t w = 0;
        for (size_t ri = 0; ri < rows.size(); ++ri) {
            const std::string& row = rows[ri].label;
            for (size_t i = 0; i < row.size(); ++i, ++w) {
                if (w >= want.size())
                    return std::format("row {} has extra text starting \"{}\"", ri, row.substr(i, 24));
                if (row[i] != want[w])
                    return std::format("row {} col {}: got '{}' expected '{}'", ri, i, row[i], want[w]);
            }
            if (ri + 1 < rows.size())
                while (w < want.size() && std::isspace(static_cast<unsigned char>(want[w]))) ++w;
        }
        while (w < want.size() && std::isspace(static_cast<unsigned char>(want[w]))) ++w;
        if (w < want.size())
            return std::format("rows end before the text; missing \"{}\"", want.substr(w, 32));
        return "";
    }
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_ui_rows_join")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_ui_rows_join requires <prefix> <text...>");
            return;
        }
        const std::string prefix = cmd.arg(0) + "_";
        // `-` = expect NO rows built under the prefix: the negative case, so a
        // script can prove rows that were built and then withdrawn do not
        // count while their old rects and labels linger in the grace window.
        const std::string want = joined_args(cmd, 1);
        const bool wantNone = want == "-";
        // Only rows the most recent build produced (built_last_frame): a
        // row scrolled below the viewport counts, a row whose builder stopped
        // does not -- however long its old rect and label linger.
        // Rows in VISUAL order (y, then x) -- the index suffix is a build
        // key, not a reading order, and the same prefix can be built by more
        // than one card in a frame. Only names of the exact shape
        // <prefix>_<digits> count (no `_line`, no `_body`).
        std::vector<Row> rows;
        int named = 0;  // candidates by name, before the build-ledger gate
        for (const auto& e :
             afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
            if (!e || !e->has<afterhours::ui::UIComponent>() ||
                !e->has<afterhours::ui::UIComponentDebug>() ||
                !e->has<afterhours::ui::HasLabel>())
                continue;
            const std::string& n = e->get<afterhours::ui::UIComponentDebug>().name();
            if (n.rfind(prefix, 0) != 0) continue;
            const std::string tail = n.substr(prefix.size());
            if (tail.empty() || !std::all_of(tail.begin(), tail.end(), ::isdigit)) continue;
            ++named;
            if (!built_last_frame(e->id)) {
                for (const auto& [hash, rec] : afterhours::ui::imm::existing_ui_elements)
                    if (rec.id == e->id)
                        std::fprintf(stderr, "[expect_ui_rows_join] %s last_built_frame=%zu ui_build_frame=%zu\n",
                                     n.c_str(), rec.last_built_frame, afterhours::ui::imm::ui_build_frame);
                continue;
            }
            const auto r = afterhours::testing::ui_commands::get_screen_rect(*e);
            rows.push_back({r.y, r.x, e->get<afterhours::ui::HasLabel>().label});
        }
        std::sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) {
            return a.y != b.y ? a.y < b.y : a.x < b.x;
        });
        std::string why;
        if (wantNone)
            why = rows.empty() ? std::string()
                               : std::format("{} rows still built, first \"{}\"", rows.size(),
                                             rows.front().label.substr(0, 24));
        else if (rows.empty())
            why = named == 0 ? std::string("no rows by name")
                             : std::format("{} rows by name, none stamped by the last build "
                                           "(ui_build_frame={})",
                                           named, afterhours::ui::imm::ui_build_frame);
        else
            why = mismatch(rows, want);
        if (why.empty()) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("expect_ui_rows_join: {} rows under '{}': {}", rows.size(),
                             cmd.arg(0), why));
    }
};

// capture_receipt <debug_name> [expect_scale=<s>]: WHERE a painted widget is,
// for cropping an outside capture of THIS window -- every number read from
// afterhours' own letterbox and AppKit's own conversions, none guessed. One
// line on stdout:
//
//   [capture-receipt] name=<n> stamp=<build> pid=<p> window=<num> owned=1
//       backing=<scale> content_pt=<x>,<y>,<w>x<h> window_pt=<x>,<y>,<w>x<h>
//       screen_pt=<x>,<y>,<w>x<h> frame_pt=<x>,<y>,<w>x<h>
//       crop_px=<x>,<y>,<w>x<h> fill=<RRGGBB|-> letterbox=<dest x,y,wxh>
//       letterbox_scale=<s>
//
// Spaces, named exactly: `content_pt` is the UI's own coordinate space
// (afterhours logical points, top-left) -- the rect as the app laid it out;
// `window_pt` is that rect through the letterbox's inverse (equal to
// content_pt when letterbox_scale is 1, as it is here); `screen_pt` /
// `frame_pt` are AppKit points; `crop_px` is PIXELS = points x `backing`.
// The one field in pixels is crop_px. (`scale` used to name two different
// things on one line -- the backing scale and the letterbox scale -- and a
// reader taking "the scale field" got the wrong one.)
//
// `crop_px` is the rect inside `screencapture -x -o -l <window>` of this
// window (that capture is the window FRAME without shadow, at backing
// scale): crop the PNG at exactly those pixels -- that is the whole rigid
// transform. Verification is the crop's own edges against the reported
// rect, never against the reference image.
//
// Refuses when: headless / no window; the backend is not the offline mock;
// the widget was not painted this frame; the window server says the window
// is not this process's; the letterbox scale is not 1 (a letterboxed frame
// means the content is not 1:1 with the window and a crop would need a
// resample, which this never does); or the two content sizes -- sokol's and
// AppKit's contentView -- disagree by more than a point.
// capture_marker on <x> <y> <w> <h> | off: the flat test marker the receipt is
// PROVEN on (see capture_marker_system.h). Same gate as capture_receipt --
// windowed, offline mock -- and never persisted.
struct HandleCaptureMarkerCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("capture_marker")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("capture_marker requires on <x> <y> <w> <h> | off");
            return;
        }
        auto& m = ecs::capture_marker_state();
        if (cmd.arg(0) == "off") {
            m = {};
            cmd.consume();
            return;
        }
        const ecs::AppComponent* app = app_component();
        const std::string backend = app ? app->backend_label : std::string("none");
        if (backend != "mock") {
            cmd.fail(std::format("capture_marker refuses a '{}' backend", backend));
            return;
        }
        if (!hanabi_native_has_window()) {
            cmd.fail("capture_marker needs a real window (HANABI_E2E_WINDOWED=1)");
            return;
        }
        if (cmd.arg(0) != "on" || !cmd.has_args(5)) {
            cmd.fail("capture_marker requires on <x> <y> <w> <h> | off");
            return;
        }
        m.on = true;
        m.x = std::atof(cmd.arg(1).c_str());
        m.y = std::atof(cmd.arg(2).c_str());
        m.w = std::atof(cmd.arg(3).c_str());
        m.h = std::atof(cmd.arg(4).c_str());
        cmd.consume();
    }
};

struct HandleCaptureReceiptCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("capture_receipt")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("capture_receipt requires <debug_name> [expect_scale=<s>]");
            return;
        }
        const ecs::AppComponent* app = app_component();
        const std::string backend = app ? app->backend_label : std::string("none");
        if (backend != "mock") {
            cmd.fail(std::format("capture_receipt refuses a '{}' backend: a window "
                                 "capture may only be taken of the offline mock.",
                                 backend));
            return;
        }
        if (!hanabi_native_has_window()) {
            cmd.fail("capture_receipt needs a real window: this run is headless "
                     "(HANABI_E2E_WINDOWED=1).");
            return;
        }
        const std::string& name = cmd.arg(0);
        const afterhours::Entity* target = nullptr;
        for (const auto& e :
             afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
            if (!e || !e->has<afterhours::ui::UIComponent>() ||
                !e->has<afterhours::ui::UIComponentDebug>())
                continue;
            if (e->get<afterhours::ui::UIComponentDebug>().name() != name) continue;
            if (!e->get<afterhours::ui::UIComponent>().was_rendered_to_screen) continue;
            target = e.get();
        }
        if (target == nullptr) {
            if (cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail(std::format("capture_receipt: no painted widget named '{}'", name));
            return;
        }
        const auto r = target->get<afterhours::ui::UIComponent>().rect();

        // Content -> window: the letterbox's inverse, the same Viewport the
        // pointer's window_to_content reads. Refuse a scaled letterbox: the
        // crop is rigid or it is nothing.
        const int winW = afterhours::graphics::get_screen_width();
        const int winH = afterhours::graphics::get_screen_height();
        const auto vp = afterhours::window_manager::content_viewport(winW, winH);
        if (std::fabs(vp.scale - 1.0f) > 0.001f) {
            cmd.fail(std::format("capture_receipt: the content is letterboxed at scale {:.4f} "
                                 "(dest {:.0f},{:.0f} {:.0f}x{:.0f} in a {}x{} window); a "
                                 "rigid crop cannot represent that.",
                                 vp.scale, vp.dest.x, vp.dest.y, vp.dest.width,
                                 vp.dest.height, winW, winH));
            return;
        }
        const auto tl = afterhours::window_manager::content_to_window(
            Vector2Type{r.x, r.y}, winW, winH);
        const auto br = afterhours::window_manager::content_to_window(
            Vector2Type{r.x + r.width, r.y + r.height}, winW, winH);
        const double wx = tl.x, wy = tl.y, ww = br.x - tl.x, wh = br.y - tl.y;

        HanabiNativeWindowReceipt win{};
        hanabi_native_window_receipt(&win);
        if (!win.ok) {
            cmd.fail(std::format("capture_receipt: {}", win.why));
            return;
        }
        // sokol's window size and AppKit's contentView must be the same
        // surface, or the content->window step above is about a different
        // rectangle than the one AppKit will capture.
        if (std::fabs(win.content_w - winW) > 1.0 || std::fabs(win.content_h - winH) > 1.0) {
            cmd.fail(std::format("capture_receipt: sokol says the window is {}x{} but "
                                 "AppKit's contentView is {:.1f}x{:.1f}; transforms disagree.",
                                 winW, winH, win.content_w, win.content_h));
            return;
        }
        if (cmd.args.size() >= 2) {
            const std::string& a = cmd.arg(1);
            if (a.rfind("expect_scale=", 0) == 0) {
                const double want = std::atof(a.c_str() + 13);
                if (std::fabs(want - win.backing_scale) > 0.001) {
                    cmd.fail(std::format("capture_receipt: backing scale is {:.2f}, expected {:.2f}",
                                         win.backing_scale, want));
                    return;
                }
            }
        }
        double sx = 0, sy = 0, sw = 0, sh = 0, fx = 0, fy = 0;
        if (!hanabi_native_content_rect_to_screen(wx, wy, ww, wh, &sx, &sy, &sw, &sh, &fx, &fy)) {
            cmd.fail("capture_receipt: the window went away during the read");
            return;
        }
        const double k = win.backing_scale;
        // The widget's own fill this frame, so the check can prove the crop
        // holds THESE pixels (its border is this colour, one pixel outside is
        // not) rather than merely a rectangle of the right size. "-" when the
        // widget paints no fill of its own.
        std::string fill = "-";
        if (target->has<afterhours::HasColor>()) {
            const auto c = target->get<afterhours::HasColor>().color();
            if (c.a == 255)
                fill = std::format("{:02X}{:02X}{:02X}", static_cast<unsigned>(c.r),
                                   static_cast<unsigned>(c.g), static_cast<unsigned>(c.b));
        }
        std::printf(
            "[capture-receipt] name=%s stamp=%s pid=%d window=%ld owned=%d visible=%d "
            "backing=%.2f content_pt=%.1f,%.1f,%.1fx%.1f window_pt=%.1f,%.1f,%.1fx%.1f "
            "screen_pt=%.1f,%.1f,%.1fx%.1f frame_pt=%.1f,%.1f,%.1fx%.1f "
            "contentview_pt=%.1f,%.1f,%.1fx%.1f crop_px=%.0f,%.0f,%.0fx%.0f fill=%s "
            "letterbox=%.0f,%.0f,%.0fx%.0f letterbox_scale=%.4f\n",
            name.c_str(), build_stamp(), win.pid, win.window_number, win.owned, win.visible,
            k, r.x, r.y, r.width, r.height, wx, wy, ww, wh, sx, sy, sw, sh, win.frame_x,
            win.frame_y, win.frame_w, win.frame_h, win.content_x, win.content_y,
            win.content_w, win.content_h, std::round(fx * k), std::round(fy * k),
            std::round(sw * k), std::round(sh * k), fill.c_str(), vp.dest.x, vp.dest.y,
            vp.dest.width, vp.dest.height, vp.scale);
        std::fflush(stdout);
        cmd.consume();
    }
};

// presented_begin / expect_presented <label> <name>... /
// expect_presented_flat_between <left> <right> / capture_presented <path>:
// what the real drawable
// holds, not what the app built.
//
// Sokol drops the rest of a frame that overruns its vertex buffer, and
// every widget still reports itself painted, so a window can lose its tab
// bars, headers, composer docks and a whole sibling pane while geometry
// and text assertions stay green. These read the presented pixels back:
// each named rect has to carry real ink -- pixels well away from the
// rect's dominant colour, which a flat ground the chrome never reached
// doesn't have -- the strip between two panes has to stay flat, which is
// what an unclipped transcript child would paint over, and no frame
// since presented_begin may have overrun Sokol at all. Same gate as
// capture_receipt: the offline mock, in a real window.
struct HandlePresentedCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    static const afterhours::Entity* painted(const std::string& name) {
        const afterhours::Entity* found = nullptr;
        for (const auto& e :
             afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
            if (!e || !e->has<afterhours::ui::UIComponent>() ||
                !e->has<afterhours::ui::UIComponentDebug>())
                continue;
            if (e->get<afterhours::ui::UIComponentDebug>().name() != name) continue;
            if (!e->get<afterhours::ui::UIComponent>().was_rendered_to_screen) continue;
            found = e.get();
        }
        return found;
    }
    // Ink in a content-space rect: pixels whose colour sits well away
    // from the rect's dominant one, and how many pixels there were.
    static std::pair<std::size_t, std::size_t> ink(
        const hanabi::resize_drive::DrawablePixels& px, double x, double y,
        double w, double h, double scale) {
        const int x0 = std::max(0, static_cast<int>(std::round(x * scale)));
        const int y0 = std::max(0, static_cast<int>(std::round(y * scale)));
        const int x1 = std::min(px.w, static_cast<int>(std::round((x + w) * scale)));
        const int y1 = std::min(px.h, static_cast<int>(std::round((y + h) * scale)));
        if (x1 <= x0 || y1 <= y0) return {0, 0};
        std::unordered_map<std::uint32_t, std::size_t> seen;
        std::uint32_t dominant = 0;
        std::size_t best = 0, total = 0;
        for (int yy = y0; yy < y1; ++yy)
            for (int xx = x0; xx < x1; ++xx) {
                const std::size_t at = (static_cast<std::size_t>(yy) * px.w + xx) * 4;
                const std::uint32_t c = (std::uint32_t(px.rgba[at]) << 16) |
                                        (std::uint32_t(px.rgba[at + 1]) << 8) |
                                        px.rgba[at + 2];
                if (++seen[c] > best) { best = seen[c]; dominant = c; }
                ++total;
            }
        const int dr = int(dominant >> 16 & 255), dg = int(dominant >> 8 & 255),
                  db = int(dominant & 255);
        std::size_t inked = 0;
        for (int yy = y0; yy < y1; ++yy)
            for (int xx = x0; xx < x1; ++xx) {
                const std::size_t at = (static_cast<std::size_t>(yy) * px.w + xx) * 4;
                const int d = std::abs(int(px.rgba[at]) - dr) +
                              std::abs(int(px.rgba[at + 1]) - dg) +
                              std::abs(int(px.rgba[at + 2]) - db);
                if (d > 60) ++inked;
            }
        return {inked, total};
    }
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        const bool begin = cmd.is("presented_begin");
        const bool expect = cmd.is("expect_presented");
        const bool flat = cmd.is("expect_presented_flat_between");
        const bool capture = cmd.is("capture_presented");
        const bool census = cmd.is("graphics_census");
        const bool buffers = cmd.is("expect_draw_buffers");
        if (!begin && !expect && !flat && !capture && !census && !buffers) return;
        const ecs::AppComponent* app = app_component();
        const std::string backend = app ? app->backend_label : std::string("none");
        if (backend != "mock") {
            cmd.fail(std::format("the presented commands refuse a '{}' backend: "
                                 "drawable pixels may only be read from the offline mock",
                                 backend));
            return;
        }
        if (buffers) {
            int vertices = 0, commands = 0;
            metal_draw_buffer_sizes(&vertices, &commands);
            const int want_v = std::atoi(cmd.arg(0).c_str());
            const int want_c = std::atoi(cmd.arg(1).c_str());
            std::printf("[graphics] buffers vertices=%d commands=%d\n", vertices, commands);
            if (vertices != want_v || commands != want_c) {
                cmd.fail(std::format("expect_draw_buffers: the context holds {} "
                                     "vertices and {} commands, not {} and {}",
                                     vertices, commands, want_v, want_c));
                return;
            }
            cmd.consume();
            return;
        }
        if (!hanabi_native_has_window()) {
            cmd.fail("the presented commands need a real window: this run is headless");
            return;
        }
        if (census) {
            // The gate reads this line by line: a depth texture or a
            // third drawable standing after a resize is in the log
            // whether or not a script could phrase it.
            metal_graphics_census();
            std::fflush(stdout);
            cmd.consume();
            return;
        }
        if (begin) {
            hanabi::resize_drive::drawable_pixels_install();
            hanabi::draw_budget::reset();
            cmd.consume();
            return;
        }
        hanabi::resize_drive::DrawablePixels px;
        std::string why;
        if (!hanabi::resize_drive::take_drawable_pixels(px, why)) {
            if (!why.empty()) {
                cmd.fail(std::format("expect_presented: {}", why));
                return;
            }
            if (cmd.frames_alive <= 1)
                hanabi::resize_drive::request_drawable_pixels();
            if (cmd.frames_alive < kGiveUpFrame) { cmd.retry(); return; }
            cmd.fail("expect_presented: the frame loop never serviced the pixel read");
            return;
        }
        float cw = 0, ch = 0;
        hanabi_native_content_size(&cw, &ch);
        if (cw <= 0 || ch <= 0) { cmd.fail("expect_presented: no content size"); return; }
        const double scale = px.w / static_cast<double>(cw);
        if (capture) {
            if (!cmd.has_args(1)) {
                cmd.fail("capture_presented requires <path>");
                return;
            }
            const auto png = afterhours::encode_image(
                afterhours::Image{px.w, px.h, px.rgba});
            std::ofstream out(cmd.arg(0), std::ios::binary);
            if (!png || !out) {
                cmd.fail(std::format("capture_presented: couldn't write '{}'",
                                     cmd.arg(0)));
                return;
            }
            out.write(reinterpret_cast<const char*>(png->data()),
                      static_cast<std::streamsize>(png->size()));
            std::printf("[presented] capture %s drawable=%dx%d content=%.1fx%.1f scale=%.2f\n",
                        cmd.arg(0).c_str(), px.w, px.h, cw, ch, scale);
            std::fflush(stdout);
            cmd.consume();
            return;
        }
        const auto& budget = hanabi::draw_budget::counts();
        if (flat) {
            if (!cmd.has_args(2)) {
                cmd.fail("expect_presented_flat_between requires <left> <right>");
                return;
            }
            const auto* a = painted(cmd.arg(0));
            const auto* b = painted(cmd.arg(1));
            if (a == nullptr || b == nullptr) {
                if (cmd.frames_alive < kGiveUpFrame) { cmd.retry(); return; }
                cmd.fail(std::format("expect_presented_flat_between: '{}' or '{}' wasn't painted",
                                     cmd.arg(0), cmd.arg(1)));
                return;
            }
            const auto ra = a->get<afterhours::ui::UIComponent>().rect();
            const auto rb = b->get<afterhours::ui::UIComponent>().rect();
            const double x = ra.x + ra.width, w = rb.x - x;
            const double y = std::max(ra.y, rb.y);
            const double h = std::min(ra.y + ra.height, rb.y + rb.height) - y;
            if (w <= 0 || h <= 0) {
                cmd.fail(std::format("expect_presented_flat_between: no strip between '{}' and '{}'",
                                     cmd.arg(0), cmd.arg(1)));
                return;
            }
            const auto [inked, total] = ink(px, x, y, w, h, scale);
            std::printf("[presented] flat_between %s %s strip=%.1f,%.1f,%.1fx%.1f ink=%zu/%zu\n",
                        cmd.arg(0).c_str(), cmd.arg(1).c_str(), x, y, w, h, inked, total);
            std::fflush(stdout);
            // The divider's own grip lives here, so this isn't zero. A
            // transcript child that escaped its clip would paint most of it.
            if (total == 0 || inked * 10 > total) {
                cmd.fail(std::format("expect_presented_flat_between {} {}: {}/{} pixels carry ink "
                                     "-- something painted over the strip between the panes",
                                     cmd.arg(0), cmd.arg(1), inked, total));
                return;
            }
            cmd.consume();
            return;
        }
        if (!cmd.has_args(2)) {
            cmd.fail("expect_presented requires <label> <name>...");
            return;
        }
        std::string line = std::format(
            "[presented] {} drawable={}x{} scale={:.2f} frames={} overflow={} "
            "max_vertices={} max_commands={}",
            cmd.arg(0), px.w, px.h, scale, budget.frames, budget.overflow_frames,
            budget.max_vertices, budget.max_commands);
        std::string bad;
        for (std::size_t i = 1; i < cmd.args.size(); ++i) {
            const auto* e = painted(cmd.arg(i));
            if (e == nullptr) {
                bad = std::format("'{}' wasn't painted", cmd.arg(i));
                break;
            }
            const auto r = e->get<afterhours::ui::UIComponent>().rect();
            const auto [inked, total] = ink(px, r.x, r.y, r.width, r.height, scale);
            line += std::format(" {}={}/{}", cmd.arg(i), inked, total);
            if (total == 0 || inked < 150) {
                bad = std::format("'{}' holds {}/{} ink pixels in the drawable -- "
                                  "the frame built it and the screen never got it",
                                  cmd.arg(i), inked, total);
                break;
            }
        }
        std::printf("%s\n", line.c_str());
        std::fflush(stdout);
        if (budget.overflow_frames > 0) {
            cmd.fail(std::format("expect_presented {}: {} of {} frames overran Sokol "
                                 "(max {} vertices, {} commands); the rest of those "
                                 "frames didn't draw",
                                 cmd.arg(0), budget.overflow_frames, budget.frames,
                                 budget.max_vertices, budget.max_commands));
            return;
        }
        if (!bad.empty()) {
            cmd.fail(std::format("expect_presented {}: {}", cmd.arg(0), bad));
            return;
        }
        cmd.consume();
    }
};

// native_menu_inject <row> [child] | dismiss: deliver a typed result into the
// native context-menu adapter's slot for the menu that is open, exactly as an
// NSMenuItem target would. ROUTING evidence only -- it proves the app's
// request -> result -> intent path, and says nothing about AppKit's menu.
// Refuses when no native menu is queued or tracking.
//
// native_menu_expect <open|closed|busy|idle|drained> [scope]: the adapter's
// state. `open` = AppKit has the menu ON SCREEN (menuWillOpen: fired, no
// close yet) -- and, with `scope`, the caller's snapshot is for that target;
// `closed` = not on screen; `busy`/`idle` = a generation is / is not owned
// (queued, dispatched or shown) -- a request that never appears is busy,
// never open; `drained` = idle AND no result lingers in the slot (the
// pick-vs-delayed-close guard); `frames_driven>=N` = the adapter's heartbeat
// drove at least N frames while the menu tracked (rendering continued). The
// row forms read the open generation's frozen snapshot: `action`/`no_action`
// and `enabled`/`disabled` by action id, `order <id>...` for top-level rows
// present in that order, and `last <id>` for the row the menu ends with --
// order is otherwise unassertable on this arm, since AppKit owns the pixels
// expect_ui_rel measures on the drawn one.
struct HandleNativeMenuWalkCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    int tick_ = 0;

    void once(float) override {
        auto& q = native_walk_queue();
        if (q.empty()) return;
        if (++tick_ % 2 != 0) return;
        hanabi_native_key(q.front(), "", 0);
        q.erase(q.begin());
    }

    static const hanabi::native_menu::Open* open_state() {
        if (const ecs::AppComponent* app = app_component()) {
            if (app->nativeRowMenu.open()) return &app->nativeRowMenu;
            if (app->nativeMessageMenu.open()) return &app->nativeMessageMenu;
        }
        if (auto* strip = ecs::find_singleton<ecs::TabStripComponent>())
            if (strip->nativeMenu.open()) return &strip->nativeMenu;
        return nullptr;
    }

    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("native_menu_walk")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("native_menu_walk requires <action> [child_action]");
            return;
        }
        if (!hanabi_native_has_window() || !native_mode_on()) {
            cmd.fail("native_menu_walk needs `native_mode on` in a windowed run");
            return;
        }
        {
            const hanabi::native_menu::Open* open = open_state();
            if (open == nullptr || !hanabi::native_menu::tracking()) {
                if (cmd.frames_alive < kGiveUpFrame) {
                    cmd.retry();
                    return;
                }
                cmd.fail("native_menu_walk: no native menu is open");
                return;
            }
            std::vector<unsigned short> plan_;
            std::size_t row = hanabi::native_menu::kNoRow;
            for (std::size_t i = 0; i < open->action_ids.size(); ++i)
                if (open->action_ids[i] == cmd.arg(0)) { row = i; break; }
            if (row == hanabi::native_menu::kNoRow) {
                std::string rows;
                for (const std::string& id : open->action_ids) rows += (id.empty() ? "-" : id) + ",";
                cmd.fail(std::format("native_menu_walk {}: no such row in [{}]", cmd.arg(0), rows));
                return;
            }
            std::size_t downs = 1;
            for (std::size_t i = 0; i < row; ++i)
                if (i >= open->disabled_rows.size() || !open->disabled_rows[i]) ++downs;
            for (std::size_t k = 0; k < downs; ++k) plan_.push_back(125);
            if (cmd.has_args(2)) {
                const auto& kids = row < open->child_action_ids.size() ? open->child_action_ids[row]
                                                                       : std::vector<std::string>{};
                std::size_t child = hanabi::native_menu::kNoRow;
                for (std::size_t i = 0; i < kids.size(); ++i)
                    if (kids[i] == cmd.arg(1)) { child = i; break; }
                if (child == hanabi::native_menu::kNoRow) {
                    cmd.fail(std::format("native_menu_walk {} {}: no such leaf", cmd.arg(0), cmd.arg(1)));
                    return;
                }
                plan_.push_back(124);
                const auto& off = row < open->child_disabled_rows.size() ? open->child_disabled_rows[row]
                                                                         : std::vector<bool>{};
                for (std::size_t i = 0; i < child; ++i)
                    if (i >= off.size() || !off[i]) plan_.push_back(125);
            }
            native_walk_queue() = std::move(plan_);
            tick_ = 0;
            cmd.consume();
        }
    }
};

struct HandleNativeMenuInjectCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        if (cmd.is("native_menu_expect")) {
            if (!cmd.has_args(1)) {
                cmd.fail("native_menu_expect requires <open|closed> [scope]");
                return;
            }
            if (cmd.arg(0) == "drained") {
                // No result left in the slot: after a pick was consumed, a
                // trailing `dismissed` for the same menu would sit here.
                if (!hanabi::native_menu::has_pending_result() &&
                    !hanabi::native_menu::busy()) {
                    cmd.consume();
                    return;
                }
                if (cmd.frames_alive < kGiveUpFrame) {
                    cmd.retry();
                    return;
                }
                cmd.fail("native_menu_expect drained: a result is still pending in the "
                         "adapter's slot (a trailing dismissal after a pick?)");
                return;
            }
            // `busy`: a generation is owned (queued / dispatched / shown);
            // `open`: AppKit has the menu ON SCREEN (menuWillOpen: fired, no
            // close yet) -- the only state a heartbeat bracket may read.
            // `closed`: not on screen (may still be busy for a turn).
            std::string scope;
            const hanabi::native_menu::Open* openState = nullptr;
            if (const ecs::AppComponent* app = app_component()) {
                if (app->nativeRowMenu.open()) {
                    scope = app->nativeRowMenu.scope;
                    openState = &app->nativeRowMenu;
                }
                if (scope.empty() && app->nativeMessageMenu.open()) {
                    scope = app->nativeMessageMenu.scope;
                    openState = &app->nativeMessageMenu;
                }
            }
            if (scope.empty())
                if (auto* strip = ecs::find_singleton<ecs::TabStripComponent>())
                    if (strip->nativeMenu.open()) {
                        scope = strip->nativeMenu.scope;
                        openState = &strip->nativeMenu;
                    }
            const bool wantsEnabledness = cmd.arg(0) == "disabled" || cmd.arg(0) == "enabled";
            if (cmd.arg(0) == "action" || cmd.arg(0) == "no_action" ||
                cmd.arg(0) == "order" || cmd.arg(0) == "last" ||
                cmd.arg(0).rfind("items=", 0) == 0 || wantsEnabledness) {
                const bool tracking = hanabi::native_menu::tracking() && openState != nullptr &&
                                      openState->generation == hanabi::native_menu::current_generation();
                bool ok = false;
                std::string got;
                if (tracking) {
                    if (wantsEnabledness) {
                        const std::string want = cmd.has_args(2) ? cmd.arg(1) : std::string();
                        const bool wantDisabled = cmd.arg(0) == "disabled";
                        for (std::size_t i = 0; i < openState->action_ids.size(); ++i) {
                            const std::string& id = openState->action_ids[i];
                            const bool dis = i < openState->disabled_rows.size() && openState->disabled_rows[i];
                            if (!got.empty()) got += ",";
                            got += (id.empty() ? "-" : id) + (dis ? "(disabled)" : "");
                            if (!want.empty() && id == want && dis == wantDisabled) ok = true;
                            if (i >= openState->child_action_ids.size()) continue;
                            const auto& kids = openState->child_action_ids[i];
                            const auto& off = i < openState->child_disabled_rows.size()
                                                  ? openState->child_disabled_rows[i]
                                                  : std::vector<bool>{};
                            for (std::size_t c = 0; c < kids.size(); ++c) {
                                const bool cdis = c < off.size() && off[c];
                                got += "/" + kids[c] + (cdis ? "(disabled)" : "");
                                if (!want.empty() && kids[c] == want && cdis == wantDisabled) ok = true;
                            }
                        }
                    } else if (cmd.arg(0) == "action" || cmd.arg(0) == "no_action") {
                        const bool wantAbsent = cmd.arg(0) == "no_action";
                        const std::string want = cmd.has_args(2) ? cmd.arg(1) : std::string();
                        bool present = false;
                        for (std::size_t i = 0; i < openState->action_ids.size(); ++i) {
                            const std::string& id = openState->action_ids[i];
                            if (!got.empty()) got += ",";
                            got += id.empty() ? "-" : id;
                            if (!want.empty() && id == want) present = true;
                            if (i < openState->child_action_ids.size())
                                for (const std::string& kid : openState->child_action_ids[i]) {
                                    got += "/" + kid;
                                    if (!want.empty() && kid == want) present = true;
                                }
                        }
                        ok = wantAbsent ? (!want.empty() && !present) : present;
                    } else if (cmd.arg(0) == "order" || cmd.arg(0) == "last") {
                        // Dividers carry no action id, so the rows a person
                        // can pick are the non-empty ones, in menu order.
                        std::vector<std::string> rows;
                        for (const std::string& id : openState->action_ids) {
                            if (!got.empty()) got += ",";
                            got += id.empty() ? "-" : id;
                            if (!id.empty()) rows.push_back(id);
                        }
                        if (cmd.arg(0) == "last") {
                            ok = cmd.args.size() == 2 && !rows.empty() &&
                                 rows.back() == cmd.arg(1);
                        } else if (cmd.args.size() >= 3) {
                            std::size_t at = 0;
                            ok = true;
                            for (std::size_t i = 1; i < cmd.args.size() && ok; ++i) {
                                while (at < rows.size() && rows[at] != cmd.args[i]) ++at;
                                if (at == rows.size()) ok = false;
                                else ++at;
                            }
                        }
                    } else {
                        const auto want = static_cast<std::size_t>(std::atoll(cmd.arg(0).c_str() + 6));
                        got = std::to_string(openState->action_ids.size());
                        ok = openState->action_ids.size() == want;
                    }
                }
                if (ok) {
                    cmd.consume();
                    return;
                }
                if (cmd.frames_alive < kGiveUpFrame) {
                    cmd.retry();
                    return;
                }
                cmd.fail(std::format(
                    "native_menu_expect {} {}: the open generation's frozen rows are [{}] (tracking={} scope='{}')",
                    cmd.arg(0), cmd.has_args(2) ? cmd.arg(1) : std::string(), got, tracking ? 1 : 0,
                    scope));
                return;
            }
            // `frames_driven>=N`: the adapter's heartbeat drove at least N app
            // frames while the current/last menu tracked -- the runtime proof
            // that rendering continued under AppKit's tracking loop.
            if (cmd.arg(0).rfind("frames_driven>=", 0) == 0) {
                const auto want = static_cast<std::uint64_t>(std::atoll(cmd.arg(0).c_str() + 15));
                const auto got = hanabi::native_menu::frames_while_tracking();
                if (got >= want) {
                    cmd.consume();
                    return;
                }
                if (cmd.frames_alive < kGiveUpFrame) {
                    cmd.retry();
                    return;
                }
                cmd.fail(std::format("native_menu_expect {}: the heartbeat drove {} frames while tracking",
                                     cmd.arg(0), got));
                return;
            }
            const bool scopeOk = cmd.args.size() < 2 || scope == cmd.arg(1);
            const std::string& want = cmd.arg(0);
            const bool isBusy = hanabi::native_menu::busy();
            const bool isOpen = hanabi::native_menu::tracking();  // ON SCREEN, per AppKit
            bool ok = false;
            if (want == "busy") ok = isBusy && scopeOk;
            else if (want == "idle") ok = !isBusy;
            else if (want == "open") ok = isOpen && scopeOk;
            else if (want == "closed") ok = !isOpen;
            else {
                cmd.fail("native_menu_expect requires <open|closed|busy|idle|drained> [scope]");
                return;
            }
            if (ok) {
                cmd.consume();
                return;
            }
            if (cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail(std::format("native_menu_expect: adapter is {}{} (scope '{}'), expected {}{}",
                                 isBusy ? "busy" : "idle", isOpen ? "+on-screen" : "", scope,
                                 want, cmd.args.size() >= 2 ? " for " + cmd.arg(1) : std::string()));
            return;
        }
        if (!cmd.is("native_menu_inject")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("native_menu_inject requires <row> [child] | dismiss");
            return;
        }
        const std::uint64_t gen = hanabi::native_menu::current_generation();
        if (gen == 0) {
            if (cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail("native_menu_inject: no native menu is queued or tracking");
            return;
        }
        hanabi::native_menu::Result r;
        r.generation = gen;
        const auto numeric = [](const std::string& a) {
            return !a.empty() && std::all_of(a.begin(), a.end(), [](unsigned char ch) { return std::isdigit(ch); });
        };
        if (cmd.arg(0) == "dismiss") {
            r.dismissed = true;
        } else if (numeric(cmd.arg(0))) {
            r.row = static_cast<std::size_t>(std::atoi(cmd.arg(0).c_str()));
            if (cmd.args.size() >= 2) r.child = static_cast<std::size_t>(std::atoi(cmd.arg(1).c_str()));
        } else {
            const hanabi::native_menu::Open* open = HandleNativeMenuWalkCommand::open_state();
            if (open == nullptr || open->generation != gen) {
                if (cmd.frames_alive < kGiveUpFrame) {
                    cmd.retry();
                    return;
                }
                cmd.fail("native_menu_inject: the open generation has no frozen rows to name");
                return;
            }
            for (std::size_t i = 0; i < open->action_ids.size(); ++i)
                if (open->action_ids[i] == cmd.arg(0)) { r.row = i; break; }
            if (r.row == hanabi::native_menu::kNoRow) {
                cmd.fail(std::format("native_menu_inject {}: no such row", cmd.arg(0)));
                return;
            }
            if (cmd.args.size() >= 2) {
                const auto& kids = r.row < open->child_action_ids.size() ? open->child_action_ids[r.row]
                                                                         : std::vector<std::string>{};
                for (std::size_t i = 0; i < kids.size(); ++i)
                    if (kids[i] == cmd.arg(1)) { r.child = i; break; }
                if (r.child == hanabi::native_menu::kNoRow) {
                    cmd.fail(std::format("native_menu_inject {} {}: no such leaf", cmd.arg(0), cmd.arg(1)));
                    return;
                }
            }
        }
        hanabi::native_menu::inject_result_for_test(r);
        cmd.consume();
    }
};

struct HandleSnoozePromptInjectCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    static constexpr int kGiveUpFrame = afterhours::testing::PendingE2ECommand::MAX_FRAMES;
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        if (cmd.is("snooze_prompt_expect")) {
            if (!cmd.has_args(1)) {
                cmd.fail("snooze_prompt_expect requires <queued|idle>");
                return;
            }
            const bool queued = hanabi::native_snooze_prompt::busy();
            const bool want = cmd.arg(0) == "queued";
            if (queued == want) {
                cmd.consume();
                return;
            }
            if (cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail(std::format("snooze_prompt_expect: the prompt is {}, expected {}",
                                 queued ? "queued" : "idle", cmd.arg(0)));
            return;
        }
        if (cmd.is("snooze_prompt_hold")) {
            if (!cmd.has_args(1) || (cmd.arg(0) != "on" && cmd.arg(0) != "off")) {
                cmd.fail("snooze_prompt_hold requires <on|off>");
                return;
            }
            const ecs::AppComponent* app = app_component();
            const std::string backend = app ? app->backend_label : std::string("none");
            if (!hanabi::native_snooze_prompt::hold_admitted(hanabi_native_has_window(), native_mode_on(),
                                                             backend)) {
                cmd.fail(std::format(
                    "snooze_prompt_hold: only under native_mode on with the mock backend "
                    "(window={}, native_mode={}, backend='{}'); the hold state is unchanged",
                    hanabi_native_has_window() ? "yes" : "no", native_mode_on() ? "on" : "off", backend));
                return;
            }
            if (cmd.arg(0) == "on" && hanabi::native_snooze_prompt::busy()) {
                cmd.fail("snooze_prompt_hold on: a prompt is already queued or showing; hold before the request");
                return;
            }
            hanabi::native_snooze_prompt::set_dispatch_hold_for_test(cmd.arg(0) == "on");
            cmd.consume();
            return;
        }
        if (!cmd.is("snooze_prompt_inject")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("snooze_prompt_inject requires <set <until_unix_sec>|cancel|quiet|refused>");
            return;
        }
        {
            const ecs::AppComponent* app = app_component();
            const std::string backend = app ? app->backend_label : std::string("none");
            if (backend != "mock") {
                cmd.fail(std::format("snooze_prompt_inject refuses a '{}' backend: only the offline mock", backend));
                return;
            }
        }
        const std::uint64_t gen = hanabi::native_snooze_prompt::current_generation();
        if (gen == 0) {
            if (cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail("snooze_prompt_inject: no prompt is queued");
            return;
        }
        hanabi::native_snooze_prompt::Result r;
        r.generation = gen;
        r.submitted_at_unix_sec = capture_clock::inbox_now();
        const std::string& kind = cmd.arg(0);
        if (kind == "set") {
            if (!cmd.has_args(2)) {
                cmd.fail("snooze_prompt_inject set requires <until_unix_sec>");
                return;
            }
            r.kind = hanabi::native_snooze_prompt::Result::Kind::Set;
            r.until_unix_sec = std::atoll(cmd.arg(1).c_str());
        } else if (kind == "cancel") {
            r.kind = hanabi::native_snooze_prompt::Result::Kind::Cancelled;
        } else if (kind == "quiet") {
            r.kind = hanabi::native_snooze_prompt::Result::Kind::Quiet;
        } else if (kind == "refused") {
            r.kind = hanabi::native_snooze_prompt::Result::Kind::Refused;
        } else {
            cmd.fail("snooze_prompt_inject: unknown kind '" + kind + "'");
            return;
        }
        hanabi::native_snooze_prompt::inject_result_for_test(r);
        cmd.consume();
    }
};

struct HandleSnoozeStoreExpectCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("snooze_store_expect")) return;
        const std::size_t n = cmd.args.size();
        const bool absent_shape = n == 3 && cmd.arg(1) == "absent";
        const bool confirmed_shape = n == 4 && cmd.arg(1) == "confirmed";
        if (!absent_shape && !confirmed_shape) {
            cmd.fail("snooze_store_expect requires <session id> absent <epoch> | "
                     "<session id> confirmed <until_unix_sec> <epoch>");
            return;
        }
        const auto want = hanabi::snooze_store_expect::parse(
            cmd.arg(0), cmd.arg(1), confirmed_shape ? cmd.arg(2) : std::string(),
            confirmed_shape ? cmd.arg(3) : cmd.arg(2));
        if (!want) {
            cmd.fail("snooze_store_expect: <until_unix_sec> and <epoch> must be whole numbers");
            return;
        }
        const ecs::AppComponent* app = app_component();
        const std::string backend = app ? app->backend_label : std::string("none");
        if (backend != "mock") {
            cmd.fail(std::format("snooze_store_expect refuses a '{}' backend: only the offline mock", backend));
            return;
        }
        const auto have = hanabi::snooze_store_expect::observe(app->inbox, app->snooze_available(),
                                                               want->session_id);
        if (hanabi::snooze_store_expect::satisfied(*want, have)) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("snooze_store_expect {}: wanted {} at epoch {}, have {}", want->session_id,
                             want->absent ? std::string("absent")
                                          : "confirmed until " + std::to_string(want->until_unix_sec),
                             want->epoch, hanabi::snooze_store_expect::describe(have)));
    }
};

struct HandleExpectContentSizeCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_content_size")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_content_size requires w h");
            return;
        }
        float w = 0, h = 0;
        hanabi_native_content_size(&w, &h);
        const int ww = static_cast<int>(w + 0.5f), hh = static_cast<int>(h + 0.5f);
        if (ww == std::atoi(cmd.arg(0).c_str()) && hh == std::atoi(cmd.arg(1).c_str())) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("expect_content_size: window content is {}x{}, not {}x{}",
                             ww, hh, cmd.arg(0), cmd.arg(1)));
    }
};

// Sizes and presented drawables for the windowed smoke script
// (scripts/windowed_smoke_gate.sh). A zoom lands wherever the screen says, so
// a script can't name the size it should reach -- it notes the size it has and
// then requires the window to have moved by a real margin, which is what stops
// a double-click that quietly did nothing from reading as a zoom that worked.
//
// The presented count comes from the resize drive's drawable probe, not from
// frames the app rendered: a rendered frame is a hope, and the defect this
// gate exists for lived entirely in what the window server and Metal did with
// the frame afterwards. Backdrop installs ride along so a window that
// presented a still field for six seconds can't pass as lava running.
extern "C" unsigned metal_nested_frames_refused(void);

inline std::map<std::string, std::pair<int, int>>& noted_content_sizes() {
    static std::map<std::string, std::pair<int, int>> sizes;
    return sizes;
}
inline std::map<std::string, std::pair<float, float>>& noted_window_origins() {
    static std::map<std::string, std::pair<float, float>> origins;
    return origins;
}

struct WindowedSmokeState {
    bool begun = false;
    std::chrono::steady_clock::time_point at{};
    std::size_t presented = 0;
    unsigned long long backdrop = 0;
};
inline WindowedSmokeState& windowed_smoke_state() {
    static WindowedSmokeState state;
    return state;
}
inline unsigned long long windowed_smoke_backdrop_installs() {
    const auto it = hanabi::prof::table().find("smoke.installed");
    return it == hanabi::prof::table().end() ? 0 : it->second.calls;
}

struct HandleWindowedSmokeCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        const bool begin = cmd.is("windowed_smoke_begin");
        const bool note = cmd.is("note_content_size");
        const bool changed = cmd.is("expect_content_size_changed");
        const bool expect = cmd.is("windowed_smoke_expect");
        const bool noteOrigin = cmd.is("note_window_origin");
        const bool moved = cmd.is("expect_window_moved");
        if (!begin && !note && !changed && !expect && !noteOrigin && !moved) return;
        if (!hanabi_native_has_window()) {
            cmd.fail("the windowed smoke commands need a real window: this run "
                     "is headless, and a headless pass would prove nothing "
                     "about the passes they measure");
            return;
        }
        if (begin) {
            if (!hanabi::prof::enabled()) {
                cmd.fail("windowed_smoke_begin needs HANABI_PROF=1: without it "
                         "the backdrop counter reads zero however hard the "
                         "field worked");
                return;
            }
            hanabi::resize_drive::presented_probe_install();
            WindowedSmokeState& state = windowed_smoke_state();
            state = {true, std::chrono::steady_clock::now(),
                     hanabi::resize_drive::presented_ms().size(),
                     windowed_smoke_backdrop_installs()};
            noted_content_sizes().clear();
            cmd.consume();
            return;
        }
        if (noteOrigin || moved) {
            if (!cmd.has_args(1)) {
                cmd.fail("note_window_origin/expect_window_moved require a label");
                return;
            }
            float x = 0, y = 0;
            hanabi_native_window_origin(&x, &y);
            if (noteOrigin) {
                noted_window_origins()[cmd.arg(0)] = {x, y};
                std::printf("[window-drag] origin %s=%.0f,%.0f\n", cmd.arg(0).c_str(), x, y);
                std::fflush(stdout);
                cmd.consume();
                return;
            }
            const auto it = noted_window_origins().find(cmd.arg(0));
            if (it == noted_window_origins().end()) {
                cmd.fail(std::format("expect_window_moved: no origin noted as '{}'", cmd.arg(0)));
                return;
            }
            const float margin = cmd.has_args(2) ? std::strtof(cmd.arg(1).c_str(), nullptr) : 30.0f;
            const float dx = x - it->second.first, dy = y - it->second.second;
            std::printf("[window-drag] %s moved %.0f,%.0f (origin %.0f,%.0f)\n",
                        cmd.arg(0).c_str(), dx, dy, x, y);
            std::fflush(stdout);
            if (std::abs(dx) >= margin || std::abs(dy) >= margin) cmd.consume();
            else cmd.fail(std::format("expect_window_moved {}: origin moved {:.0f},{:.0f}, not {} points", cmd.arg(0), dx, dy, margin));
            return;
        }
        if (note || changed) {
            if (!cmd.has_args(1)) {
                cmd.fail("note_content_size/expect_content_size_changed require a label");
                return;
            }
            float w = 0, h = 0;
            hanabi_native_content_size(&w, &h);
            const int ww = static_cast<int>(w + 0.5f), hh = static_cast<int>(h + 0.5f);
            if (note) {
                noted_content_sizes()[cmd.arg(0)] = {ww, hh};
                std::printf("[windowed-smoke] size %s=%dx%d\n", cmd.arg(0).c_str(), ww, hh);
                std::fflush(stdout);
                cmd.consume();
                return;
            }
            const auto it = noted_content_sizes().find(cmd.arg(0));
            if (it == noted_content_sizes().end()) {
                cmd.fail(std::format("expect_content_size_changed: no size noted as '{}'",
                                     cmd.arg(0)));
                return;
            }
            const int margin = cmd.has_args(2) ? std::max(1, std::atoi(cmd.arg(1).c_str())) : 40;
            if (std::abs(ww - it->second.first) >= margin ||
                std::abs(hh - it->second.second) >= margin) {
                std::printf("[windowed-smoke] moved %s %dx%d -> %dx%d\n",
                            cmd.arg(0).c_str(), it->second.first, it->second.second, ww, hh);
                std::fflush(stdout);
                cmd.consume();
                return;
            }
            if (cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail(std::format(
                "expect_content_size_changed {}: the window is {}x{}, noted at {}x{} "
                "-- it never moved by {} points, so whatever was supposed to resize "
                "it didn't",
                cmd.arg(0), ww, hh, it->second.first, it->second.second, margin));
            return;
        }
        // windowed_smoke_expect
        WindowedSmokeState& state = windowed_smoke_state();
        if (!state.begun) {
            cmd.fail("windowed_smoke_expect without windowed_smoke_begin");
            return;
        }
        if (!cmd.has_args(3)) {
            cmd.fail("windowed_smoke_expect requires seconds presented backdrop_installs");
            return;
        }
        const double want_seconds = std::atof(cmd.arg(0).c_str());
        const auto want_presented = static_cast<std::size_t>(std::atoi(cmd.arg(1).c_str()));
        const auto want_backdrop =
            static_cast<unsigned long long>(std::atoll(cmd.arg(2).c_str()));
        // Let the drawables already handed over reach the screen.
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        const double elapsed = std::chrono::duration<double>(
                                   std::chrono::steady_clock::now() - state.at)
                                   .count();
        const std::size_t presented_all = hanabi::resize_drive::presented_ms().size();
        const std::size_t presented =
            presented_all > state.presented ? presented_all - state.presented : 0;
        const unsigned long long backdrop =
            windowed_smoke_backdrop_installs() - state.backdrop;
        float w = 0, h = 0;
        hanabi_native_content_size(&w, &h);
        std::printf("[windowed-smoke] SUMMARY wall=%.3f presented=%zu "
                    "presented_fps=%.2f backdrop_installed=%llu "
                    "nested_frames_refused=%u final=%dx%d\n",
                    elapsed, presented,
                    elapsed > 0 ? static_cast<double>(presented) / elapsed : 0.0,
                    backdrop, metal_nested_frames_refused(),
                    static_cast<int>(w + 0.5f), static_cast<int>(h + 0.5f));
        std::fflush(stdout);
        if (elapsed < want_seconds || presented < want_presented ||
            backdrop < want_backdrop) {
            cmd.fail(std::format(
                "windowed_smoke_expect: {:.3f}s, {} presented drawables and {} "
                "backdrop installs, wanted at least {:.1f}s, {} and {} -- the "
                "window wasn't really running",
                elapsed, presented, backdrop, want_seconds, want_presented,
                want_backdrop));
            return;
        }
        cmd.consume();
    }
};

struct HandleExpectResizesAppliedCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_resizes_applied")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_resizes_applied requires a count");
            return;
        }
        const int want = cmd.arg_as<int>(0);
        const int got = static_cast<int>(hanabi::gfx::applied_resize_count());
        if (got == want) {
            cmd.consume();
            return;
        }
        cmd.fail(std::format(
            "expected {} resize(s) applied at a frame boundary, saw {}", want,
            got));
    }
};

inline bool latency_target_present(hanabi::latency::Outcome outcome,
                                   const std::string& target) {
    using hanabi::latency::Outcome;
    if (outcome == Outcome::UiAppears || outcome == Outcome::UiDisappears) {
        // Rendered, not clickable: find_component_center requires a visible
        // clipped centre now, and a row below a scroll fold has appeared
        // without having one.
        for (const auto& handle :
             afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
            if (!handle || !handle->has<afterhours::ui::UIComponentDebug>() ||
                !handle->has<afterhours::ui::UIComponent>())
                continue;
            if (handle->get<afterhours::ui::UIComponentDebug>().name() == target &&
                handle->get<afterhours::ui::UIComponent>().was_rendered_to_screen)
                return true;
        }
        return false;
    }
    if (outcome == Outcome::TextAppears || outcome == Outcome::TextDisappears)
        return afterhours::testing::VisibleTextRegistry::instance().contains(
            target);
    auto* ctx = afterhours::EntityHelper::get_singleton_cmp<
        afterhours::ui::UIContext<InputAction>>();
    if (ctx == nullptr) return false;
    if (outcome == Outcome::PressHeld || outcome == Outcome::HoverHeld) {
        afterhours::EntityID want = outcome == Outcome::PressHeld
                                        ? ctx->active_id
                                        : ctx->hot_id;
        const bool pointerHeld =
            outcome == Outcome::HoverHeld ||
            (ctx->mouse.left_down && want != ctx->ROOT);
        if (outcome == Outcome::PressHeld && !pointerHeld)
            want = hanabi::control::keyboard_pressed_id();
        if (want == ctx->ROOT || want == -1) return false;
        auto opt = afterhours::ui::UICollectionHolder::getEntityForID(want);
        if (!opt.valid()) return false;
        const afterhours::Entity& held = opt.asE();
        return held.has<afterhours::ui::UIComponentDebug>() &&
               held.get<afterhours::ui::UIComponentDebug>().name() == target;
    }
    for (const auto& handle :
         afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
        if (!handle) continue;
        const afterhours::Entity& entity = *handle;
        if (!entity.has<afterhours::ui::UIComponentDebug>()) continue;
        if (entity.get<afterhours::ui::UIComponentDebug>().name() != target)
            continue;
        const auto id = entity.get<afterhours::ui::UIComponent>().id;
        if (ctx->has_focus(id) || ctx->contains_in_subtree(id, ctx->focus_id))
            return true;
    }
    return false;
}

inline bool latency_outcome_reached(const hanabi::latency::Watch& watch) {
    return latency_target_present(watch.outcome, watch.target) ==
           hanabi::latency::expects_present(watch.outcome);
}

inline bool latency_input_command(std::string_view name) {
    static constexpr std::string_view inputs[] = {
        "click",          "click_ui",
        "click_text",     "click_button",
        "double_click",   "double_click_ui",
        "double_click_word",
        "triple_click",   "right_click",
        "right_click_ui", "right_click_text",
        "middle_click",   "key",
        "type",           "scroll_wheel",
        "scroll_trackpad",
        "focus_ui",       "toggle_checkbox",
        "drag",           "drag_to",
        "mouse_down",     "mouse_up",
        "mouse_move",     "hover_ui",
        "mouse_down_ui",  "focus_ui",
        "select_all",     "action",
        "click_top_ui",   "hover_top_ui",
        "mouse_down_top_ui",
        "click_link",     "resize",
        "enter",          "tab",
        "escape",
    };
    return std::find(std::begin(inputs), std::end(inputs), name) !=
           std::end(inputs);
}

inline int latency_input_effect_lag(std::string_view name) {
    return name == "key" || name == "enter" || name == "escape" || name == "tab"
               ? 1
               : 0;
}

inline void stamp_queued_latency_event() {
    if (hanabi::latency::active() == nullptr ||
        hanabi::latency::active()->phase !=
            hanabi::latency::Phase::AwaitingEvent)
        return;
    // The runner merges a dispatched command straight away now, so it is
    // in the collection rather than in temp when this runs.
    for (const auto& handle : afterhours::EntityHelper::get_entities()) {
        if (!handle || !handle->has<afterhours::testing::PendingE2ECommand>())
            continue;
        const auto& cmd = handle->get<afterhours::testing::PendingE2ECommand>();
        // A lookup command waits for a render checkpoint before it injects
        // anything; that frame is the harness's, not the app's, so the event
        // stamps when the checkpoint clears.
        static constexpr std::string_view checkpointed[] = {
            "click_ui", "right_click_ui", "right_click_text", "click_text",
            "focus_ui", "toggle_checkbox"};
        if (std::find(std::begin(checkpointed), std::end(checkpointed),
                      cmd.name) != std::end(checkpointed) &&
            cmd.seen_render >= 0 &&
            cmd.seen_render == static_cast<long long>(
                                   afterhours::testing::VisibleTextRegistry::
                                       instance()
                                           .generation()))
            continue;
        if (!cmd.is_consumed() && latency_input_command(cmd.name)) {
            (void) hanabi::latency::event_queued();
            return;
        }
    }
}

struct DelayedLatencyInput {
    std::string command;
    int frames_left = 0;
};

inline std::unordered_map<afterhours::EntityID, DelayedLatencyInput>&
delayed_latency_inputs() {
    static std::unordered_map<afterhours::EntityID, DelayedLatencyInput> value;
    return value;
}

inline int latency_app_delay_frames() {
    static const int value = [] {
        const char* raw = std::getenv("HANABI_LATENCY_APP_DELAY_FRAMES");
        if (raw == nullptr || *raw == '\0') return 0;
        return std::clamp(std::atoi(raw), 0, 20);
    }();
    return value;
}

struct LatencyInputEventSystem
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void once(float) override {
        afterhours::EntityHelper::merge_entity_arrays();
    }

    void for_each_with(afterhours::Entity& entity,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        auto delayed = delayed_latency_inputs().find(entity.id);
        if (delayed != delayed_latency_inputs().end()) {
            if (delayed->second.frames_left > 0) {
                --delayed->second.frames_left;
                cmd.retry();
                return;
            }
            const std::string command = delayed->second.command;
            cmd.name = command;
            cmd.reset_retry();
            delayed_latency_inputs().erase(delayed);
            hanabi::latency::input_delivered(latency_input_effect_lag(command));
            return;
        }
        if (!latency_input_command(cmd.name) ||
            !hanabi::latency::awaiting_delivery())
            return;
        const int delay = latency_app_delay_frames();
        if (delay == 0) {
            hanabi::latency::input_delivered(
                latency_input_effect_lag(cmd.name));
            return;
        }
        delayed_latency_inputs()[entity.id] = {cmd.name, delay - 1};
        cmd.name = "__hanabi_latency_delayed_input";
        cmd.retry();
    }
};


// perf_begin <label> / perf_end: the click sweep's window (util/
// click_sweep.h). Every whole step between them prints one line; the
// script asserts the outcome after perf_end, so an assertion's own frames
// never pad the window and a click that did nothing still fails.
struct HandlePerfWindowCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        if (cmd.is("perf_begin")) {
            if (!cmd.has_args(1)) {
                cmd.fail("perf_begin requires <label>");
                return;
            }
            hanabi::click_sweep::arm(cmd.arg(0));
            cmd.consume();
        } else if (cmd.is("perf_end")) {
            hanabi::click_sweep::disarm();
            cmd.consume();
        }
    }
};

// Registered after every command handler and before the app's systems, so
// its mark is where the harness stops and the app starts.
struct ClickSweepBoundarySystem : afterhours::System<> {
    void once(float) override { hanabi::click_sweep::boundary(); }
};

struct HandleWatchInkCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("watch_ink")) return;
        if (!cmd.has_args(3)) {
            cmd.fail(
                "watch_ink requires <label> "
                "<ui|ui_gone|text|text_gone|focus|blur|press|hover> <target>");
            return;
        }
        const std::string label = cmd.arg(0);
        const std::string kind = cmd.arg(1);
        std::string target;
        for (std::size_t i = 2; i < cmd.args.size(); ++i) {
            if (!target.empty()) target += ' ';
            target += cmd.args[i];
        }
        if (target.size() >= 2 && target.front() == '"' && target.back() == '"')
            target = target.substr(1, target.size() - 2);

        using hanabi::latency::Outcome;
        std::optional<Outcome> outcome;
        if (kind == "ui")
            outcome = Outcome::UiAppears;
        else if (kind == "ui_gone")
            outcome = Outcome::UiDisappears;
        else if (kind == "text")
            outcome = Outcome::TextAppears;
        else if (kind == "text_gone")
            outcome = Outcome::TextDisappears;
        else if (kind == "focus")
            outcome = Outcome::FocusGained;
        else if (kind == "blur")
            outcome = Outcome::FocusLost;
        else if (kind == "press")
            outcome = Outcome::PressHeld;
        else if (kind == "hover")
            outcome = Outcome::HoverHeld;
        if (!outcome.has_value()) {
            cmd.fail(std::format("watch_ink: unknown outcome '{}'", kind));
            return;
        }

        const bool present = latency_target_present(*outcome, target);
        if (auto error =
                hanabi::latency::arm(label, *outcome, target, present)) {
            cmd.fail(std::format("watch_ink {}: {}", label, *error));
            return;
        }
        cmd.consume();
    }
};

struct HandleExpectLatencyCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_latency")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_latency requires <label> <max_frames>");
            return;
        }
        const std::string label = cmd.arg(0);
        const int budget = cmd.arg_as<int>(1);
        hanabi::latency::Watch* watch = hanabi::latency::find(label);
        if (watch == nullptr) {
            cmd.fail(std::format("expect_latency {}: no such arm", label));
            return;
        }
        if (watch->phase != hanabi::latency::Phase::Settled ||
            !watch->reading.has_value()) {
            cmd.fail(std::format("expect_latency {}: {} ('{}')", label,
                                 hanabi::latency::unresolved_reason(*watch),
                                 watch->target));
            return;
        }
        const auto reading = *watch->reading;
        std::fprintf(stderr,
                     "[latency] %s event_to_ink_us=%llu frames=%ld changed=%d "
                     "ink_gained=%d ink_lost=%d "
                     "required_ink=%d ink_before=%d ink_after=%d probe_us=%llu "
                     "budget_frames=%d\n",
                     label.c_str(),
                     static_cast<unsigned long long>(reading.event_to_ink_us),
                     reading.frames, reading.changed, reading.ink_gained,
                     reading.ink_lost, reading.required_ink, reading.ink_before,
                     reading.ink_after,
                     static_cast<unsigned long long>(reading.probe_us), budget);
        hanabi::latency::mark_reported(*watch);
        if (reading.frames > budget) {
            cmd.fail(
                std::format("expect_latency {}: {} frames from event timestamp "
                            "to first ink, budget {}",
                            label, reading.frames, budget));
            return;
        }
        cmd.consume();
    }
};

struct HandleHoverUICommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("hover_ui")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("hover_ui requires <name>");
            return;
        }
        const std::string name = cmd.arg(0);
        auto center =
            afterhours::testing::ui_commands::find_component_center<InputAction>(
                name);
        if (!center.has_value()) {
            if (cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail(std::format("hover_ui: no widget named '{}'", name));
            return;
        }
        afterhours::testing::platform_input::set_mouse_position(center->x,
                                                                center->y);
        cmd.consume();
    }
};

inline bool text_entry(const afterhours::Entity& e) {
    return e.has<afterhours::text_input::HasTextInputState>() ||
           e.has<afterhours::text_input::HasTextAreaState>();
}

inline bool text_entry_parent(const afterhours::ui::UIComponent& uic) {
    auto opt = afterhours::ui::UICollectionHolder::getEntityForID(uic.parent);
    return opt.valid() && text_entry(opt.asE());
}

inline std::vector<std::string> rejoin_quoted(
    const std::vector<std::string>& raw) {
    return raw;
}

struct HandleA11yPressCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("a11y_press")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("a11y_press requires <name>");
            return;
        }
        const std::string name = rejoin_quoted(cmd.args)[0];
        if (native_a11y_perform_press(name.c_str()) == 0) {
            if (cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail(std::format(
                "a11y_press: '{}' refused the platform press action "
                "({} elements published)",
                name, native_a11y_published_count()));
            return;
        }
        std::printf("[a11y] pressed %s through the platform action\n",
                    name.c_str());
        cmd.consume();
    }
};

struct HandleExpectA11yPressRefusedCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_a11y_press_refused")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_a11y_press_refused requires <name>");
            return;
        }
        const std::string name = rejoin_quoted(cmd.args)[0];
        char spoken[512] = {};
        native_a11y_describe(name.c_str(), spoken, sizeof(spoken));
        if (spoken[0] == '\0') {
            if (cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail(std::format(
                "expect_a11y_press_refused: '{}' is not published", name));
            return;
        }
        if (native_a11y_perform_press(name.c_str()) != 0) {
            cmd.fail(std::format(
                "expect_a11y_press_refused: '{}' ACCEPTED the platform press "
                "action; a disabled control must advertise none",
                name));
            return;
        }
        std::printf("[a11y] %s refused the platform press\n", name.c_str());
        cmd.consume();
    }
};

// The inverse of expect_a11y: the name must NOT be published. Settles only
// after the same give-up window, so a mark that is about to appear cannot
// pass by being early.
struct HandleExpectNoA11yCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_no_a11y")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_no_a11y requires <name>");
            return;
        }
        const std::string name = rejoin_quoted(cmd.args)[0];
        char spoken[512] = {};
        native_a11y_describe(name.c_str(), spoken, sizeof(spoken));
        if (spoken[0] != '\0') {
            cmd.fail(std::format(
                "expect_no_a11y: '{}' is published to the platform "
                "accessibility tree as '{}'",
                name, spoken));
            return;
        }
        std::printf("[a11y] %s is not published\n", name.c_str());
        cmd.consume();
    }
};

struct HandleExpectA11yCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_a11y")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_a11y requires <name> [<prop>=<value> ...]");
            return;
        }
        const std::vector<std::string>& args = cmd.args;
        const std::string name = args[0];
        char spoken[512] = {};
        native_a11y_describe(name.c_str(), spoken, sizeof(spoken));
        if (spoken[0] == '\0') {
            if (cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail(std::format(
                "expect_a11y: '{}' is not published to the platform "
                "accessibility tree ({} elements are)",
                name, native_a11y_published_count()));
            return;
        }
        for (std::size_t i = 1; i < args.size(); ++i) {
            const std::string& arg = args[i];
            const auto eq = arg.find('=');
            if (eq == std::string::npos) {
                cmd.fail(std::format("expect_a11y: '{}' is not prop=value",
                                     arg));
                return;
            }
            const std::string prop = arg.substr(0, eq);
            const std::string want = arg.substr(eq + 1);
            char got[512] = {};
            if (prop == "role") {
                native_a11y_role_of(name.c_str(), got, sizeof(got));
            } else if (prop == "parent") {
                native_a11y_parent_of(name.c_str(), got, sizeof(got));
            } else if (prop == "children") {
                std::snprintf(got, sizeof(got), "%zu",
                              native_a11y_child_count(name.c_str()));
            } else if (prop == "says") {
                std::snprintf(got, sizeof(got), "%s", spoken);
            } else {
                cmd.fail(std::format("expect_a11y: unknown property '{}'",
                                     prop));
                return;
            }
            if (want != got) {
                cmd.fail(std::format(
                    "expect_a11y '{}': {}='{}' but the platform says '{}'",
                    name, prop, want, got));
                return;
            }
        }
        std::printf("[a11y] %s: %s\n", name.c_str(), spoken);
        cmd.consume();
    }
};

struct HandleExpectChildrenInsideCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_children_inside")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_children_inside requires <name>");
            return;
        }
        const std::string name = cmd.arg(0);

        const afterhours::ui::UIComponent* root = nullptr;
        for (const auto& e :
             afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
            if (!e || !e->has<afterhours::ui::UIComponentDebug>()) continue;
            if (e->get<afterhours::ui::UIComponentDebug>().name() != name)
                continue;
            if (!e->has<afterhours::ui::UIComponent>()) continue;
            const auto& uic = e->get<afterhours::ui::UIComponent>();
            if (!uic.was_rendered_to_screen) continue;
            root = &uic;
            break;
        }
        if (root == nullptr) {
            if (cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail(std::format(
                "expect_children_inside: no rendered widget named '{}'", name));
            return;
        }

        const auto box = root->rect();
        std::vector<std::string> escaped;
        int checked = 0;
        walk(*root, box, escaped, checked);
        if (checked == 0) {
            cmd.fail(std::format(
                "expect_children_inside: '{}' has no rendered children", name));
            return;
        }
        if (!escaped.empty()) {
            std::string joined;
            for (const std::string& one : escaped) {
                if (!joined.empty()) joined += ", ";
                joined += one;
            }
            cmd.fail(std::format(
                "expect_children_inside: {} of {} descendants of '{}' paint "
                "outside it: {}",
                escaped.size(), checked, name, joined));
            return;
        }
        std::printf("[children-inside] %d descendants of %s all within\n",
                    checked, name.c_str());
        cmd.consume();
    }

   private:
    static void walk(const afterhours::ui::UIComponent& parent,
                     const RectangleType& box,
                     std::vector<std::string>& escaped, int& checked) {
        for (afterhours::EntityID childId : parent.children) {
            auto opt = afterhours::ui::UICollectionHolder::getEntityForID(childId);
            if (!opt.valid()) continue;
            const auto& child = opt.asE();
            if (!child.has<afterhours::ui::UIComponent>()) continue;
            const auto& uic = child.get<afterhours::ui::UIComponent>();
            if (!uic.was_rendered_to_screen || uic.should_hide) continue;
            const auto r = uic.rect();
            if (r.width > 0.0f && r.height > 0.0f) {
                ++checked;
                const bool inside = r.x >= box.x - 0.5f && r.y >= box.y - 0.5f &&
                                    r.x + r.width <= box.x + box.width + 0.5f &&
                                    r.y + r.height <= box.y + box.height + 0.5f;
                if (!inside) {
                    const std::string cname =
                        child.has<afterhours::ui::UIComponentDebug>()
                            ? child.get<afterhours::ui::UIComponentDebug>().name()
                            : std::string("<unnamed>");
                    escaped.push_back(std::format("{} [{},{} {}x{}]", cname,
                                                  r.x, r.y, r.width, r.height));
                }
            }
            walk(uic, box, escaped, checked);
        }
    }
};

struct HandleMouseDownUICommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("mouse_down_ui")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("mouse_down_ui requires <name>");
            return;
        }
        const std::string name = cmd.arg(0);
        auto center =
            afterhours::testing::ui_commands::find_component_center<InputAction>(
                name);
        if (!center.has_value()) {
            if (cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail(std::format("mouse_down_ui: no widget named '{}'", name));
            return;
        }
        afterhours::testing::platform_input::set_mouse_position(center->x,
                                                                center->y);
        auto& m = afterhours::testing::input_injector::detail::mouse;
        m.left_down = true;
        m.just_pressed = true;
        m.press_frames = 0;
        m.auto_release = false;
        m.active = true;
        cmd.consume();
    }
};

struct HandleExpectHitTargetsCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_hit_targets")) return;
        std::vector<std::string> allowed;
        bool requireText = false;
        for (const auto& a : cmd.args) {
            if (a == "with_text") {
                requireText = true;
                continue;
            }
            allowed.push_back(a);
        }

        std::vector<std::string> undersized;
        int checked = 0;
        int textSurfaces = 0;
        for (const auto& e :
             afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
            if (!e) continue;
            if (!e->has<afterhours::ui::HasClickListener>()) continue;
            if (!e->has<afterhours::ui::UIComponent>()) continue;
            const auto& uic = e->get<afterhours::ui::UIComponent>();
            if (!uic.was_rendered_to_screen) continue;
            const auto r = uic.rect();
            if (r.width <= 0.0f || r.height <= 0.0f) continue;
            if (hanabi::control::is_text_surface(*e) ||
                text_entry(*e) || text_entry_parent(uic)) {
                ++textSurfaces;
                continue;
            }
            const std::string name =
                e->has<afterhours::ui::UIComponentDebug>()
                    ? e->get<afterhours::ui::UIComponentDebug>().name()
                    : std::string("<unnamed>");
            if (std::find(allowed.begin(), allowed.end(), name) !=
                allowed.end())
                continue;
            ++checked;
            if (hanabi::control::meets_hit_target(r.width, r.height)) continue;
            undersized.push_back(std::format("{} {}x{}", name, r.width,
                                             r.height));
        }
        if (checked == 0) {
            cmd.fail("expect_hit_targets found no clickable widget to measure");
            return;
        }
        if (requireText && textSurfaces == 0) {
            cmd.fail(
                "expect_hit_targets with_text classified no text surface; the "
                "split between controls and selectable text is not live");
            return;
        }
        if (!undersized.empty()) {
            std::string joined;
            for (const auto& u : undersized) {
                if (!joined.empty()) joined += ", ";
                joined += u;
            }
            cmd.fail(std::format(
                "expect_hit_targets: {} of {} clickable widgets are under {}pt: {}",
                undersized.size(), checked, hanabi::control::kHitFloor,
                joined));
            return;
        }
        std::printf(
            "[hit-targets] %d controls all >= %.0fpt, %d text surfaces "
            "classified out\n",
            checked, hanabi::control::kHitFloor, textSurfaces);
        cmd.consume();
    }
};

struct HandleExpectTooltipsCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_tooltips")) return;
        const std::vector<std::string> allowed = cmd.args;

        std::vector<std::string> silent;
        int checked = 0;
        for (const auto& e :
             afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
            if (!e) continue;
            if (!e->has<afterhours::ui::HasClickListener>()) continue;
            if (!e->has<afterhours::ui::UIComponent>()) continue;
            const auto& uic = e->get<afterhours::ui::UIComponent>();
            if (!uic.was_rendered_to_screen) continue;
            const auto r = uic.rect();
            if (r.width <= 0.0f || r.height <= 0.0f) continue;
            if (hanabi::control::is_text_surface(*e) || text_entry(*e) ||
                text_entry_parent(uic))
                continue;
            if (ecs::control_says_words(*e)) continue;
            const std::string name =
                e->has<afterhours::ui::UIComponentDebug>()
                    ? e->get<afterhours::ui::UIComponentDebug>().name()
                    : std::string("<unnamed>");
            if (std::find(allowed.begin(), allowed.end(), name) !=
                allowed.end())
                continue;
            ++checked;
            if (!ecs::tooltip_text_for(name, *e).empty()) continue;
            silent.push_back(name);
        }
        if (checked == 0) {
            cmd.fail("expect_tooltips found no wordless control to check");
            return;
        }
        if (!silent.empty()) {
            std::string joined;
            for (const std::string& s : silent) {
                if (!joined.empty()) joined += ", ";
                joined += s;
            }
            cmd.fail(std::format(
                "expect_tooltips: {} of {} wordless controls say nothing on "
                "hover: {}",
                silent.size(), checked, joined));
            return;
        }
        std::printf("[tooltips] %d wordless controls all name themselves\n",
                    checked);
        cmd.consume();
    }
};

// `release_compaction`: let the mock's latched compaction round finish.
//
// The runner's only notion of time is the tick, three times over: `wait N` is
// N seconds of the host's dt, `wait_frames N` is N ticks, the per-command
// retry deadline is MAX_FRAMES = 30 ticks with only those two builtin names
// exempt (`pending_command.h:60,70-72`, `command_handlers.h:874`), and the
// whole-script deadline is 10 seconds of dt (`runner.h:630`, #223). A worker
// thread holding a state for real seconds cannot be awaited by any of them
// (afterhours_gaps.md #591), and holding the frame loop instead would stop
// the very frames the running state is observed through. So the mock's round
// waits on a latch (HANABI_MOCK_COMPACT_HOLD_MS=latch) and this command opens
// it: the script looks at the running divider for as many frames as it likes,
// releases, and watches the promotion land through the ordinary collect ->
// drain path, frames, input and paint all running.
struct HandleReleaseCompactionCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("release_compaction")) return;
        api::MockClient::release_compaction();
        cmd.consume();
    }
};

// `release_dormant_history`: let the mock's latched backward read
// finish, so a script sees the loading row and then the history it was
// fetching without a clock in the loop.
struct HandleReleaseDormantHistoryCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("release_dormant_history")) return;
        api::MockClient::release_dormant_history();
        cmd.consume();
    }
};

struct HandleReleaseHaltObserveCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("release_halt_observe")) return;
        api::MockClient::release_halt_observe();
        cmd.consume();
    }
};

// Registered BEFORE afterhours' builtins, so the resize handler above sees
// `resize` first. Everything else hanabi owns goes in the function below.
// The wrong door, refused. While `native_mode on` holds, the harness's
// injected commands (click, type, key ...) write the injector's state, which
// nothing reads in that mode: the command "runs", moves nothing, and the run
// stays green until some later assertion happens to notice. Registered ahead
// of the library's handlers (register_hanabi_pre_handlers), so the refusal
// is at the line that mixed the two paths, not at the assertion after it.
struct HandleExpectSoundCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_sound")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_sound requires <session id> <default|silent|two-tone|low|bright|triple>");
            return;
        }
        const int got = Settings::get().get_sound_override(cmd.arg(0));
        const std::string want = cmd.arg(1);
        const auto wantTone = hanabi::session_sound::parse(want);
        if (!wantTone) {
            cmd.fail(std::format("expect_sound: unknown tone '{}'", want));
            return;
        }
        const int wantMode = hanabi::session_sound::to_int(*wantTone);
        if (got != wantMode)
            cmd.fail(std::format("expect_sound {}: override is {}, wanted {}", cmd.arg(0),
                                 got, want));
        cmd.consume();
    }
};

struct HandleExpectBackgroundCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        // The two appearance values a sheet shows only in colour or in a
        // stepper a script would have to scroll to: text size and icons.
        if (cmd.is("expect_text_scale") || cmd.is("expect_icon_set")) {
            if (!cmd.has_args(1)) {
                cmd.fail("expect_text_scale / expect_icon_set require one value");
                return;
            }
            if (cmd.is("expect_icon_set")) {
                if (Settings::get().get_icon_set() != cmd.arg(0))
                    cmd.fail(std::format("expect_icon_set: icons are '{}', wanted '{}'",
                                         Settings::get().get_icon_set(), cmd.arg(0)));
            } else {
                const double want = std::atof(cmd.arg(0).c_str());
                if (std::fabs(Settings::get().get_text_scale() - want) > 1e-9)
                    cmd.fail(std::format("expect_text_scale: scale is {}, wanted {}",
                                         Settings::get().get_text_scale(), want));
            }
            cmd.consume();
            return;
        }
        if (!cmd.is("expect_background")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_background requires a preset key (and an optional strength key)");
            return;
        }
        namespace bg = hanabi::background;
        const std::string& have = Settings::get().get_background();
        if (have != cmd.arg(0) || bg::preset_from_key(have) != bg::preset_from_key(cmd.arg(0))) {
            cmd.fail(std::format("expect_background: background is '{}', wanted '{}'", have, cmd.arg(0)));
            return;
        }
        if (cmd.has_args(2) && Settings::get().get_background_dim() != cmd.arg(1)) {
            cmd.fail(std::format("expect_background: strength is '{}', wanted '{}'",
                                 Settings::get().get_background_dim(), cmd.arg(1)));
            return;
        }
        if (cmd.has_args(3) && cmd.arg(2) == "painted") {
            const auto& st = ecs::background_pane::state();
            if (st.paints == 0 || st.lastPrimitives == 0) {
                if (cmd.frames_alive < kGiveUpFrame) {
                    cmd.retry();
                    return;
                }
                cmd.fail(std::format("expect_background painted: {} paints, last scene {} primitives",
                                     st.paints, st.lastPrimitives));
                return;
            }
        }
        if ((cmd.has_args(4) && cmd.arg(3) == "gpu") ||
            (cmd.has_args(3) && cmd.arg(2) == "gpu")) {
            // The lamp's target is the backing size; the smoke keeps
            // the CPU field's grid (lava_gpu.h says why each is right).
            const bool smoke =
                bg::preset_from_key(have) == bg::Preset::Smoke;
            const bool lava =
                bg::preset_from_key(have) == bg::Preset::Lava;
            const auto st = smoke ? hanabi::lava_gpu::smoke_stats()
                            : lava ? hanabi::lava_gpu::stats()
                                   : hanabi::lava_gpu::field_stats();
            const auto grid = bg::field_size(bg::preset_from_key(have),
                                             hanabi::viewport::width(),
                                             hanabi::viewport::height());
            const int wantW = !lava ? grid.w
                                    : static_cast<int>(std::lround(
                                          hanabi::viewport::width() *
                                          afterhours::graphics::metal_detail::dpi_scale() *
                                          hanabi::viewport::scale()));
            const int wantH = !lava ? grid.h
                                    : static_cast<int>(std::lround(
                                          hanabi::viewport::height() *
                                          afterhours::graphics::metal_detail::dpi_scale() *
                                          hanabi::viewport::scale()));
            if (!st.compiled || st.renders == 0 || st.failures != 0 ||
                st.last_width != wantW || st.last_height != wantH) {
                if (cmd.frames_alive < kGiveUpFrame) {
                    cmd.retry();
                    return;
                }
                cmd.fail(std::format(
                    "expect_background gpu: compiled={} renders={} failures={} "
                    "target={}x{}, wanted {}x{}",
                    st.compiled, st.renders, st.failures, st.last_width,
                    st.last_height, wantW, wantH));
                return;
            }
        }
        cmd.consume();
    }
};

struct HandleSettingsFileCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        const bool exp = cmd.is("export_settings");
        const bool theme = cmd.is("expect_theme");
        if (!exp && !theme && !cmd.is("import_settings")) return;
        if (!cmd.has_args(1)) {
            cmd.fail(std::string(exp ? "export_settings" : theme ? "expect_theme" : "import_settings") +
                     " requires one argument");
            return;
        }
        if (theme) {
            if (cmd.has_args(2)) {
                const std::string& have = Settings::get().get_session_theme(cmd.arg(0));
                const std::string want = cmd.arg(1) == "-" ? std::string() : cmd.arg(1);
                if (have != want)
                    cmd.fail(std::format("expect_theme {}: session theme is '{}', wanted '{}'", cmd.arg(0),
                                         have, want));
                cmd.consume();
                return;
            }
            if (Settings::get().get_theme() != cmd.arg(0))
                cmd.fail(std::format("expect_theme: theme is '{}', wanted '{}'",
                                     Settings::get().get_theme(), cmd.arg(0)));
            cmd.consume();
            return;
        }
        if (exp) {
            if (!Settings::get().export_to(cmd.arg(0)))
                cmd.fail(std::format("export_settings: could not write {}", cmd.arg(0)));
            cmd.consume();
            return;
        }
        const std::string why = Settings::get().import_from(cmd.arg(0));
        if (!why.empty()) {
            cmd.fail(std::format("import_settings: {}", why));
            return;
        }
        auto q = afterhours::EntityQuery({.force_merge = true}).whereHasComponent<ecs::AppComponent>().gen();
        if (!q.empty()) q[0].get().get<ecs::AppComponent>().requestSettingsReapply = true;
        cmd.consume();
    }
};

struct HandleClearMockJournalCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("clear_mock_journal")) return;
        if (!api::mock_journal::clear())
            cmd.fail("clear_mock_journal: HANABI_MOCK_JOURNAL is unset or unwritable");
        cmd.consume();
    }
};

struct HandleDropMemoryCacheCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("drop_memory_cache")) return;
        ecs::AppComponent* app = app_component();
        if (app == nullptr) {
            cmd.fail("drop_memory_cache: no app");
            return;
        }
        app->transcriptCache.clear();
        cmd.consume();
    }
};

struct HandleExpectMockJournalCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_mock_journal")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_mock_journal requires <substring> (or - for empty)");
            return;
        }
        const std::string path = api::mock_journal::path_from_env();
        if (path.empty()) {
            cmd.fail("expect_mock_journal: HANABI_MOCK_JOURNAL is unset");
            return;
        }
        std::ifstream in(path);
        std::stringstream ss;
        ss << in.rdbuf();
        const std::string body = ss.str();
        const std::string want = cmd.arg(0);
        if (want == "-") {
            if (!body.empty()) cmd.fail(std::format("expect_mock_journal: expected empty, {} bytes", body.size()));
        } else if (body.find(want) == std::string::npos) {
            cmd.fail(std::format("expect_mock_journal: \"{}\" not in {} ({} bytes)", want, path, body.size()));
        }
        cmd.consume();
    }
};

// scroll_trackpad <dx points> <dy points>: a precise delta, spelled the
// way a finger produces it. Sokol divides AppKit's points by ten before
// the app sees them, so this does too -- a script that says 60 means
// sixty points of finger and can assert sixty points of travel.
struct HandleScrollTrackpadCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("scroll_trackpad")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("scroll_trackpad requires dx dy in finger points");
            return;
        }
        afterhours::testing::input_injector::set_mouse_wheel(
            cmd.arg_as<float>(0) * 0.1f, cmd.arg_as<float>(1) * 0.1f,
            afterhours::WheelDeltaKind::Precise);
        cmd.consume();
    }
};

struct HandleReleaseStreamDemoCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("release_stream_demo")) return;
        hanabi::test_hooks::release_stream_demo();
        cmd.consume();
    }
};

// stream_token <text...>: one text delta through the real stream queue.
// The first one opens a turn on the focused pane's thread the way a send
// does, minus the worker; the loader then drains, appends and renders
// every delta itself. That is what lets a bench price a token arriving
// into a long reply, which the mock cannot do -- its worker emits the
// whole reply before the next frame drains it. \n in the text is a
// newline, since a script line cannot carry one.
struct HandleStreamTokenCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("stream_token")) return;
        ecs::AppComponent* app = app_component();
        if (app == nullptr || !app->pane().openSession) {
            cmd.retry();
            return;
        }
        if (!app->streamActive) {
            app->streamActive = true;
            app->streamSessionId = app->pane().openSession->summary.id;
            app->streamPaneIndex = app->focusedPane;
            app->streamPhase = ecs::AppComponent::StreamPhase::Thinking;
            app->streamStartedAt = capture_clock::now();
            app->streamBuffer.clear();
            app->streamQueue =
                std::make_shared<ecs::model::StreamQueue>();
            app->streamTextDrained = 0;
            app->streamHasText = false;
            app->streamAccepted = true;
            app->streamActivity.clear();
            app->streamCollected.reset();
            app->streamDemoHold = false;
            app->streamUserId = "__stream_user__:bench";
            app->streamLiveId = "__stream_live__:bench";
            app->streamPendingMessage = {};
            app->streamPendingMessage.text = "bench prompt";
            app->pane().scrollBottomPending = app->streamSessionId;
        }
        std::string text = joined_args(cmd, 0);
        for (std::size_t at = 0; (at = text.find("\\n", at)) != std::string::npos; ++at)
            text.replace(at, 2, "\n");
        app->streamQueue->push(
            {ecs::model::StreamItem::Kind::Text, text, "", 0});
        cmd.consume();
    }
};

struct HandleInjectedInputWhileNativeCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    static bool is_injected_input(const afterhours::testing::PendingE2ECommand& cmd) {
        static constexpr const char* kNames[] = {
            "click", "click_ui", "click_text", "click_button", "double_click",
            "triple_click", "right_click", "right_click_ui", "right_click_text",
            "double_click_word", "middle_click", "middle_down", "middle_up", "mouse_move",
            "mouse_down", "mouse_up", "drag", "drag_to", "pinch", "pane_pinch",
            "scroll_wheel", "scroll_trackpad", "type", "key", "hold", "release", "arrow", "enter",
            "escape", "tab", "shift_tab", "action", "select_all",
            "toggle_checkbox", "set_slider", "select_dropdown", "focus_ui"};
        for (const char* n : kNames)
            if (cmd.is(n)) return true;
        return false;
    }
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !native_mode_on()) return;
        if (!is_injected_input(cmd)) return;
        cmd.fail(std::format(
            "`{}` is injected input, and this script is in native mode: nothing "
            "reads the injector while `native_mode on` holds, so the command "
            "would move nothing. Use its native_* form, or `native_mode off` first.",
            cmd.name));
    }
};

// ---------------------------------------------------------------------------
//
namespace within {
inline constexpr int kWithinMaxFrames = 540;
struct Deadline {
    int budget = 0;
    int frames_seen = 0;
    int line = 0;
    std::chrono::steady_clock::time_point first_seen = std::chrono::steady_clock::now();
};
inline constexpr int kWatchdogMarginFrames = 30;
inline constexpr std::chrono::seconds kWatchdogWall{30};
inline std::unordered_map<afterhours::EntityID, Deadline>& table() {
    static std::unordered_map<afterhours::EntityID, Deadline> t;
    return t;
}
inline Deadline* entry_for(afterhours::EntityID id,
                           const afterhours::testing::PendingE2ECommand& cmd) {
    auto& t = table();
    const auto it = t.find(id);
    if (it == t.end()) return nullptr;
    if (it->second.line != cmd.line_number) {
        t.erase(it);
        return nullptr;
    }
    return &it->second;
}
inline std::optional<int> parse(const afterhours::testing::PendingE2ECommand& cmd) {
    for (const std::string& a : cmd.args)
        if (a.rfind("within=", 0) == 0) return std::atoi(a.c_str() + 7);
    return std::nullopt;
}
inline int budget_for(afterhours::EntityID id,
                      const afterhours::testing::PendingE2ECommand& cmd) {
    if (const Deadline* d = entry_for(id, cmd)) return d->budget;
    int budget = kGiveUpFrame;
    if (const auto w = parse(cmd)) {
        budget = std::max(kGiveUpFrame, *w);
        if (budget > kWithinMaxFrames) {
            std::fprintf(stderr,
                         "[E2E WARN] %s (line %d): within=%d frames clamped to %d (frames; the runner's "
                         "script clock is paused while a within= barrier holds -- afterhours_gaps.md #591)\n",
                         cmd.name.c_str(), cmd.line_number, *w, kWithinMaxFrames);
            budget = kWithinMaxFrames;
        }
    }
    table()[id] = Deadline{budget, 0, cmd.line_number, std::chrono::steady_clock::now()};
    return budget;
}
inline bool budget_open(afterhours::EntityID id,
                        const afterhours::testing::PendingE2ECommand& cmd) {
    const int budget = budget_for(id, cmd);
    const Deadline* d = entry_for(id, cmd);
    return d != nullptr && d->frames_seen < budget;
}

inline bool within_barrier_holds() {
    for (const afterhours::Entity& e :
         afterhours::EntityQuery().whereHasComponent<afterhours::testing::PendingE2ECommand>().gen()) {
        const auto& cmd = e.get<afterhours::testing::PendingE2ECommand>();
        if (!cmd.is_consumed() && parse(cmd)) return true;
    }
    return false;
}
inline bool& within_failed() {
    static bool flag = false;
    return flag;
}
inline void fail_terminal(afterhours::testing::PendingE2ECommand& cmd, const std::string& msg) {
    within_failed() = true;
    cmd.fail(msg);
}
}

struct HandleWithinDeadlineSystem
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity& e, afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) {
            within::table().erase(e.id);
            return;
        }
        if (!within::parse(cmd)) {
            within::table().erase(e.id);
            return;
        }
        const int budget = within::budget_for(e.id, cmd);
        auto& d = within::table()[e.id];
        ++d.frames_seen;
        const bool overFrames = d.frames_seen > budget + within::kWatchdogMarginFrames;
        const bool overWall = std::chrono::steady_clock::now() - d.first_seen > within::kWatchdogWall;
        if (overFrames || overWall) {
            within::fail_terminal(
                cmd, std::format("within= watchdog: '{}' held the script past its {}-frame budget{}",
                                 cmd.name, budget, overWall ? " (30 s wall clock)" : ""));
            return;
        }
        if (d.frames_seen <= budget && cmd.frames_alive >= afterhours::testing::PendingE2ECommand::MAX_FRAMES - 1)
            cmd.frames_alive = afterhours::testing::PendingE2ECommand::MAX_FRAMES - 2;
        if (d.frames_seen == budget + 1)
            std::fprintf(stderr, "[E2E WARN] %s (line %d): within=%d frames elapsed without the event\n",
                         cmd.name.c_str(), cmd.line_number, budget);
    }
};

// A coordinate command whose x/y are missing or not numbers fails at its line
// (afterhours_gaps.md #611) instead of aborting the run out of the library's
// stof. Registered LAST among the pre-handlers, after
// LatencyInputEventSystem: that system's once() merges the entity arrays, and
// a command dispatched this frame is not visible to any system before the
// merge -- registered first, this check never saw the command it was for.
struct HandleCoordArgsCheckCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !hanabi::e2e::is_coord_command(cmd.name)) return;
        if (hanabi::e2e::coord_args_ok(cmd.args)) return;
        cmd.fail(std::format("`{}` needs x y as numbers (or N%), e.g. `{} 400 300`", cmd.name,
                             cmd.name));
    }
};

inline void register_hanabi_pre_handlers(afterhours::SystemManager& sm) {
    sm.register_update_system(std::make_unique<HandleWithinDeadlineSystem>());
    sm.register_update_system(std::make_unique<HandleResizeDeferredCommand>());
    sm.register_update_system(
        std::make_unique<HandleInjectedInputWhileNativeCommand>());
    sm.register_update_system(
        std::make_unique<HandleExpectResizesAppliedCommand>());
    sm.register_update_system(std::make_unique<LatencyInputEventSystem>());
    sm.register_update_system(std::make_unique<HandleCoordArgsCheckCommand>());
}

// ---------------------------------------------------------------------------
// The surface-target refusal contract, driven from a script.
//
// composer_target_for refuses a surface id, so no script can make the
// composer build one; these commands make the MALFORMED request the loader's
// backstop exists for -- a persisted or replayed message whose target names a
// surface -- and read the state the contract promises: never sent, never
// retried, text and attachments kept, the notice held until acknowledged and
// raised again from the retained record at the next restore pass.
//   force_send <session_id> <text...>         set requestSend with that target,
//                                             one attachment named forced.png
//   seed_outbox <session_id> <text...>        write a kept record (with the same
//                                             attachment) straight to disk, the
//                                             way a previous run would have
//   reload_settings                           read the settings file back from
//                                             disk (the path a restart takes)
//   outbox_restore_again                      run the launch-time restore pass
//                                             again (the path a restart takes)
//   expect_toast_holds <text...>              the toast is up, holding, and its
//                                             message contains <text>
//   expect_no_toast                           no toast is showing
//   raise_toast <text...>                     an ordinary toast, mock only
//   expect_toast_clear [views=N] [hidden=N]   its drawn rect overlaps no
//                                             native view standing
//   expect_outbox_attachment <id> <name>      a kept record under <id> carries
//                                             an attachment called <name>
//   expect_outbox_retry_count <id> <n>        the retry queue holds <n> entries
//                                             for <id>
//   expect_mock_outbound_calls <n>            the mock has been asked to
//                                             send/steer/create <n> times
//   expect_mock_created_at_calls <n>          the mock has been asked for
//                                             <n> creation times
//   refresh_list                              ask for the catalogue again
//   hold_modifier ctrl|shift|alt              keep a modifier down (no press)
//   expect_mock_issue_arg <text...>            the last issue create carries it
//   open_bug_report                           Help > Report a Bug
//   expect_overlay_write pin|archive id t|f   a server-side pin/archive write
//   expect_mock_create_sensitive yes|no       the last create's Sensitive reserve
//   expect_mock_create_born_sensitive yes|no  the last create was born Sensitive
//   open_companion D123|T456                  the Companion on that entity
//   expect_scroll_y <name> <y>                a scroll view's offset (±1)
//   expect_same_file <a> <b>                  two paths hold the same bytes
//   expect_no_file <path>                     nothing is there
//   release_modifier ctrl|shift|alt           let it go
inline api::OutgoingMessage forced_surface_message(const std::string& sessionId,
                                                   std::string text, int pane) {
    api::OutgoingMessage m;
    m.local_id = api::attachments::make_local_id();
    m.text = std::move(text);
    api::Attachment a;
    a.path = "/nonexistent/forced.png";
    a.name = "forced.png";
    a.media_type = "image/png";
    a.size_bytes = 3;
    m.attachments.push_back(a);
    m.target.pane_index = pane;
    m.target.session_id = sessionId;
    m.target.draft_key = sessionId;
    return m;
}

struct HandleForceSendCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("force_send")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("force_send requires <session_id> <text>");
            return;
        }
        ecs::AppComponent* app = app_component();
        if (app == nullptr) {
            cmd.fail("force_send: no app");
            return;
        }
        app->requestSend = forced_surface_message(
            cmd.arg(0), joined_args(cmd, 1), app->clamp_pane(app->focusedPane));
        cmd.consume();
    }
};

struct HandleSeedOutboxCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("seed_outbox")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("seed_outbox requires <session_id> <text>");
            return;
        }
        api::disk_cache::outbox_add(
            cmd.arg(0), forced_surface_message(cmd.arg(0), joined_args(cmd, 1), 0));
        cmd.consume();
    }
};

// `reload_settings`: read the settings file back from disk, the way a fresh
// process would, and re-seed what the app copies out of it at startup (the
// saved views are read from Settings each frame; expansion is copied). Holds
// "it survives a restart" without a restart.
struct HandleReloadSettingsCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("reload_settings")) return;
        ecs::AppComponent* app = app_component();
        if (app == nullptr) {
            cmd.fail("reload_settings: no app");
            return;
        }
        if (!Settings::get().load_save_file()) {
            cmd.fail("reload_settings: the settings file could not be read");
            return;
        }
        app->expandedParents = Settings::get().get_expanded_parents();
        ++app->expandedRevision;
        // Same rules as startup: the lit view returns only if the store has
        // it, and the panel only if the store still offers it as one.
        app->savedViewId.clear();
        if (const std::string& sv = Settings::get().get_selected_view();
            !sv.empty() && Settings::get().saved_views().find(sv) != nullptr)
            app->savedViewId = sv;
        app->sidebarPanel = Settings::get().saved_views().restored_panel(
            Settings::get().get_sidebar_panel());
        Settings::get().set_sidebar_panel(app->sidebarPanel);
        cmd.consume();
    }
};

// `expect_settings_burst`: a hundred setter changes in one frame make no
// file write, and the deadline makes exactly one. In a script rather than
// only in the unit test because the regression was a click paying for the
// whole file, and this is the process where clicks happen. One frame on
// purpose: clicks spread over wall time would let a loaded machine pass
// the deadline mid-burst and turn the count into weather.
struct HandleExpectSettingsBurstCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_settings_burst")) return;
        Settings& s = Settings::get();
        s.write_save_file();
        const std::uint64_t writes = s.settings_file_writes();
        for (int i = 0; i < 100; ++i) {
            s.set_show_timestamps(i % 2 == 0);
            s.set_pane_ring_strength(50 + i);
        }
        s.set_show_timestamps(false);
        s.set_pane_ring_strength(125);
        if (!s.settings_save_pending() || s.settings_file_writes() != writes) {
            cmd.fail(std::format(
                "expect_settings_burst: the burst made {} write(s), pending {}",
                s.settings_file_writes() - writes,
                s.settings_save_pending() ? "yes" : "no"));
            return;
        }
        s.drive_settings_save_at(std::chrono::steady_clock::now() +
                                 std::chrono::seconds(2));
        if (s.settings_save_pending() ||
            s.settings_file_writes() != writes + 1 ||
            s.get_pane_ring_strength() != 125) {
            cmd.fail(std::format(
                "expect_settings_burst: the deadline made {} write(s), "
                "pending {}",
                s.settings_file_writes() - writes,
                s.settings_save_pending() ? "yes" : "no"));
            return;
        }
        cmd.consume();
    }
};

// `seed_search_index <docs>`: resident conversations of about a
// megabyte each, admitted in order, so a script can watch a smaller
// ceiling evict the late ones. The mock catalog's own index is far
// under every choice the row offers, and a control that only ever
// relabels an empty index hasn't been tested. Lines carry one word and
// padding to the line cap: accounted bytes are what the ceiling reads,
// and tokenising megabytes of repeated prose would only slow the script.
struct HandleSeedSearchIndexCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("seed_search_index")) return;
        ecs::AppComponent* app = app_component();
        if (app == nullptr || !cmd.has_args(1)) {
            cmd.fail("seed_search_index requires <docs>");
            return;
        }
        const int docs = std::atoi(cmd.arg(0).c_str());
        for (int i = 0; i < docs; ++i) {
            std::vector<hanabi::search::IndexLine> lines;
            for (int line = 0; line < 16; ++line) {
                std::string text = "seedword" + std::to_string(i);
                text.resize(63000, ' ');
                lines.push_back(
                    {hanabi::search::LineKind::Agent, std::move(text), ""});
            }
            if (!app->searchIndex.index.put("index-seed-" + std::to_string(i),
                                            std::move(lines))) {
                cmd.fail(std::format("seed_search_index: doc {} was refused", i));
                return;
            }
        }
        cmd.consume();
    }
};

// `expect_search_index_ceiling <mb> <kept id> <gone id>`: the stored
// choice, the live budget and the accounted bytes all say the same
// number, with the kept conversation in and the evicted one out. A gone
// id of "-" skips that half, for the grow arm.
struct HandleExpectSearchIndexCeilingCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_search_index_ceiling"))
            return;
        ecs::AppComponent* app = app_component();
        if (app == nullptr || !cmd.has_args(3)) {
            cmd.fail("expect_search_index_ceiling requires <mb> <kept> <gone>");
            return;
        }
        const std::uint64_t mb =
            static_cast<std::uint64_t>(std::atoi(cmd.arg(0).c_str())) << 20;
        const auto& index = app->searchIndex.index;
        const bool gone = cmd.arg(2) == "-" || index.doc(cmd.arg(2)) == nullptr;
        if (Settings::get().get_message_index_bytes() != mb ||
            index.byte_budget() != mb || index.accounted_bytes() > mb ||
            index.doc(cmd.arg(1)) == nullptr || !gone) {
            cmd.fail(std::format(
                "expect_search_index_ceiling: stored {} budget {} "
                "accounted {} docs {}, wanted {} with {} in and {} out",
                Settings::get().get_message_index_bytes(), index.byte_budget(),
                index.accounted_bytes(), index.size(), mb, cmd.arg(1),
                cmd.arg(2)));
            return;
        }
        cmd.consume();
    }
};

struct HandleOutboxRestoreAgainCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("outbox_restore_again")) return;
        ecs::AppComponent* app = app_component();
        if (app == nullptr) {
            cmd.fail("outbox_restore_again: no app");
            return;
        }
        // The same flag a fresh process starts with; the loader's next tick
        // runs the launch-time pass over whatever the disk holds now.
        app->outboxRestored = false;
        cmd.consume();
    }
};

struct HandleExpectToastCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        const bool holds = cmd.is("expect_toast_holds");
        const bool none = cmd.is("expect_no_toast");
        const bool any = cmd.is("expect_toast");
        const bool raise = cmd.is("raise_toast");
        const bool clear = cmd.is("expect_toast_clear");
        if (cmd.is_consumed() || (!holds && !none && !any && !raise && !clear)) return;
        ecs::AppComponent* app = app_component();
        if (app == nullptr) {
            cmd.fail("toast assertion: no app");
            return;
        }
        if (raise) {
            // The menus that raise a toast for real are native in a windowed
            // run, and the windowed proof needs a bar up while its pages
            // are. This is the same call those menus make, and nothing else.
            if (app->backend_label != "mock" || !cmd.has_args(1)) {
                cmd.fail("raise_toast requires <text> on the mock backend");
                return;
            }
            app->raise_toast(joined_args(cmd, 0), "",
                             ecs::AppComponent::ToastUndo::None);
            cmd.consume();
            return;
        }
        if (clear) {
            int wantViews = -1;
            int wantHidden = -1;
            bool bad = false;
            for (std::size_t i = 0; i < cmd.args.size(); ++i) {
                const std::string& arg = cmd.arg(i);
                if (arg.rfind("within=", 0) == 0) continue;
                if (arg.rfind("views=", 0) == 0) wantViews = std::atoi(arg.substr(6).c_str());
                else if (arg.rfind("hidden=", 0) == 0) wantHidden = std::atoi(arg.substr(7).c_str());
                else bad = true;
            }
            if (bad) {
                cmd.fail("expect_toast_clear takes [views=N] [hidden=N]");
                return;
            }
            const hanabi::surface::Rect bar{app->toastRect.x, app->toastRect.y,
                                            app->toastRect.w, app->toastRect.h};
            std::string seen;
            bool overlaps = false;
            for (const auto& view : app->nativeViewRects) {
                seen += std::format(" [{:.0f},{:.0f},{:.0f}x{:.0f}]", view.x, view.y,
                                    view.w, view.h);
                overlaps = overlaps || hanabi::surface::rects_overlap(
                                           bar, {view.x, view.y, view.w, view.h});
            }
            const bool ok = bar.width > 0.0f && bar.height > 0.0f && !overlaps &&
                            (wantViews < 0 ||
                             static_cast<int>(app->nativeViewRects.size()) == wantViews) &&
                            (wantHidden < 0 || app->toastHiddenNativeViews == wantHidden);
            if (ok) {
                std::printf("[toast-proof] rect=%.0f,%.0f,%.0fx%.0f views=%zu "
                            "hidden=%d native=%s\n",
                            bar.x, bar.y, bar.width, bar.height,
                            app->nativeViewRects.size(), app->toastHiddenNativeViews,
                            seen.empty() ? "(none)" : seen.c_str());
                std::fflush(stdout);
                cmd.consume();
                return;
            }
            if (cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail(std::format("expect_toast_clear: toast {:.0f},{:.0f},{:.0f}x{:.0f} "
                                 "overlaps={} views={} hidden={} native{}",
                                 bar.x, bar.y, bar.width, bar.height, overlaps ? 1 : 0,
                                 app->nativeViewRects.size(),
                                 app->toastHiddenNativeViews,
                                 seen.empty() ? " (none)" : seen));
            return;
        }
        bool ok = false;
        std::string actual = app->toastMessage.empty() ? "(no toast)" : app->toastMessage;
        if (none) {
            ok = app->toastMessage.empty();
        } else {
            if (!cmd.has_args(1)) {
                cmd.fail("expect_toast_holds requires <text>");
                return;
            }
            // Matches the notice OR the words it offers to copy, so a script
            // can tell WHICH kept record the one toast is speaking for.
            const std::string want = joined_args(cmd, 0);
            ok = (any || app->toastHolds) &&
                 (app->toastMessage.find(want) != std::string::npos ||
                  app->toastCopyText.find(want) != std::string::npos);
        }
        if (ok) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("{}: toast is \"{}\" (holds={})", cmd.name, actual,
                             app->toastHolds ? 1 : 0));
    }
};

struct HandleExpectOutboxAttachmentCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_outbox_attachment")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_outbox_attachment requires <id> <name>");
            return;
        }
        for (const auto& kept : api::disk_cache::outbox_messages(cmd.arg(0)))
            for (const auto& a : kept.attachments)
                if (a.name == cmd.arg(1)) {
                    cmd.consume();
                    return;
                }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("outbox for '{}' has no attachment named '{}'",
                             cmd.arg(0), cmd.arg(1)));
    }
};

// expect_mock_created_at_calls <n>: the app has asked the mock for <n>
// creation times since launch (Client::session_created_at). Settles on the
// exact count, so a walk that re-asks for a time it already holds fails.
// hold_modifier cmd|ctrl|shift|alt / release_modifier ...: keep a modifier
// down across the commands that follow (a Cmd-click), without a press. cmd
// holds real Super, the way the harness's CMD+ chords do.
struct HandleHoldModifierCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        const bool hold = cmd.is("hold_modifier");
        if (cmd.is_consumed() || (!hold && !cmd.is("release_modifier"))) return;
        if (!cmd.has_args(1)) {
            cmd.fail("hold_modifier/release_modifier requires cmd, ctrl, shift or alt");
            return;
        }
        int key = -1;
        if (cmd.arg(0) == "cmd") key = afterhours::keys::LEFT_SUPER;
        else if (cmd.arg(0) == "ctrl") key = afterhours::keys::LEFT_CONTROL;
        else if (cmd.arg(0) == "shift") key = afterhours::keys::LEFT_SHIFT;
        else if (cmd.arg(0) == "alt") key = afterhours::keys::LEFT_ALT;
        if (key < 0) {
            cmd.fail("unknown modifier: " + cmd.arg(0));
            return;
        }
        if (hold) afterhours::testing::input_injector::set_key_held(key);
        else afterhours::testing::input_injector::set_key_up(key);
        cmd.consume();
    }
};

// expect_mock_issue_arg <text...>: the last `metan issue create` the fake
// runner was asked for carries an argument containing <text>.
struct HandleExpectMockIssueArgCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_mock_issue_arg")) return;
        const std::string want = joined_args(cmd, 0);
        const auto& calls = api::issues::MockRunner::calls();
        for (auto it = calls.rbegin(); it != calls.rend(); ++it) {
            if (it->size() < 2 || (*it)[1] != "create") continue;
            for (const auto& a : *it)
                if (a.find(want) != std::string::npos) {
                    cmd.consume();
                    return;
                }
            break;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail("expect_mock_issue_arg: the last create carries no argument containing '" + want +
                 "' (" + std::to_string(calls.size()) + " call(s))");
    }
};

// expect_scroll_y <name> <y>: the named scroll view's vertical offset, to
// within a point. The harness has no scroll assertion of its own; a card's y
// moves with layout, the offset is what a "keeps its place" rule is about.
struct HandleExpectScrollYCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_scroll_y")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_scroll_y requires <name> <y>");
            return;
        }
        const float want = std::strtof(cmd.arg(1).c_str(), nullptr);
        float got = -1.0f;
        bool found = false;
        // The UI collection, as the harness's own ui_query reads it.
        for (afterhours::Entity& e : afterhours::EntityQuery<>(
                                         afterhours::ui::UICollectionHolder::get().collection,
                                         {.ignore_temp_warning = true})
                                         .whereHasComponent<afterhours::ui::HasScrollView>()
                                         .whereHasComponent<afterhours::ui::UIComponentDebug>()
                                         .gen()) {
            if (e.get<afterhours::ui::UIComponentDebug>().name() != cmd.arg(0)) continue;
            // The one built this frame: a retired copy keeps its name.
            if (!e.get<afterhours::ui::UIComponent>().was_rendered_to_screen) continue;
            got = e.get<afterhours::ui::HasScrollView>().scroll_offset.y;
            found = true;
            break;
        }
        if (found && std::abs(got - want) <= 1.0f) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(found ? std::format("expect_scroll_y {}: offset {:.1f}, expected {:.1f}", cmd.arg(0), got, want)
                       : std::format("expect_scroll_y: no scroll view named {}", cmd.arg(0)));
    }
};

// expect_same_file <a> <b> / expect_no_file <path>: what a download or a
// save actually wrote. A toast says the app thinks it worked; the bytes say
// whether it did, and a truncated or coerced file would pass the first.
struct HandleExpectFileCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    static std::string slurp(const std::string& path, bool* ok) {
        std::ifstream in(path, std::ios::binary);
        *ok = static_cast<bool>(in);
        return std::string((std::istreambuf_iterator<char>(in)),
                           std::istreambuf_iterator<char>());
    }
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || (!cmd.is("expect_same_file") && !cmd.is("expect_no_file") && !cmd.is("clean_test_path")))
            return;
        if (cmd.is("clean_test_path")) {
            // A download test that ran once would otherwise download
            // "report 2.md" forever. /tmp only, and it says so.
            if (!cmd.has_args(1) || cmd.arg(0).rfind("/tmp/", 0) != 0) {
                cmd.fail("clean_test_path requires a /tmp/ path");
                return;
            }
            std::error_code ec;
            std::filesystem::remove_all(cmd.arg(0), ec);
            cmd.consume();
            return;
        }
        if (cmd.is("expect_no_file")) {
            if (!cmd.has_args(1)) { cmd.fail("expect_no_file requires <path>"); return; }
            if (!std::filesystem::exists(cmd.arg(0))) { cmd.consume(); return; }
            cmd.fail("expect_no_file: " + cmd.arg(0) + " is there");
            return;
        }
        if (!cmd.has_args(2)) { cmd.fail("expect_same_file requires <a> <b>"); return; }
        bool aok = false, bok = false;
        const std::string a = slurp(cmd.arg(0), &aok);
        const std::string b = slurp(cmd.arg(1), &bok);
        if (aok && bok && a == b && !a.empty()) { cmd.consume(); return; }
        if (cmd.frames_alive < kGiveUpFrame) { cmd.retry(); return; }
        cmd.fail(std::format("expect_same_file: {} ({} bytes) vs {} ({} bytes)", cmd.arg(0),
                             a.size(), cmd.arg(1), b.size()));
    }
};

// open_companion <D123|T456>: the Companion on that entity, as a click on its
// link does.
struct HandleOpenCompanionCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("open_companion")) return;
        auto* app = ecs::find_singleton<ecs::AppComponent>();
        if (app == nullptr || !cmd.has_args(1) || cmd.arg(0).size() < 2 ||
            (cmd.arg(0)[0] != 'D' && cmd.arg(0)[0] != 'T')) {
            cmd.fail("open_companion requires D<number> or T<number>");
            return;
        }
        const std::string session = ecs::companion_open::focused_session(*app);
        if (session.empty()) { cmd.fail("open_companion: no conversation is open"); return; }
        ecs::companion_open::open(
            *app, session,
            ecs::companion_container::entity_payload(cmd.arg(0)[0], cmd.arg(0).substr(1)),
            ecs::companion_container::Posture::Split, ecs::companion_container::kSplitWidth);
        cmd.consume();
    }
};

// expect_mock_create_sensitive <yes|no>: whether the last create reserved
// the Sensitive transition (options.control.may_add).
struct HandleExpectMockCreateSensitiveCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_mock_create_sensitive")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_mock_create_sensitive requires yes|no");
            return;
        }
        const bool want = cmd.arg(0) == "yes";
        const bool got = api::MockClient::last_create_allowed_sensitive().load();
        if (got == want) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < hanabi::e2e::kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::string("expect_mock_create_sensitive: last create ") +
                 (got ? "reserved" : "did not reserve") + " the Sensitive transition");
    }
};

// expect_mock_create_born_sensitive <yes|no>: whether the last create was
// born Sensitive (options.control.initial_modes).
struct HandleExpectMockCreateBornSensitiveCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_mock_create_born_sensitive")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_mock_create_born_sensitive requires yes|no");
            return;
        }
        const bool want = cmd.arg(0) == "yes";
        const bool got = api::MockClient::last_create_born_sensitive().load();
        if (got == want) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < hanabi::e2e::kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::string("expect_mock_create_born_sensitive: last create ") +
                 (got ? "was" : "was not") + " born Sensitive");
    }
};

// drop_files_at <x> <y> <path...>: let go of those files at that content
// point, through the same queue AppKit's performDragOperation feeds -- so a
// script can drop mid-story, onto a named pane, rather than staging files
// before the first frame the way HANABI_DROP_TEST does. AppKit's own delivery
// isn't this command's claim; tests/unit/test_file_drop_bridge.mm holds that.
// drop_hover_at <x> <y> / drop_hover_clear: the drag hovering, and leaving.
// drop_oversize_at <x> <y>: one text file a byte over the cap, written to a
// temp directory because a multi-megabyte fixture doesn't belong in the repo.
struct HandleFileDropCommands : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&, afterhours::testing::PendingE2ECommand& cmd, float) override {
        if (cmd.is_consumed()) return;
        if (cmd.is("drop_hover_clear")) {
            native_simulate_file_drop_hover(0.0f, 0.0f, false);
            cmd.consume();
            return;
        }
        const bool drop = cmd.is("drop_files_at");
        const bool hover = cmd.is("drop_hover_at");
        const bool oversize = cmd.is("drop_oversize_at");
        if (!drop && !hover && !oversize) return;
        if (!cmd.has_args(drop ? 3 : 2)) {
            cmd.fail("drop_files_at/drop_hover_at/drop_oversize_at require <x> <y> [path...]");
            return;
        }
        const float x = std::strtof(cmd.arg(0).c_str(), nullptr);
        const float y = std::strtof(cmd.arg(1).c_str(), nullptr);
        if (hover) {
            native_simulate_file_drop_hover(x, y, true);
            cmd.consume();
            return;
        }
        if (oversize) {
            std::error_code ec;
            const std::filesystem::path file =
                std::filesystem::temp_directory_path(ec) /
                ("hanabi-e2e-oversize-" + std::to_string(::getpid()) + ".txt");
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            out.seekp(static_cast<std::streamoff>(api::attachments::kMaxFileBytes));
            out.put('x');
            out.close();
            native_simulate_file_drop_at(file.string().c_str(), x, y);
            cmd.consume();
            return;
        }
        for (std::size_t i = 2; i < cmd.args.size(); ++i)
            native_simulate_file_drop_at(cmd.args[i].c_str(), x, y);
        cmd.consume();
    }
};

// press_capture_hotkey [app name...]: the screenshot chord, as if pressed with
// that app in front (HANABI_TEST_CAPTURE decides what the capture returns).
struct HandlePressCaptureHotkeyCommand : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&, afterhours::testing::PendingE2ECommand& cmd, float) override {
        if (cmd.is_consumed() || !cmd.is("press_capture_hotkey")) return;
        std::string app;
        for (const auto& a : cmd.args) app += (app.empty() ? "" : " ") + a;
        native_capture_test_press(4242, app.c_str());
        // The windowed loop drains natively; headless, deliver it here.
        NativeCaptureRequest press;
        if (native_capture_take_triggered(&press))
            if (auto* a = ecs::find_singleton<ecs::AppComponent>())
                a->requestCapture = ecs::AppComponent::CapturePress{press.pid, press.app};
        cmd.consume();
    }
};

// expect_draft_contains <words...>: the focused composer's draft contains the
// text ("\n" in the words is a newline) (iss-xxxx).
struct HandleExpectDraftContainsCommand : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&, afterhours::testing::PendingE2ECommand& cmd, float) override {
        if (cmd.is_consumed() || !cmd.is("expect_draft_contains")) return;
        std::string want;
        for (const auto& a : cmd.args) want += (want.empty() ? "" : " ") + a;
        for (std::size_t at = 0; (at = want.find("\\n", at)) != std::string::npos;) want.replace(at, 2, "\n");
        auto* app = ecs::find_singleton<ecs::AppComponent>();
        if (!app) return cmd.fail("expect_draft_contains: no app");
        const api::OutgoingTarget t = app->current_composer_target();
        const std::string& draft =
            ecs::model::pane_states().touch(ecs::model::pane_key(t.pane_index, t.draft_key)).replyDraft;
        if (draft.find(want) != std::string::npos) cmd.consume();
        else cmd.fail("expect_draft_contains: the draft is '" + draft + "'");
    }
};

// expect_mock_create_title <words...> | -: the typed name the last create
// carried ("-" = none) (Issues iss-xxxx).
struct HandleExpectCreateTitleCommand : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&, afterhours::testing::PendingE2ECommand& cmd, float) override {
        if (cmd.is_consumed() || !cmd.is("expect_mock_create_title")) return;
        std::string want;
        for (const auto& a : cmd.args) want += (want.empty() ? "" : " ") + a;
        if (want == "-") want.clear();
        const std::string have = api::MockClient::last_create_title();
        if (have == want) cmd.consume();
        else cmd.fail("expect_mock_create_title: the create carried '" + have + "', wanted '" + want + "'");
    }
};

// expect_mock_create_autocompact <n> | -: the compaction boundary the last
// create asked for ("-" = omitted).
struct HandleExpectCreateAutocompactCommand : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&, afterhours::testing::PendingE2ECommand& cmd, float) override {
        if (cmd.is_consumed() || !cmd.is("expect_mock_create_autocompact")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_mock_create_autocompact requires <n|->");
            return;
        }
        const int want = cmd.arg(0) == "-" ? 0 : std::atoi(cmd.arg(0).c_str());
        const int have = api::MockClient::last_create_autocompact();
        if (have == want) cmd.consume();
        else if (cmd.frames_alive < kGiveUpFrame) cmd.retry();
        else cmd.fail(std::format("expect_mock_create_autocompact: the create asked for {}, wanted {}", have, want));
    }
};

// expect_no_overlay_write <kind> <args...>: that write was NOT made (so far).
// expect_pins_migrated <version>: the one-shot pin carry's completed version
// in Settings (iss-xxxx).
struct HandleOverlayNegativeCommands : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&, afterhours::testing::PendingE2ECommand& cmd, float) override {
        if (cmd.is_consumed()) return;
        if (cmd.is("expect_pins_migrated")) {
            if (!cmd.has_args(1)) return cmd.fail("expect_pins_migrated <version>");
            const int have = Settings::get().get_pins_migrated_version();
            if (have == std::stoi(cmd.arg(0))) cmd.consume();
            else cmd.fail(std::format("expect_pins_migrated: Settings holds {}, wanted {}", have, cmd.arg(0)));
            return;
        }
        if (!cmd.is("expect_no_overlay_write")) return;
        if (!cmd.has_args(2)) return cmd.fail("expect_no_overlay_write <kind> <args...>");
        std::string want;
        for (const auto& a : cmd.args)
            if (!a.empty()) want += (want.empty() ? "" : " ") + a;
        std::lock_guard<std::mutex> lk(api::MockClient::overlay_mu());
        for (const auto& w : api::MockClient::overlay_writes())
            if (w == want) return cmd.fail("expect_no_overlay_write: '" + want + "' was made");
        cmd.consume();
    }
};

// expect_overlay_write <kind> <args...>: that server-side write was made (the
// mock records them: "pin t6 true", "archive t6 true", "order t6,t7,t3",
// "refile t6 personal", "file t6 f2", "folder delete f1").
struct HandleExpectOverlayWriteCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_overlay_write")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_overlay_write requires <kind> <args...> (e.g. pin t6 true, order t6,t7)");
            return;
        }
        std::string want;
        for (const auto& a : cmd.args)
            if (!a.empty()) want += (want.empty() ? "" : " ") + a;
        {
            std::lock_guard<std::mutex> lk(api::MockClient::overlay_mu());
            for (const auto& w : api::MockClient::overlay_writes())
                if (w == want) {
                    cmd.consume();
                    return;
                }
        }
        if (cmd.frames_alive < hanabi::e2e::kGiveUpFrame) {
            cmd.retry();
            return;
        }
        std::string seen;
        {
            std::lock_guard<std::mutex> lk(api::MockClient::overlay_mu());
            for (const auto& w : api::MockClient::overlay_writes()) seen += "[" + w + "] ";
        }
        cmd.fail("expect_overlay_write: no '" + want + "' (made: " + (seen.empty() ? "none" : seen) + ")");
    }
};

// expect_mock_resolve_has <text>: the last resolve_elicitation the mock was
// handed carries that text (its wire JSON).
struct HandleExpectMockResolveHasCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_mock_resolve_has")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_mock_resolve_has requires <text>");
            return;
        }
        std::string got;
        {
            std::lock_guard<std::mutex> lk(api::MockClient::overlay_mu());
            got = api::MockClient::last_resolve();
        }
        if (got.find(cmd.arg(0)) != std::string::npos) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < hanabi::e2e::kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail("expect_mock_resolve_has: '" + cmd.arg(0) + "' not in " +
                 (got.empty() ? std::string("(no resolve)") : got.substr(0, 300)));
    }
};

// expect_row_order <key> <csv>: the sidebar's manual order for that section
// ("pinned", a folder key) is exactly that list.
struct HandleExpectRowOrderCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_row_order")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_row_order requires <key> <csv>");
            return;
        }
        const ecs::AppComponent* app = app_component();
        std::string got;
        if (app != nullptr)
            if (const auto it = app->rowOrder.find(cmd.arg(0)); it != app->rowOrder.end())
                for (const auto& id : it->second) got += (got.empty() ? "" : ",") + id;
        if (got == cmd.arg(1)) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail("expect_row_order " + cmd.arg(0) + ": got '" + got + "', want '" + cmd.arg(1) + "'");
    }
};

// refresh_web_pins: read the web's pins now, rather than at the next minute.
struct HandleRefreshWebPinsCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("refresh_web_pins")) return;
        if (auto* app = app_component()) app->pinSync.at = -1.0;
        cmd.consume();
    }
};

// mock_web_archive <id> <on|off>: the web archives or unarchives a thread
// (the mock's server state), seen on the next list fetch.
struct HandleMockWebArchiveCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        // mock_session_starts <id> | mock_session_rests <id>: the server next
        // lists that thread working (someone pinged it) or parked (iss-xxxx).
        if (cmd.is("mock_session_starts") || cmd.is("mock_session_rests")) {
            if (!cmd.has_args(1)) return cmd.fail("mock_session_starts|rests <id>");
            api::MockClient::mock_server_state(cmd.arg(0), cmd.is("mock_session_starts")
                                                               ? api::ThreadState::Running
                                                               : api::ThreadState::Parked);
            cmd.consume();
            return;
        }
        if (!cmd.is("mock_web_archive")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("mock_web_archive requires <id> <on|off>");
            return;
        }
        api::MockClient::web_archive(cmd.arg(0), cmd.arg(1) == "on");
        cmd.consume();
    }
};

// The scripted live stream (HANABI_MOCK_LIVE=manual):
//   mock_live_event <sid>            one new row on that thread, heard by its subscribers
//   mock_live_refusal <sid>          the live attach gets a terminal refusal
//   mock_live_counts_reset           forget how often each thread was fetched
//   expect_mock_live_fetches <sid> <min> <max>   fetches since the reset
//   expect_live_caught_up <sid>      a pane shows that thread through its newest row
struct HandleMockLiveCommands : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&, afterhours::testing::PendingE2ECommand& cmd, float) override {
        if (cmd.is_consumed()) return;
        if (cmd.is("mock_live_event")) {
            if (cmd.args.empty()) return cmd.fail("mock_live_event: needs a session id");
            api::MockClient::mock_live_event(cmd.args[0]);
            cmd.consume();
            return;
        }
        if (cmd.is("mock_live_refusal")) {
            if (cmd.args.empty()) return cmd.fail("mock_live_refusal: needs a session id");
            api::MockClient::mock_live_refusal(cmd.args[0]);
            cmd.consume();
            return;
        }
        if (cmd.is("mock_live_counts_reset")) {
            api::MockClient::live_counts_reset();
            cmd.consume();
            return;
        }
        if (cmd.is("expect_mock_live_fetches")) {
            if (cmd.args.size() < 3) return cmd.fail("expect_mock_live_fetches: <sid> <min> <max>");
            const long n = api::MockClient::live_fetch_count(cmd.args[0]);
            const long lo = std::stol(cmd.args[1]), hi = std::stol(cmd.args[2]);
            if (n >= lo && n <= hi) {
                cmd.consume();
                return;
            }
            if (n < lo && cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail(std::format("expect_mock_live_fetches {}: {} fetch(es), wanted {}..{}", cmd.args[0], n, lo, hi));
            return;
        }
        if (cmd.is("expect_live_caught_up")) {
            if (cmd.args.empty()) return cmd.fail("expect_live_caught_up: needs a session id");
            const std::uint64_t want = api::MockClient::live_newest(cmd.args[0]);
            std::uint64_t have = 0;
            if (auto* app = ecs::find_singleton<ecs::AppComponent>())
                for (std::size_t i = 0; i < app->active_pane_count(); ++i) {
                    const auto& p = app->panes[i];
                    if (p.openSession && p.openSession->summary.id == cmd.args[0])
                        have = std::max(have, ecs::model::newest_seq(p.openSession->messages));
                }
            if (want != 0 && have == want) {
                cmd.consume();
                return;
            }
            if (cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail(std::format("expect_live_caught_up {}: pane holds through {}, newest is {}", cmd.args[0], have, want));
            return;
        }
    }
};

// expect_mock_space_write <words...>: the mock server took this write
// ("rename <id> <name>", "role <id> <person_id> <ROLE>", ...). Retries a while.
struct HandleExpectMockSpaceWriteCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&, afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        if (cmd.is("expect_mock_space_write_none")) {
            const auto made = api::MockClient::space_writes();
            if (made.empty()) cmd.consume();
            else cmd.fail(std::format("expect_mock_space_write_none: {} write(s), first '{}'", made.size(), made[0]));
            return;
        }
        if (!cmd.is("expect_mock_space_write")) return;
        const std::string want = joined_args(cmd, 0);
        for (const auto& w : api::MockClient::space_writes())
            if (w == want) {
                cmd.consume();
                return;
            }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        std::string all;
        for (const auto& w : api::MockClient::space_writes()) all += (all.empty() ? "" : " | ") + w;
        cmd.fail(std::format("expect_mock_space_write: no '{}' (made: {})", want, all.empty() ? "none" : all));
    }
};

// mock_release_stream: streamed sends held by HANABI_MOCK_STREAM_HOLD go.
// expect_queued <session> <text...>: the session's queued (unsent) messages,
// oldest first, joined by " | " -- or `none`.
struct HandleQueueCommands : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&, afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        if (cmd.is("mock_release_stream")) {
            api::MockClient::release_streams();
            cmd.consume();
            return;
        }
        if (cmd.is("expect_queue_write")) {
            const std::string want = joined_args(cmd, 0);
            for (const auto& w : api::MockClient::queue_writes())
                if (w.find(want) != std::string::npos) { cmd.consume(); return; }
            if (cmd.frames_alive < kGiveUpFrame) { cmd.retry(); return; }
            std::string all;
            for (const auto& w : api::MockClient::queue_writes()) all += (all.empty() ? "" : " | ") + w;
            cmd.fail(std::format("expect_queue_write: no '{}' (made: {})", want, all.empty() ? "none" : all));
            return;
        }
        if (cmd.is("expect_no_queue_write")) {
            const std::string want = joined_args(cmd, 0);
            for (const auto& w : api::MockClient::queue_writes())
                if (w.find(want) != std::string::npos) {
                    cmd.fail(std::format("expect_no_queue_write: found '{}'", w));
                    return;
                }
            cmd.consume();
            return;
        }
        if (!cmd.is("expect_queued")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_queued requires <session> <text...|none>");
            return;
        }
        auto* app = ecs::find_singleton<ecs::AppComponent>();
        if (app == nullptr) return;
        std::string got;
        const api::Session* session = nullptr;
        for (const auto& pane : app->panes)
            if (pane.openSession && pane.openSession->summary.id == cmd.arg(0))
                session = &*pane.openSession;
        if (session == nullptr) session = app->transcriptCache.peek(cmd.arg(0));
        for (const auto& q : app->queue_rows(cmd.arg(0), session)) {
            if (!got.empty()) got += " | ";
            got += q.text;
        }
        if (got.empty()) got = "none";
        const std::string want = joined_args(cmd, 1);
        if (got == want) cmd.consume();
        // Queue jobs and their snapshots settle on workers. The shared
        // retry budget keeps a script from depending on which frame a
        // busy machine happened to schedule them in.
        else if (cmd.frames_alive < kGiveUpFrame) cmd.retry();
        else cmd.fail(std::format("expect_queued: '{}', expected '{}'", got, want));
    }
};

// faces_moving_reset / expect_faces_moving <on|off>: whether any Faces face played
// a moving frame since the reset (ui/status_mark.h).
struct HandleFacesMovingCommand : afterhours::System<afterhours::testing::PendingE2ECommand> {
    unsigned long base = 0;
    void for_each_with(afterhours::Entity&, afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        const auto& mo = hanabi::status_mark::faces_motion();
        if (cmd.is("faces_moving_reset")) {
            base = mo.movedDraws;
            cmd.consume();
            return;
        }
        if (!cmd.is("expect_faces_moving")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_faces_moving requires <on|off>");
            return;
        }
        const bool want = cmd.arg(0) == "on";
        const bool moved = mo.movedDraws > base;
        if (moved == want) cmd.consume();
        else cmd.fail(std::format("expect_faces_moving: faces {} since the reset, expected {}",
                                  moved ? "moved" : "did not move", want ? "on" : "off"));
    }
};

// set_session_state <sid> <running|idle|review|asking|waiting|blocked|paused|frozen> [quiet_seconds]
//   The catalog row says so now (and its last event was quiet_seconds ago,
//   default 0) -- what the next list landing would bring.
// expect_row_faces / expect_header_faces <sid> <animation|still> <face>
//   The sidebar row's Faces mark last frame: moving with that animation, or
//   still on that face (ui/face_marks.h names). Retries a while.
struct HandleRowFacesCommands : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&, afterhours::testing::PendingE2ECommand& cmd, float) override {
        if (cmd.is_consumed()) return;
        if (cmd.is("set_session_state")) {
            if (!cmd.has_args(2)) return cmd.fail("set_session_state <sid> <state> [quiet_seconds]");
            auto* app = ecs::find_singleton<ecs::AppComponent>();
            if (!app) return cmd.fail("set_session_state: no app");
            const std::string want = cmd.arg(1);
            const long quiet = cmd.args.size() > 2 ? std::stol(cmd.arg(2)) : 0;
            bool found = false;
            app->promote_cold(cmd.arg(0));
            for (auto& s : app->sessions) {
                if (s.id != cmd.arg(0)) continue;
                found = true;
                s.state = api::ThreadState::Parked;
                s.tag = api::ThreadTag::None;
                s.frozen = false;
                s.replies_paused = false;
                s.asking = false;
                if (want == "running") s.state = api::ThreadState::Running;
                else if (want == "review") s.tag = api::ThreadTag::Review;
                else if (want == "asking") s.asking = true;
                else if (want == "waiting") s.tag = api::ThreadTag::Waiting;
                else if (want == "blocked") s.tag = api::ThreadTag::Blocked;
                else if (want == "paused") s.replies_paused = true;
                else if (want == "frozen") s.frozen = true;
                else if (want != "idle") return cmd.fail("set_session_state: unknown state " + want);
                const std::int64_t nowMs = static_cast<std::int64_t>(std::time(nullptr)) * 1000;
                s.last_event_unix_ms = nowMs - quiet * 1000;
                s.updated_at = (nowMs - quiet * 1000) / 1000;
            }
            if (!found) return cmd.fail("set_session_state: no session " + cmd.arg(0));
            app->mark_session_catalog_changed();
            cmd.consume();
            return;
        }
        const bool header = cmd.is("expect_header_faces");
        if (!header && !cmd.is("expect_row_faces")) return;
        if (!cmd.has_args(3)) return cmd.fail("expect_row_faces <sid> <animation|still> <face>");
        const auto& seen = header ? hanabi::status_mark::header_marks_seen()
                                  : hanabi::status_mark::row_marks_seen();
        const auto it = seen.find(cmd.arg(0));
        std::string got = "nothing";
        if (it != seen.end()) {
            const auto& m = it->second.mark;
            got = it->second.moving && m.moves ? std::string(hanabi::faces::name_of(*m.moves)) + " " +
                                                     hanabi::faces::name_of(m.still)
                                               : std::string("still ") + hanabi::faces::name_of(m.still);
        }
        if (got == cmd.arg(1) + " " + cmd.arg(2)) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("{} {}: drew '{}', wanted '{} {}'", header ? "expect_header_faces" : "expect_row_faces", cmd.arg(0), got, cmd.arg(1), cmd.arg(2)));
    }
};

// mock_release_list: a catalog held by HANABI_MOCK_LIST_HOLD answers.
// expect_list_pending: that worker really is still out, so a script can't
// earn its pass from a catalog that quietly landed during the settle.
struct HandleMockReleaseListCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        if (cmd.is("mock_release_list")) {
            api::MockClient::release_list();
            cmd.consume();
            return;
        }
        if (!cmd.is("expect_list_pending")) return;
        ecs::AppComponent* app = app_component();
        if (app != nullptr && app->listPending &&
            app->listState == ecs::LoadState::Loading)
            cmd.consume();
        else
            cmd.fail("expect_list_pending: the catalog isn't still loading");
    }
};

// mock_release_archive: archive writes held by HANABI_MOCK_ARCHIVE_HOLD go.
struct HandleMockReleaseArchiveCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("mock_release_archive")) return;
        api::MockClient::release_archive_writes();
        cmd.consume();
    }
};

// open_bug_report: Help > Report a Bug, as the menu row does.
struct HandleOpenBugReportCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("open_bug_report")) return;
        auto* app = ecs::find_singleton<ecs::AppComponent>();
        if (app == nullptr) {
            cmd.fail("open_bug_report: no app");
            return;
        }
        ecs::open_bug_report(*app, "menu");
        cmd.consume();
    }
};

// refresh_list: ask for the catalogue again, the way a create or a stop does.
struct HandleRefreshListCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("refresh_list")) return;
        auto* app = ecs::find_singleton<ecs::AppComponent>();
        if (app == nullptr) {
            cmd.fail("refresh_list: no app");
            return;
        }
        app->requestListRefresh = true;
        cmd.consume();
    }
};

struct HandleExpectMockCreatedAtCallsCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_mock_created_at_calls")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_mock_created_at_calls requires <n>");
            return;
        }
        const int have = api::MockClient::created_at_calls().load();
        const int want = std::atoi(cmd.arg(0).c_str());
        if (have == want) {
            cmd.consume();
            return;
        }
        if (have < want && cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("mock backend saw {} creation-time read(s), expected {}",
                             have, want));
    }
};

// expect_mock_outbound_calls <n>: the mock backend has been asked to send,
// steer or create exactly <n> times since launch. Direct evidence that a
// refused request never reached the client, independent of any state the
// app keeps about it (the retry queue is a consequence, not the call).
struct HandleExpectMockOutboundCallsCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_mock_outbound_calls")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_mock_outbound_calls requires <n>");
            return;
        }
        const int have = api::MockClient::outbound_calls().load();
        const int want = std::atoi(cmd.arg(0).c_str());
        if (have == want) {
            cmd.consume();
            return;
        }
        if (have < want && cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("mock backend saw {} outbound call(s), expected {}",
                             have, want));
    }
};

// expect_font_face <alias> <weight> <real|fallback> [family]: what the font
// loader REGISTERED under a weight alias (`semibold` = `__default@semibold`,
// `regular` = `__default`), from its own report -- the weight of the face file
// it landed on, whether that was a fallback down the ladder, that the file
// loaded, and (optionally) which family the face came from -- so a script
// proves a heavier face is really behind the alias rather than reading pixels.
struct HandleExpectFontFaceCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        // expect_family_font_face <family> <weight>: the weighted base a
        // message body draws in, which the default-family report above
        // can't speak for.
        if (cmd.is("expect_family_font_face")) {
            if (!cmd.has_args(2)) {
                cmd.fail("expect_family_font_face requires <family> <weight>");
                return;
            }
            if (hanabi::fonts::family_weight_is_real(cmd.arg(0), cmd.arg(1))) {
                cmd.consume();
                return;
            }
            if (cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail(std::format(
                "family {} has no real {} face beside its message base",
                cmd.arg(0), cmd.arg(1)));
            return;
        }
        if (!cmd.is("expect_font_face")) return;
        if (!cmd.has_args(3)) {
            cmd.fail("expect_font_face requires <alias> <weight> <real|fallback> [family]");
            return;
        }
        const std::string alias = cmd.arg(0) == "regular"
                                      ? std::string(hanabi::fonts::kDefaultFontName)
                                      : std::string(hanabi::fonts::kDefaultFontName) + "@" + cmd.arg(0);
        const hanabi::fonts::AliasReport* found = nullptr;
        for (const auto& r : hanabi::fonts::report())
            if (r.plan.alias == alias) found = &r;
        std::string got = "(not registered)";
        bool ok = false;
        if (found != nullptr) {
            got = found->plan.weight + (found->plan.fallback ? " fallback" : " real") +
                  (found->loaded ? "" : " NOT LOADED") + " from " + found->family +
                  " " + found->plan.path;
            const bool wantFallback = cmd.arg(2) == "fallback";
            ok = found->loaded && found->plan.weight == cmd.arg(1) &&
                 found->plan.fallback == wantFallback &&
                 (cmd.args.size() < 4 || found->family == cmd.arg(3));
        }
        if (ok) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("font alias {} is [{}], expected {} {}{}", alias, got,
                             cmd.arg(1), cmd.arg(2),
                             cmd.args.size() >= 4 ? " from " + cmd.arg(3) : std::string()));
    }
};

// expect_drawable_glyph <hex> <yes|no>: whether any loaded face can draw
// the codepoint, which is the renderer's own fallback question.
struct HandleExpectDrawableGlyphCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_drawable_glyph")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_drawable_glyph requires <hex> <yes|no>");
            return;
        }
        const auto cp = static_cast<std::uint32_t>(
            std::stoul(cmd.arg(0), nullptr, 16));
        const bool have = hanabi::fonts::any_face_has_glyph(cp);
        if (have == (cmd.arg(1) == "yes")) { cmd.consume(); return; }
        cmd.fail(std::format("U+{:04X} drawable={}, wanted {}", cp, have,
                             cmd.arg(1)));
    }
};

// expect_title_emoji <cluster>: a chrome title drew this cluster as the
// platform's colour picture. The label's words can't say it -- they read
// the same over a robot and over a replacement diamond -- so this asks
// the cache the row, tab and header share whether the picture is
// resident. The screenshot beside it is what says the picture landed
// in the right place.
struct HandleExpectTitleEmojiCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_title_emoji")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_title_emoji requires <cluster>");
            return;
        }
        if (hanabi::title_emoji::loaded(cmd.arg(0))) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("no title emoji picture is resident for '{}'",
                             cmd.arg(0)));
    }
};

// expect_saved_views <id=name,...> <removed,...|->: the saved-view STORE, as
// records, in order -- the exact list a restart would read back, and the
// built-ins the reader deleted -- so a shelf-menu script asserts what was
// stored rather than what happens to be painted. A built-in reads by its id
// (home, blocked, ...); a saved view by its own id, which a script knows
// only through `sb_view_<id>` markers -- so for one made in the script, the
// name alone may be given as `*=Name`.
struct HandleExpectNotifyKindCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity& e,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        if (cmd.is("expect_finish_watch")) {
            if (!cmd.has_args(2)) { cmd.fail("expect_finish_watch requires <id> <on|off>"); return; }
            if (Settings::get().finish_watch(cmd.arg(0)) == (cmd.arg(1) == "on")) cmd.consume();
            else cmd.fail(std::format("expect_finish_watch {}: wanted {}", cmd.arg(0), cmd.arg(1)));
            return;
        }
        if (cmd.is("expect_triage")) {
            if (!cmd.has_args(2)) { cmd.fail("expect_triage requires <key> <on|off> [binding]"); return; }
            const bool on = Settings::get().get_triage_enabled(cmd.arg(0));
            const std::string binding = Settings::get().get_triage_binding(cmd.arg(0));
            if (on != (cmd.arg(1) == "on") ||
                (cmd.has_args(3) && binding != cmd.arg(2)))
                cmd.fail(std::format("expect_triage {}: {} '{}', wanted {} {}", cmd.arg(0),
                                     on ? "on" : "off", binding, cmd.arg(1),
                                     cmd.has_args(3) ? cmd.arg(2) : std::string()));
            else cmd.consume();
            return;
        }
        if (!cmd.is("expect_notify_kind")) return;
        if (!cmd.has_args(2) || (cmd.arg(1) != "on" && cmd.arg(1) != "off")) {
            cmd.fail("expect_notify_kind requires <finished|blocked|waiting> <on|off>");
            return;
        }
        const std::string& kind = cmd.arg(0);
        const Settings& s = Settings::get();
        const std::map<std::string, bool> values{
            {"finished", s.get_notify_finished()}, {"blocked", s.get_notify_blocked()},
            {"waiting", s.get_notify_waiting()}, {"updates", s.get_notify_updates()},
            {"show", s.get_notifications_enabled()}, {"chime", s.get_run_chime()},
            {"subagents", s.get_notify_subagents()}, {"quiet", s.notifications_are_quiet()},
            {"undo", s.can_undo_quiet()}, {"spoken", s.get_spoken_alerts()},
            {"spoken_blocked", s.get_spoken_blocked()},
            {"spoken_waiting", s.get_spoken_waiting()},
            {"spoken_finished", s.get_spoken_finished()},
            {"run_music", s.get_run_music()}, {"dock_badge", s.get_dock_badge()},
            {"menu_bar", s.get_menu_bar_counts()}};
        const bool on = values.count(kind) ? values.at(kind) : false;
        if (!values.count(kind)) {
            cmd.fail(std::format("expect_notify_kind: unknown kind '{}'", kind));
            return;
        }
        if (on == (cmd.arg(1) == "on")) {
            cmd.consume();
            return;
        }
        if (within::budget_open(e.id, cmd)) {
            cmd.retry();
            return;
        }
        within::fail_terminal(cmd, std::format("expect_notify_kind: {} is {}, expected {}", kind,
                                               on ? "on" : "off", cmd.arg(1)));
    }
};

struct HandleExpectConfirmQuitCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity& e,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_confirm_quit")) return;
        if (!cmd.has_args(1) || (cmd.arg(0) != "on" && cmd.arg(0) != "off")) {
            cmd.fail("expect_confirm_quit requires <on|off>");
            return;
        }
        const bool on = Settings::get().get_confirm_quit();
        if (on == (cmd.arg(0) == "on")) {
            cmd.consume();
            return;
        }
        if (within::budget_open(e.id, cmd)) {
            cmd.retry();
            return;
        }
        within::fail_terminal(cmd, std::format("expect_confirm_quit: the setting is {}, expected {}",
                                               on ? "on" : "off", cmd.arg(0)));
    }
};

struct HandleExpectLoginItemCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity& e,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_login_item")) return;
        const int want = !cmd.has_args(1) ? -1
                         : cmd.arg(0) == "unavailable" ? 0
                         : cmd.arg(0) == "off" ? 1
                         : cmd.arg(0) == "on" ? 2
                         : cmd.arg(0) == "approval" ? 3 : -1;
        if (want < 0) {
            cmd.fail("expect_login_item requires <unavailable|off|on|approval>");
            return;
        }
        if (native_login_item_status() == want) { cmd.consume(); return; }
        if (within::budget_open(e.id, cmd)) { cmd.retry(); return; }
        within::fail_terminal(cmd, std::format(
            "expect_login_item: status is {}, expected {}",
            native_login_item_status(), cmd.arg(0)));
    }
};

// quit_sheet_expect <open|closed> / quit_sheet_press <Quit|Cancel> /
// native_modal_heartbeat <on|off>: the quit confirmation as AppKit has
// it (resize_drive.h), never as the app remembers presenting it. `open`
// means exactly one window carries a visible attached sheet and that
// sheet holds the quit question -- its title, Quit, Cancel and the
// suppression checkbox -- so a free-floating modal panel, however
// focused, cannot pass it. Presses go to the real button by title.
//
// The wait is wall clock, because a sheet animates on the window server's
// schedule while the heartbeat and the display link race each other
// through frames. A failed expectation aborts any modal session before
// failing: the runner's request to quit can't escape one, and a hang
// would bury the diagnosis the assertion just made.
struct HandleQuitSheetCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    std::chrono::steady_clock::time_point started_{};

    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        const bool heartbeat = cmd.is("native_modal_heartbeat");
        const bool expect = cmd.is("quit_sheet_expect");
        const bool press = cmd.is("quit_sheet_press");
        if (!heartbeat && !expect && !press) return;
        const ecs::AppComponent* app = app_component();
        const std::string backend = app ? app->backend_label : std::string("none");
        if (!hanabi_native_has_window() || !native_mode_on() || backend != "mock") {
            cmd.fail(std::format(
                "{}: only under native_mode on with the mock backend in a real "
                "window (window={}, native_mode={}, backend='{}')",
                cmd.name, hanabi_native_has_window() ? "yes" : "no",
                native_mode_on() ? "on" : "off", backend));
            return;
        }
        if (heartbeat) {
            if (!cmd.has_args(1) || (cmd.arg(0) != "on" && cmd.arg(0) != "off")) {
                cmd.fail("native_modal_heartbeat requires <on|off>");
                return;
            }
            hanabi_native_modal_heartbeat(cmd.arg(0) == "on" ? 1 : 0);
            cmd.consume();
            return;
        }
        if (press) {
            if (!cmd.has_args(1)) {
                cmd.fail("quit_sheet_press requires <Quit|Cancel>");
                return;
            }
            if (hanabi_native_sheet_press(cmd.arg(0).c_str())) {
                cmd.consume();
                return;
            }
            char state[1024] = {};
            hanabi_native_sheet_state(state, sizeof(state));
            hanabi_native_abort_modal();
            within::fail_terminal(cmd, std::format("quit_sheet_press {}: no enabled button by that "
                                 "title in an attached sheet ({})",
                                 cmd.arg(0), state));
            return;
        }
        if (!cmd.has_args(1) || (cmd.arg(0) != "open" && cmd.arg(0) != "closed")) {
            cmd.fail("quit_sheet_expect requires <open|closed>");
            return;
        }
        if (cmd.start_running(15.0f)) started_ = std::chrono::steady_clock::now();
        char raw[1024] = {};
        const int sheets = hanabi_native_sheet_state(raw, sizeof(raw));
        const std::string state(raw);
        const bool open = sheets == 1 &&
                          state.find("sheet_visible=1") != std::string::npos &&
                          state.find("Quit") != std::string::npos &&
                          state.find("Cancel") != std::string::npos &&
                          state.find("Don't ask again") != std::string::npos &&
                          state.find("All its windows will close") != std::string::npos;
        if (open == (cmd.arg(0) == "open") &&
            (cmd.arg(0) == "open" || sheets == 0)) {
            std::printf("[quit-sheet] %s: %s\n", cmd.arg(0).c_str(), raw);
            std::fflush(stdout);
            cmd.consume();
            return;
        }
        const double elapsed = std::chrono::duration<double>(
                                   std::chrono::steady_clock::now() - started_)
                                   .count();
        cmd.report_progress(std::format("quit_sheet_expect {} after {:.1f}s: {}",
                                        cmd.arg(0), elapsed, state));
        if (elapsed < 5.0) return;
        hanabi_native_abort_modal();
        within::fail_terminal(cmd, std::format("quit_sheet_expect {}: AppKit has {} -- a sheet "
                             "attached to the window is the only presentation "
                             "the reader can't miss",
                             cmd.arg(0), state));
    }
};

struct HandleExpectSavedViewsCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    static std::string joined(const hanabi::views::Store& store) {
        std::string out;
        for (const auto& v : store.all()) {
            if (!out.empty()) out += ",";
            out += v.id + "=" + v.name;
        }
        return out;
    }
    static bool matches(const std::string& want, const hanabi::views::Store& store) {
        std::vector<std::string> parts;
        std::string cur;
        for (char c : want) {
            if (c == ',') { parts.push_back(cur); cur.clear(); } else cur += c;
        }
        parts.push_back(cur);
        if (want.empty()) parts.clear();
        const auto& all = store.all();
        if (parts.size() != all.size()) return false;
        for (std::size_t i = 0; i < all.size(); ++i) {
            const auto eq = parts[i].find('=');
            const std::string id = eq == std::string::npos ? parts[i] : parts[i].substr(0, eq);
            const std::string name = eq == std::string::npos ? std::string() : parts[i].substr(eq + 1);
            if (id != "*" && id != all[i].id) return false;
            if (!name.empty() && name != all[i].name) return false;
        }
        return true;
    }
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_saved_views")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_saved_views requires <id=name,...> <removed,...|->");
            return;
        }
        // The runner whitespace-splits a custom command's tokens as typed,
        // quotes included: a name with a space arrives as several args. The
        // removed list is the LAST arg; everything before it, re-joined with
        // spaces and stripped of a matching quote pair (joined_args' rule), is
        // the expectation.
        const std::string wantRemoved = cmd.arg(cmd.args.size() - 1);
        std::string wantViews;
        for (std::size_t i = 0; i + 1 < cmd.args.size(); ++i) {
            if (!wantViews.empty()) wantViews.push_back(' ');
            wantViews += cmd.arg(i);
        }
        if (wantViews.size() >= 2 &&
            ((wantViews.front() == '"' && wantViews.back() == '"') ||
             (wantViews.front() == '\'' && wantViews.back() == '\'')))
            wantViews = wantViews.substr(1, wantViews.size() - 2);
        const auto& store = Settings::get().saved_views();
        std::string removed;
        for (const auto& r : store.removed_built_ins()) {
            if (!removed.empty()) removed += ",";
            removed += r;
        }
        if (removed.empty()) removed = "-";
        if (matches(wantViews, store) && removed == wantRemoved) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("saved views are [{}] removed [{}], expected [{}] removed [{}]",
                             joined(store), removed, wantViews, wantRemoved));
    }
};

// expect_backend_tuning <id> <model|-> <effort|->: the mock session's OWN
// tuning as the backend holds it after a patch_session_options -- the
// receipt that the change reached the session (and the right one), read
// from the client, not from the chip. `-` = no pin.
struct HandleExpectBackendTuningCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_backend_tuning")) return;
        if (!cmd.has_args(3)) {
            cmd.fail("expect_backend_tuning requires <id> <model|-> <effort|->");
            return;
        }
        ecs::AppComponent* app = app_component();
        if (app == nullptr || !app->client) {
            cmd.fail("expect_backend_tuning: no client");
            return;
        }
        const auto r = app->client->get_session(cmd.arg(0));
        std::string model = "-", effort = "-";
        if (r.ok) {
            if (r.value.model.model_pinned) model = r.value.model.requested;
            if (!r.value.model.requested_effort.empty()) effort = r.value.model.requested_effort;
        }
        if (r.ok && model == cmd.arg(1) && effort == cmd.arg(2)) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("backend tuning for '{}' is model={} effort={}, expected {} {}",
                             cmd.arg(0), model, effort, cmd.arg(1), cmd.arg(2)));
    }
};

// expect_backend_compaction <id> <pending|none> [<sends>] [within=<frames>]:
// the backend's view -- whether the session's pending-compaction slot is
// filled (the authoritative "queued") -- and, optionally, how many compact
// commands reached it (the transport count). The two are asserted
// SEPARATELY on purpose: a send that reached the server is not a queued
// compaction. `within=` widens the retry budget past the shared 24 frames
// for a receipt that follows a WORKER the script just released (the mock's
// held send polls its latch at 5 ms; under load 24 frames is not enough
// and the state honestly still reads Sending) -- waiting on the receipt,
// bounded, instead of a frame count.
struct HandleExpectBackendCompactionCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity& e,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_backend_compaction")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_backend_compaction requires <id> <pending|none> [<sends>]");
            return;
        }
        ecs::AppComponent* app = app_component();
        if (app == nullptr || !app->client) {
            cmd.fail("expect_backend_compaction: no client");
            return;
        }
        std::optional<std::string> wantSends;
        for (std::size_t i = 2; i < cmd.args.size(); ++i) {
            const std::string& a = cmd.arg(i);
            if (a.rfind("within=", 0) != 0) wantSends = a;
        }
        const auto r = app->client->get_session(cmd.arg(0));
        const std::string state =
            r.ok ? (r.value.pending_compaction ? "pending" : "none") : "unknown";
        const int sends = static_cast<int>(api::MockClient::compact_sends().size());
        const bool sendsOk = !wantSends || std::to_string(sends) == *wantSends;
        if (r.ok && state == cmd.arg(1) && sendsOk) {
            cmd.consume();
            return;
        }
        if (within::budget_open(e.id, cmd)) {
            cmd.retry();
            return;
        }
        within::fail_terminal(
            cmd, std::format("backend compaction for '{}' is {} with {} send(s), expected {}{} "
                             "(within {} frames)",
                             cmd.arg(0), state, sends, cmd.arg(1),
                             wantSends ? " " + *wantSends : std::string(),
                             within::budget_for(e.id, cmd)));
    }
};

// expect_compaction_keys_equal: every compact command the backend saw
// carried the SAME idempotency key (one gesture, retried), and at least one.
struct HandleExpectCompactionKeysEqualCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_compaction_keys_equal")) return;
        const auto& sends = api::MockClient::compact_sends();
        if (sends.empty()) {
            cmd.fail("expect_compaction_keys_equal: no compact command reached the backend");
            return;
        }
        for (const auto& r : sends) {
            if (r.idempotency_key.empty() || r.idempotency_key != sends.front().idempotency_key) {
                cmd.fail(std::format("compaction keys differ across {} send(s): '{}' vs '{}'",
                                     sends.size(), sends.front().idempotency_key,
                                     r.idempotency_key));
                return;
            }
        }
        cmd.consume();
    }
};

// dump_last_press: the pointer pipeline's decision on the last press frame
// (after HandleClicks) -- hot / active / focus winners by debug name, the
// press point, and every listener whose `down` was set. A rect containing
// the point is not dispatch; this is.
// release_compact_send / hold_compact_send: let the mock's held compact
// send(s) complete / re-arm the hold for the next send (pairs with
// HANABI_MOCK_COMPACT_SEND_HOLD=latch). The release is a level, not a
// one-shot token.
struct HandleReleaseCompactSendCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        if (cmd.is("release_compact_send")) {
            api::MockClient::release_compact_send();
            cmd.consume();
            return;
        }
        if (cmd.is("hold_compact_send")) {
            api::MockClient::arm_compact_send_hold();
            cmd.consume();
            return;
        }
    }
};

// dump_popover_flags: the app's popover state as the frame sees it.
struct HandleDumpPopoverFlagsCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("dump_popover_flags")) return;
        ecs::AppComponent* app = app_component();
        if (app == nullptr) {
            cmd.fail("dump_popover_flags: no app");
            return;
        }
        const std::string sid = app->pane().selectedId;
        const auto* g = app->compaction_gesture(sid);
        const bool slot = app->pane().openSession && app->pane().openSession->pending_compaction;
        std::printf("[E2E] dump_popover_flags: contextPopoverOpen=%d contextPopoverSession='%s' "
                    "detailsExpanded=%d composerPopoverPane=%d focusedPane=%d selected='%s' "
                    "modelPopoverOpen=%d escape=%d | compaction: request=%d inFlight=%s future=%d "
                    "gesture=%s paneSlot=%d transferQueued=%d\n",
                    app->contextPopoverOpen ? 1 : 0, app->contextPopoverSession.c_str(),
                    app->contextDetailsExpanded ? 1 : 0, app->composerPopoverPane,
                    app->focusedPane, sid.c_str(), app->modelPopoverOpen ? 1 : 0,
                    static_cast<int>(app->escape), app->requestCompaction ? 1 : 0,
                    app->compactionInFlight ? app->compactionInFlight->sessionId.c_str() : "-",
                    app->compactionFuture.valid() ? 1 : 0,
                    g ? std::to_string(static_cast<int>(g->outcome)).c_str() : "-", slot ? 1 : 0,
                    app->transfer && app->transfer->compactQueued.load() ? 1 : 0);
        std::printf("[E2E] dump_popover_flags: mock sends=%zu keysSeen=%zu holdBegun=%d holdEnded=%d "
                    "released=%d\n",
                    api::MockClient::compact_sends().size(),
                    api::MockClient::compact_keys_seen().size(),
                    api::MockClient::compact_send_hold_begun().load(),
                    api::MockClient::compact_send_hold_ended().load(),
                    api::MockClient::compact_send_release().load() ? 1 : 0);
        cmd.consume();
    }
};

// Freshness of an imm entity: frames since it was last BUILT (0 = this
// frame). The library retains an unbuilt entity for ui_retire_grace_frames
// (90), rect and label intact, so a name match alone can be a ghost -- the
// parent's hypothesis for the two Context anomalies.
inline long e2e_frames_since_built(afterhours::EntityID id) {
    for (const auto& [_, record] : afterhours::ui::imm::existing_ui_elements)
        if (record.id == id)
            return static_cast<long>(afterhours::ui::imm::ui_build_frame) -
                   static_cast<long>(record.last_built_frame);
    return -1;  // not an imm-built element
}

// dump_text_owners <text>: every entity whose label CONTAINS the text, with
// id, freshness, rendered flag, hide flags and parent -- to tell a live
// label from a retained ghost when a text assertion reads the wrong one.
struct HandleDumpTextOwnersCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("dump_text_owners")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("dump_text_owners requires <text>");
            return;
        }
        const std::string needle = joined_args(cmd, 0);  // quotes stripped, spaces kept
        int found = 0;
        for (const auto& e :
             afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
            if (!e || !e->has<afterhours::ui::UIComponent>() ||
                !e->has<afterhours::ui::HasLabel>())
                continue;
            const std::string& label = e->get<afterhours::ui::HasLabel>().label;
            if (label.find(needle) == std::string::npos) continue;
            ++found;
            const auto& cmp = e->get<afterhours::ui::UIComponent>();
            const std::string name = e->has<afterhours::ui::UIComponentDebug>()
                                         ? e->get<afterhours::ui::UIComponentDebug>().name()
                                         : std::string("<unnamed>");
            std::printf("[E2E] dump_text_owners '%s': id=%d name=%s builtAgo=%ld rendered=%d "
                        "ShouldHide=%d cmp.should_hide=%d parent=%d rect=%.0f,%.0f %.0fx%.0f "
                        "label='%s'\n",
                        needle.c_str(), static_cast<int>(e->id), name.c_str(),
                        e2e_frames_since_built(e->id), cmp.was_rendered_to_screen ? 1 : 0,
                        e->has<afterhours::ui::ShouldHide>() ? 1 : 0, cmp.should_hide ? 1 : 0,
                        static_cast<int>(cmp.parent), cmp.rect().x, cmp.rect().y,
                        cmp.rect().width, cmp.rect().height, label.c_str());
        }
        if (found == 0) std::printf("[E2E] dump_text_owners '%s': none\n", needle.c_str());
        cmd.consume();
    }
};

// dump_focusable <name>: the five predicates HandleTabbing's can_be_focused
// applies to an entity -- listener, skip-when-tabbing, should-hide (entity
// and component), rendered, input allowed -- plus the components that
// decide them. The trace said the row never entered focused_ids; this says
// which predicate kept it out.
struct HandleDumpFocusableCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("dump_focusable")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("dump_focusable requires <name>");
            return;
        }
        auto* ctx = afterhours::EntityHelper::get_singleton_cmp<UIContext<InputAction>>();
        const std::string& name = cmd.arg(0);
        int found = 0;
        for (const auto& e :
             afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
            if (!e || !e->has<afterhours::ui::UIComponent>() ||
                !e->has<afterhours::ui::UIComponentDebug>())
                continue;
            if (e->get<afterhours::ui::UIComponentDebug>().name() != name) continue;
            ++found;
            const auto& cmp = e->get<afterhours::ui::UIComponent>();
            std::printf("[E2E] dump_focusable '%s' id=%d builtAgo=%ld hot=%d focus=%d "
                        "listener=%d drag=%d skipTab=%d "
                        "ShouldHide=%d cmp.should_hide=%d rendered=%d allowed=%d "
                        "inCluster=%d labelDisabled=%d parent=%d layer=%d\n",
                        name.c_str(), static_cast<int>(e->id), e2e_frames_since_built(e->id),
                        ctx && ctx->hot_id == e->id ? 1 : 0,
                        ctx && ctx->focus_id == e->id ? 1 : 0,
                        e->has<afterhours::ui::HasClickListener>() ? 1 : 0,
                        e->has<afterhours::ui::HasDragListener>() ? 1 : 0,
                        e->has<afterhours::ui::SkipWhenTabbing>() ? 1 : 0,
                        e->has<afterhours::ui::ShouldHide>() ? 1 : 0, cmp.should_hide ? 1 : 0,
                        cmp.was_rendered_to_screen ? 1 : 0,
                        ctx && ctx->is_input_allowed(e->id) ? 1 : 0,
                        e->has<afterhours::ui::InFocusCluster>() ? 1 : 0,
                        e->has<afterhours::ui::IsDisabled>()
                            ? 1
                            : 0,
                        static_cast<int>(cmp.parent), cmp.render_layer);
        }
        if (found == 0) std::printf("[E2E] dump_focusable '%s': no such entity\n", name.c_str());
        cmd.consume();
    }
};

struct HandleDumpMessageMenuCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("dump_message_menu")) return;
        ecs::AppComponent* app = app_component();
        if (app == nullptr) {
            cmd.fail("dump_message_menu: no app");
            return;
        }
        std::printf("[E2E] dump_message_menu: open=%d session='%s' message='%s' link='%s' url='%s' "
                    "nativeTried=%d "
                    "nativeScope='%s' nativeGen=%llu nativeOpenScope='%s' adapterBusy=%d "
                    "adapterGen=%llu clipboardGen=%llu clipboardLen=%zu\n",
                    app->messageMenuOpen ? 1 : 0, app->messageMenuSessionId.c_str(),
                    app->messageMenuMessageId.c_str(), app->messageMenuLinkId.c_str(),
                    app->messageMenuLinkUrl.c_str(), app->messageMenuNativeTried ? 1 : 0,
                    app->messageMenuNativeScope.c_str(),
                    static_cast<unsigned long long>(app->nativeMessageMenu.generation),
                    app->nativeMessageMenu.scope.c_str(), hanabi::native_menu::busy() ? 1 : 0,
                    static_cast<unsigned long long>(hanabi::native_menu::current_generation()),
                    static_cast<unsigned long long>(hanabi::clipboard::test_probe().generation),
                    hanabi::clipboard::test_probe().text.size());
        cmd.consume();
    }
};

struct HandleExpectMessageMenuLinkCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_message_menu_link")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("expect_message_menu_link requires <link id> or -");
            return;
        }
        const ecs::AppComponent* app = app_component();
        const std::string& want = cmd.arg(0);
        const std::string got = app == nullptr ? std::string("(no app)")
                                : app->messageMenuOpen ? app->messageMenuLinkId
                                                       : std::string("(menu closed)");
        const bool ok = app != nullptr && app->messageMenuOpen &&
                        (want == "-" ? app->messageMenuLinkId.empty() : app->messageMenuLinkId == want);
        if (ok) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("expect_message_menu_link: bound link is '{}', expected '{}'", got, want));
    }
};

struct HandleExpectLinkOpenedCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        const bool reset = cmd.is("reset_link_opened");
        if (cmd.is_consumed() || (!cmd.is("expect_link_opened") && !reset)) return;
        if (reset) {
            hanabi::links::last_opened().clear();
            cmd.consume();
            return;
        }
        const std::string want = joined_args(cmd, 0);
        const std::string& got = hanabi::links::last_opened();
        if (got == want) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("expect_link_opened: last external open is '{}', expected '{}'", got,
                             want));
    }
};

struct HandleExpectTabStateCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity& e,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_tab")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_tab requires <session id> <kept|preview|pinned|unpinned|absent>");
            return;
        }
        const std::string& id = cmd.arg(0);
        const std::string& want = cmd.arg(1);
        std::string actual = "absent";
        if (auto* strip = ecs::find_singleton<ecs::TabStripComponent>()) {
            for (auto tabId : strip->tabOrder) {
                auto o = afterhours::EntityHelper::getEntityForID(tabId);
                if (!o.valid() || !o->has<ecs::Tab>() || o->get<ecs::Tab>().sessionId != id)
                    continue;
                const ecs::Tab& tab = o->get<ecs::Tab>();
                actual = tab.pinned ? "pinned" : tab.keptOpen ? "kept" : "preview";
                break;
            }
        }
        const bool ok = want == actual || (want == "kept" && actual == "pinned") ||
                        (want == "unpinned" && (actual == "kept" || actual == "preview"));
        if (ok) {
            cmd.consume();
            return;
        }
        if (within::budget_open(e.id, cmd)) {
            cmd.retry();
            return;
        }
        within::fail_terminal(cmd, std::format("expect_tab: '{}' is {}, expected {}", id, actual, want));
    }
};

struct HandleTabKeepFlashCommands
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity& e,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed()) return;
        if (cmd.is("tab_keep_flash_advance")) {
            if (!cmd.has_args(1)) {
                cmd.fail("tab_keep_flash_advance requires <seconds>");
                return;
            }
            if (!hanabi::ui_clock::advance_test_offset(cmd.arg(0))) {
                cmd.fail(std::format("tab_keep_flash_advance: '{}' is not a finite non-negative number of seconds "
                                     "within the test clock's range",
                                     cmd.arg(0)));
                return;
            }
            cmd.consume();
            return;
        }
        if (cmd.is("reduce_motion_override")) {
            if (!cmd.has_args(1) || (cmd.arg(0) != "on" && cmd.arg(0) != "off" && cmd.arg(0) != "clear")) {
                cmd.fail("reduce_motion_override requires <on|off|clear>");
                return;
            }
            if (cmd.arg(0) == "clear") hanabi::ui_clock::reduce_motion_override().reset();
            else hanabi::ui_clock::reduce_motion_override() = cmd.arg(0) == "on";
            cmd.consume();
            return;
        }
        if (!cmd.is("expect_tab_keep_flash")) return;
        if (!cmd.has_args(2) || (cmd.arg(1) != "lit" && cmd.arg(1) != "resting")) {
            cmd.fail("expect_tab_keep_flash requires <session id> <lit|resting>");
            return;
        }
        hanabi::tab_keep_flash::store().sweep(hanabi::ui_clock::now_seconds());
        const bool lit = hanabi::tab_keep_flash::store().is_lit(cmd.arg(0));
        if (lit == (cmd.arg(1) == "lit")) {
            cmd.consume();
            return;
        }
        if (within::budget_open(e.id, cmd)) {
            cmd.retry();
            return;
        }
        within::fail_terminal(cmd, std::format("expect_tab_keep_flash: '{}' is {}, expected {}", cmd.arg(0),
                                               lit ? "lit" : "resting", cmd.arg(1)));
    }
};

struct HandleExpectStarredCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_starred")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_starred requires <session id> <yes|no>");
            return;
        }
        const ecs::AppComponent* app = app_component();
        const api::SessionSummary* s = app ? app->find_summary(cmd.arg(0)) : nullptr;
        const bool starred = s != nullptr && s->starred;
        const bool want = cmd.arg(1) == "yes";
        if (s != nullptr && starred == want) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("expect_starred: '{}' is {}, expected {}", cmd.arg(0),
                             s == nullptr ? "unknown" : (starred ? "yes" : "no"), cmd.arg(1)));
    }
};

// expect_settlement <id> <active|manual|idle|linked-change>: the
// settlement decision for one catalog row, reason included. The rows on
// screen say where a thread landed; this says why, which is the half a
// screenshot can't tell an idle settlement from a manual one by.
struct HandleExpectSettlementCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_settlement")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_settlement requires <session id> <active|manual|idle|linked-change>");
            return;
        }
        const ecs::AppComponent* app = app_component();
        const api::SessionSummary* s = app ? app->find_summary(cmd.arg(0)) : nullptr;
        const std::string got =
            s == nullptr ? "unknown"
                         : hanabi::settlement::reason_name(
                               ecs::settlement_of_thread(*app, *s).reason);
        if (got == cmd.arg(1)) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("expect_settlement: '{}' is {}, expected {}",
                             cmd.arg(0), got, cmd.arg(1)));
    }
};

struct HandleExpectCachedCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity& e,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_cached")) return;
        if (!cmd.has_args(1)) {
            within::fail_terminal(
                cmd, "expect_cached requires <session id> [min=N|messages=N|absent] [within=F]");
            return;
        }
        int wantMessages = 1;
        int exactMessages = -1;
        bool absent = false;
        for (std::size_t i = 1; i < cmd.args.size(); ++i) {
            if (cmd.arg(i).rfind("min=", 0) == 0)
                wantMessages = std::atoi(cmd.arg(i).c_str() + 4);
            else if (cmd.arg(i).rfind("messages=", 0) == 0)
                exactMessages = std::atoi(cmd.arg(i).c_str() + 9);
            else if (cmd.arg(i) == "absent")
                absent = true;
        }
        const ecs::AppComponent* app = app_component();
        const api::Session* held = app != nullptr ? app->transcriptCache.peek(cmd.arg(0)) : nullptr;
        const int have = held != nullptr ? static_cast<int>(held->messages.size()) : -1;
        const bool ok = absent ? have < 0
                               : exactMessages >= 0 ? have == exactMessages
                                                    : have >= wantMessages;
        if (ok) {
            cmd.consume();
            return;
        }
        if (within::budget_open(e.id, cmd)) {
            cmd.retry();
            return;
        }
        within::fail_terminal(
            cmd,
            std::format("expect_cached: '{}' cached with {} message(s), expected {}", cmd.arg(0),
                        have,
                        absent ? std::string("absent")
                               : exactMessages >= 0
                                     ? "exactly " + std::to_string(exactMessages)
                                     : ">= " + std::to_string(wantMessages)));
    }
};

struct HandleExpectTextDrawnCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity& e,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_text_drawn")) return;
        std::string want;
        for (std::size_t i = 0; i < cmd.args.size(); ++i) {
            if (cmd.arg(i).rfind("within=", 0) == 0) continue;
            if (!want.empty()) want.push_back(' ');
            want += cmd.arg(i);
        }
        if (want.size() >= 2 && ((want.front() == '"' && want.back() == '"') ||
                                 (want.front() == '\'' && want.back() == '\'')))
            want = want.substr(1, want.size() - 2);
        if (want.empty()) {
            within::fail_terminal(cmd, "expect_text_drawn requires <text> [within=F]");
            return;
        }
        if (cmd.seen_render < 0) {
            cmd.seen_render = 0;
            cmd.retry();
            return;
        }
        auto* pcr = afterhours::EntityHelper::get_singleton_cmp<
            afterhours::window_manager::ProvidesCurrentResolution>();
        const float vw = pcr ? static_cast<float>(pcr->width()) : 1280.f;
        const float vh = pcr ? static_cast<float>(pcr->height()) : 720.f;
        const std::string firstWord = want.substr(0, want.find(' '));
        std::string near;
        for (const auto& ent : afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
            if (!ent || !ent->has<afterhours::ui::UIComponent>() ||
                !ent->has<afterhours::ui::HasLabel>())
                continue;
            const auto& cmp = ent->get<afterhours::ui::UIComponent>();
            if (!cmp.was_rendered_to_screen || cmp.should_hide || ent->has<afterhours::ui::ShouldHide>())
                continue;
            RectangleType vis = afterhours::testing::ui_commands::get_screen_rect(*ent);
            const auto [hasClip, clip] = afterhours::ui::detail::compute_intersected_clip_rect(*ent);
            if (hasClip) vis = afterhours::ui::detail::intersect_rects(vis, clip);
            const bool onScreen = vis.width >= 1.f && vis.height >= 1.f && vis.x + vis.width > 0 &&
                                  vis.y + vis.height > 0 && vis.x < vw && vis.y < vh;
            if (!onScreen) continue;
            const std::string& label = ent->get<afterhours::ui::HasLabel>().label;
            if (label.find(want) != std::string::npos) {
                cmd.consume();
                return;
            }
            if (!firstWord.empty() && label.find(firstWord) != std::string::npos)
                near += "\n  | " + label;
        }
        if (within::budget_open(e.id, cmd)) {
            cmd.retry();
            return;
        }
        within::fail_terminal(
            cmd, std::format("expect_text_drawn: '{}' was not in any rendered label within the budget; "
                             "rendered labels containing '{}':{}",
                             want, firstWord, near.empty() ? " (none)" : near));
    }
};

struct HandleDetachThreadCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("detach_thread")) return;
        if (!cmd.has_args(1)) {
            cmd.fail("detach_thread requires <session id>");
            return;
        }
        ecs::AppComponent* app = app_component();
        auto* strip = ecs::find_singleton<ecs::TabStripComponent>();
        if (app == nullptr || strip == nullptr) {
            cmd.fail("detach_thread: no app / tab strip");
            return;
        }
        if (ecs::model::request_close(*strip, *app, cmd.arg(0), ecs::model::CloseIntent::Forced) !=
            ecs::model::CloseOutcome::Absent) {
            cmd.consume();
            return;
        }
        cmd.fail(std::format("detach_thread: '{}' has no tab", cmd.arg(0)));
    }
};

struct HandleExpectHaltCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity& e,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_halt")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_halt requires <session id> <own|clear|contained|marked> [attempts=N]");
            return;
        }
        const ecs::AppComponent* app = app_component();
        const api::Session* s = app ? app->session_with_messages(cmd.arg(0)) : nullptr;
        std::string state = "unattached";
        if (s != nullptr) {
            const auto o = hanabi::halt::Observation::from_state(cmd.arg(0), s->halted,
                                                                 s->halted_by, s->halted_reason);
            state = o.contained() ? "contained" : o.own_mark ? "marked" : o.own_halted ? "own" : "clear";
        }
        bool attemptsOk = true;
        std::string attemptsWhy;
        for (std::size_t i = 2; i < cmd.args.size(); ++i) {
            const std::string& a = cmd.arg(i);
            if (a.rfind("attempts=", 0) == 0) {
                const int want = std::atoi(a.c_str() + 9);
                const int got = api::MockClient::halt_attempts().load();
                if (got != want) {
                    attemptsOk = false;
                    attemptsWhy = std::format("attempts {} (expected {})", got, want);
                }
            }
        }
        if (state == cmd.arg(1) && attemptsOk) {
            cmd.consume();
            return;
        }
        if (within::budget_open(e.id, cmd)) {
            cmd.retry();
            return;
        }
        within::fail_terminal(
            cmd, std::format("expect_halt: '{}' is {}, expected {}{}", cmd.arg(0), state, cmd.arg(1),
                             attemptsWhy.empty() ? "" : "; " + attemptsWhy));
    }
};

struct HandleExpectAccessCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_access")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_access requires <session id> <owner|write|read|none|unknown> [halt=yes|no]");
            return;
        }
        const ecs::AppComponent* app = app_component();
        const api::Session* s = app ? app->session_with_messages(cmd.arg(0)) : nullptr;
        std::string access = "unattached";
        std::string halt = "unattached";
        if (s != nullptr) {
            switch (s->access) {
                case api::SessionAccess::Owner: access = "owner"; break;
                case api::SessionAccess::Write: access = "write"; break;
                case api::SessionAccess::Read: access = "read"; break;
                case api::SessionAccess::None: access = "none"; break;
                case api::SessionAccess::Unknown: access = "unknown"; break;
            }
            halt = s->can_halt ? "yes" : "no";
        }
        bool haltOk = true;
        std::string wantHalt;
        for (std::size_t i = 2; i < cmd.args.size(); ++i)
            if (cmd.arg(i).rfind("halt=", 0) == 0) {
                wantHalt = cmd.arg(i).substr(5);
                haltOk = halt == wantHalt;
            }
        if (access == cmd.arg(1) && haltOk) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("expect_access: '{}' is {} halt={}, expected {}{}", cmd.arg(0), access,
                             halt, cmd.arg(1), wantHalt.empty() ? "" : " halt=" + wantHalt));
    }
};

struct HandleDumpLastPressCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("dump_last_press")) return;
        const ecs::LastPress& lp = ecs::last_press();
        if (!lp.seen) {
            std::printf("[E2E] dump_last_press: no press seen yet\n");
        } else {
            std::printf("[E2E] dump_last_press: frame=%d at=%.0f,%.0f hot=%s(%d) active=%s(%d) "
                        "focus=%s(%d) down=[%s]\n",
                        lp.frame, lp.x, lp.y, lp.hotName.c_str(), static_cast<int>(lp.hot),
                        lp.activeName.c_str(), static_cast<int>(lp.active),
                        lp.focusName.c_str(), static_cast<int>(lp.focus), lp.downNames.c_str());
        }
        cmd.consume();
    }
};

struct HandleExpectOutboxRetryCountCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_outbox_retry_count")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_outbox_retry_count requires <id> <n>");
            return;
        }
        ecs::AppComponent* app = app_component();
        if (app == nullptr) {
            cmd.fail("expect_outbox_retry_count: no app");
            return;
        }
        const auto have = app->outboxRetry.count_for(cmd.arg(0));
        const auto want = static_cast<std::size_t>(std::atoi(cmd.arg(1).c_str()));
        if (have == want) {
            cmd.consume();
            return;
        }
        // A retry that WOULD be scheduled is scheduled on the loader's tick
        // that consumes the request; give it the same grace every other
        // assertion gets before calling the count wrong.
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("retry queue holds {} for '{}', expected {}", have,
                             cmd.arg(0), want));
    }
};

struct HandleExpectInkTextCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    std::uint64_t ticket_ = 0;
    int ticketLine_ = -1;

    void for_each_with(afterhours::Entity& e,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_ink_text")) return;
        std::string want;
        int minInk = 20;
        std::string part;  // "", "top" or "bottom": which half of the box to read
        for (std::size_t i = 0; i < cmd.args.size(); ++i) {
            if (cmd.arg(i).rfind("within=", 0) == 0) continue;
            if (cmd.arg(i).rfind("min=", 0) == 0) {
                minInk = std::atoi(cmd.arg(i).c_str() + 4);
                continue;
            }
            if (cmd.arg(i).rfind("part=", 0) == 0) {
                part = cmd.arg(i).substr(5);
                continue;
            }
            if (!want.empty()) want.push_back(' ');
            want += cmd.arg(i);
        }
        if (want.size() >= 2 && ((want.front() == '"' && want.back() == '"') ||
                                 (want.front() == '\'' && want.back() == '\'')))
            want = want.substr(1, want.size() - 2);
        if (want.empty()) {
            within::fail_terminal(cmd, "expect_ink_text requires <text> [min=N] [part=top|bottom] [within=F]");
            return;
        }
        if (cmd.seen_render < 0) {
            cmd.seen_render = 0;
            cmd.retry();
            return;
        }
        if (ticketLine_ != cmd.line_number) {
            ticketLine_ = cmd.line_number;
            ticket_ = hanabi::latency::request_frame();
            cmd.retry();
            return;
        }
        const hanabi::latency::Frame* frame = hanabi::latency::frame_for(ticket_);
        if (frame == nullptr) {
            if (within::budget_open(e.id, cmd)) {
                cmd.retry();
                return;
            }
            within::fail_terminal(cmd, "expect_ink_text: no frame came back from the renderer");
            return;
        }
        std::optional<RectangleType> box;
        for (const auto& ent : afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
            if (!ent || !ent->has<afterhours::ui::UIComponent>() ||
                !ent->has<afterhours::ui::HasLabel>())
                continue;
            const auto& cmp = ent->get<afterhours::ui::UIComponent>();
            if (!cmp.was_rendered_to_screen || cmp.should_hide || ent->has<afterhours::ui::ShouldHide>())
                continue;
            if (ent->get<afterhours::ui::HasLabel>().label.find(want) == std::string::npos) continue;
            RectangleType vis = afterhours::testing::ui_commands::get_screen_rect(*ent);
            const auto [hasClip, clip] = afterhours::ui::detail::compute_intersected_clip_rect(*ent);
            if (hasClip) vis = afterhours::ui::detail::intersect_rects(vis, clip);
            if (vis.width >= 1.f && vis.height >= 1.f) {
                box = vis;
                break;
            }
        }
        int ink = -1;
        if (box) {
            const int scale = std::max(1, afterhours::graphics::render_scale());
            RectangleType read = *box;
            if (part == "bottom") {
                read.y += read.height * 0.5f;
                read.height *= 0.5f;
            } else if (part == "top") {
                read.height *= 0.5f;
            }
            const auto crop = frame->crop(static_cast<int>(read.x) * scale, static_cast<int>(read.y) * scale,
                                          static_cast<int>(read.width) * scale,
                                          static_cast<int>(read.height) * scale);
            ink = crop.ink();
            if (ink >= minInk) {
                ticketLine_ = -1;
                cmd.consume();
                return;
            }
        }
        if (within::budget_open(e.id, cmd)) {
            ticket_ = hanabi::latency::request_frame();
            cmd.retry();
            return;
        }
        ticketLine_ = -1;
        within::fail_terminal(
            cmd, box ? std::format("expect_ink_text '{}': {} ink pixels in its {}x{} box, wanted >= {}", want,
                                   ink, static_cast<int>(box->width), static_cast<int>(box->height), minInk)
                     : std::format("expect_ink_text '{}': no rendered label carries that text", want));
    }
};


// A debug name here is a KIND, not an identity: the bounds baseline and the
// soak ledger count widgets by it, so rows do not get per-session names just
// to please a script. The library's lookups refuse an ambiguous name now
// (rightly -- first-in-id-order tested whatever happened to be first), so a
// script that means the kind says which quantifier it means:
//   assert_all_ui <name> <props>  every rendered one satisfies them
//   assert_any_ui <name> <props>  at least one does (a text= pick, a y=)
//   click_top_ui / hover_top_ui / mouse_down_top_ui <name>
//                                 the topmost clickable one, then leftmost
// All of them resolve through the library's own candidate and property
// code, so they cannot drift from assert_ui.
struct HandleUiKindCommands
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        namespace uc = afterhours::testing::ui_commands;
        const bool assertAll = cmd.is("assert_all_ui");
        const bool assertAny = cmd.is("assert_any_ui");
        const bool click = cmd.is("click_top_ui");
        const bool hover = cmd.is("hover_top_ui");
        const bool down = cmd.is("mouse_down_top_ui");
        if (cmd.is_consumed() || !(assertAll || assertAny || click || hover || down))
            return;
        if (!cmd.has_args(1)) {
            cmd.fail(std::format("{} requires <name>", cmd.name));
            return;
        }
        if (afterhours::testing::render_checkpoint_pending(cmd)) return;
        const std::string name = cmd.arg(0);
        auto candidates = uc::resolve_ui_candidates(
            name, -1, uc::UIMatchKind::DebugName,
            (assertAll || assertAny) ? uc::UIVisibility::Rendered
                                     : uc::UIVisibility::Clickable);
        if (candidates.empty()) {
            if (cmd.frames_alive < kGiveUpFrame) {
                cmd.retry();
                return;
            }
            cmd.fail(std::format("{}: no widget named '{}'", cmd.name, name));
            return;
        }
        if (assertAll || assertAny) {
            std::string firstError;
            int satisfying = 0;
            for (auto& entity : candidates) {
                std::string error;
                for (std::size_t i = 1; i < cmd.args.size() && error.empty(); ++i) {
                    std::string prop, expected;
                    if (!uc::parse_prop_assertion(cmd.args[i], prop, expected)) {
                        cmd.fail(std::format("{}: malformed assertion '{}'",
                                             cmd.name, cmd.args[i]));
                        return;
                    }
                    error = uc::check_ui_property(entity, prop, expected);
                }
                if (error.empty()) ++satisfying;
                else if (firstError.empty()) firstError = error;
            }
            const bool ok = assertAll
                                ? satisfying == static_cast<int>(candidates.size())
                                : satisfying > 0;
            if (ok) {
                cmd.consume();
                return;
            }
            cmd.retry_with(std::format("{} '{}': {} of {} satisfy it ({})",
                                       cmd.name, name, satisfying,
                                       candidates.size(), firstError));
            return;
        }
        afterhours::Entity* best = nullptr;
        RectangleType bestRect{};
        for (auto& entity : candidates) {
            const RectangleType r = uc::get_screen_rect(entity);
            if (best == nullptr || r.y < bestRect.y - 0.5f ||
                (std::fabs(r.y - bestRect.y) <= 0.5f && r.x < bestRect.x)) {
                best = &entity.get();
                bestRect = r;
            }
        }
        const auto centre = uc::visible_center(*best);
        if (click) {
            afterhours::testing::test_input::simulate_click(centre->x, centre->y);
        } else {
            afterhours::testing::platform_input::set_mouse_position(centre->x,
                                                                     centre->y);
            if (down) {
                auto& m = afterhours::testing::input_injector::detail::mouse;
                m.left_down = true;
                m.just_pressed = true;
                m.press_frames = 0;
                m.auto_release = false;
                m.active = true;
            }
        }
        cmd.consume();
    }
};


// expect_live_input_text <name> "<text>": expect_input_text for the copy
// the most recent build produced. The library resolves inputs at Any
// visibility, so a composer retired in grace (90 frames) still matches its
// old name and the lookup reads ambiguous; scoping can't help a script
// either, because the parser refuses an argument after quoted text.
struct HandleExpectLiveInputTextCommand
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    void for_each_with(afterhours::Entity&,
                       afterhours::testing::PendingE2ECommand& cmd,
                       float) override {
        if (cmd.is_consumed() || !cmd.is("expect_live_input_text")) return;
        if (!cmd.has_args(2)) {
            cmd.fail("expect_live_input_text requires <name> <text>");
            return;
        }
        const std::string want = joined_args(cmd, 1);
        std::optional<std::string> actual;
        for (const auto& e :
             afterhours::ui::UICollectionHolder::get().collection.get_entities()) {
            if (!e || !e->has<afterhours::ui::UIComponentDebug>() ||
                e->get<afterhours::ui::UIComponentDebug>().name() != cmd.arg(0) ||
                !built_last_frame(e->id))
                continue;
            if (e->has<afterhours::text_input::HasTextInputState>())
                actual = e->get<afterhours::text_input::HasTextInputState>().text();
            else if (e->has<afterhours::text_input::HasTextAreaState>())
                actual = e->get<afterhours::text_input::HasTextAreaState>().text();
        }
        if (actual.has_value() && *actual == want) {
            cmd.consume();
            return;
        }
        if (cmd.frames_alive < kGiveUpFrame) {
            cmd.retry();
            return;
        }
        cmd.fail(std::format("expect_live_input_text '{}': live text is '{}', expected '{}'",
                             cmd.arg(0), actual.value_or("<none>"), want));
    }
};

#include "caret_probe_commands.h"
#include "tab_stripe_commands.h"
#include "pane_zoom_commands.h"
#include "tab_fuzz_commands.h"
#include "soak_commands.h"
#include "plugin_commands.h"

inline void register_hanabi_commands(afterhours::SystemManager& sm) {
    sm.register_update_system(std::make_unique<HandleUiKindCommands>());
    sm.register_update_system(std::make_unique<HandlePluginCommands>());
    sm.register_update_system(std::make_unique<HandleExpectLiveInputTextCommand>());
    sm.register_update_system(std::make_unique<HandlePerfWindowCommand>());
    sm.register_update_system(std::make_unique<HandleWatchInkCommand>());
    sm.register_update_system(std::make_unique<HandleExpectInkTextCommand>());
    sm.register_update_system(std::make_unique<HandleExpectTabStripeJoinCommand>());
    sm.register_update_system(std::make_unique<HandleExpectLatencyCommand>());
    sm.register_update_system(std::make_unique<HandleRequireThreadCommand>());
    sm.register_update_system(std::make_unique<HandleExpectPaletteTallyCommand>());
    sm.register_update_system(
        std::make_unique<HandleExpectNotFocusedCommand>());
    sm.register_update_system(std::make_unique<HandleClickLinkCommand>());
    sm.register_update_system(std::make_unique<HandleExpectPanesCommand>());
    sm.register_update_system(std::make_unique<HandleExpectPaneIdentityCommand>());
    sm.register_update_system(std::make_unique<HandleSplitTabCommand>());
    sm.register_update_system(std::make_unique<HandleMoveTabCommand>());
    sm.register_update_system(std::make_unique<HandleExpectGroupsCommand>());
    sm.register_update_system(std::make_unique<HandleExpectLayoutCommand>());
    sm.register_update_system(std::make_unique<HandlePanePinchCommand>());
    sm.register_update_system(std::make_unique<HandleZoomClockCommand>());
    sm.register_update_system(std::make_unique<HandleExpectPaneZoomCommand>());
    sm.register_update_system(std::make_unique<HandleExpectPaneZoomPortalCommand>());
    sm.register_update_system(std::make_unique<HandleTabFuzzCommand>());
    sm.register_update_system(std::make_unique<HandleSoakCommand>());
    sm.register_update_system(std::make_unique<HandleExpectCaretAlignedCommand>());
    sm.register_update_system(std::make_unique<HandleClickTextByteCommand>());
    sm.register_update_system(std::make_unique<HandleResetClipboardCommand>());
    sm.register_update_system(std::make_unique<HandleSetClipboardCommand>());
    sm.register_update_system(std::make_unique<HandleExpectClipboardCommand>());
    sm.register_update_system(std::make_unique<HandleExpectOutboxCommand>());
    sm.register_update_system(std::make_unique<HandleSeedCacheCommand>());
    sm.register_update_system(std::make_unique<HandleRetentionFixtureCommand>());
    sm.register_update_system(std::make_unique<HandleForceSendCommand>());
    sm.register_update_system(std::make_unique<HandleSeedOutboxCommand>());
    sm.register_update_system(std::make_unique<HandleOutboxRestoreAgainCommand>());
    sm.register_update_system(std::make_unique<HandleReloadSettingsCommand>());
    sm.register_update_system(std::make_unique<HandleExpectSettingsBurstCommand>());
    sm.register_update_system(std::make_unique<HandleSeedSearchIndexCommand>());
    sm.register_update_system(std::make_unique<HandleExpectSearchIndexCeilingCommand>());
    sm.register_update_system(std::make_unique<HandleExpectToastCommand>());
    sm.register_update_system(std::make_unique<HandleExpectOutboxAttachmentCommand>());
    sm.register_update_system(std::make_unique<HandleExpectOutboxRetryCountCommand>());
    sm.register_update_system(std::make_unique<HandleExpectBackendTuningCommand>());
    sm.register_update_system(std::make_unique<HandleExpectBackendCompactionCommand>());
    sm.register_update_system(std::make_unique<HandleExpectCompactionKeysEqualCommand>());
    sm.register_update_system(std::make_unique<HandleDumpLastPressCommand>());
    sm.register_update_system(std::make_unique<HandleReleaseCompactSendCommand>());
    sm.register_update_system(std::make_unique<HandleDumpPopoverFlagsCommand>());
    sm.register_update_system(std::make_unique<HandleDumpFocusableCommand>());
    sm.register_update_system(std::make_unique<HandleDumpTextOwnersCommand>());
    sm.register_update_system(std::make_unique<HandleDumpMessageMenuCommand>());
    sm.register_update_system(std::make_unique<HandleExpectTabStateCommand>());
    sm.register_update_system(std::make_unique<HandleTabKeepFlashCommands>());
    sm.register_update_system(std::make_unique<HandleExpectStarredCommand>());
    sm.register_update_system(std::make_unique<HandleExpectSettlementCommand>());
    sm.register_update_system(std::make_unique<HandleExpectLinkOpenedCommand>());
    sm.register_update_system(std::make_unique<HandleExpectMessageMenuLinkCommand>());
    sm.register_update_system(std::make_unique<HandleExpectHaltCommand>());
    sm.register_update_system(std::make_unique<HandleExpectAccessCommand>());
    sm.register_update_system(std::make_unique<HandleReleaseHaltObserveCommand>());
    sm.register_update_system(std::make_unique<HandleScrollTrackpadCommand>());
    sm.register_update_system(std::make_unique<HandleReleaseStreamDemoCommand>());
    sm.register_update_system(std::make_unique<HandleStreamTokenCommand>());
    sm.register_update_system(std::make_unique<HandleClearMockJournalCommand>());
    sm.register_update_system(std::make_unique<HandleDropMemoryCacheCommand>());
    sm.register_update_system(std::make_unique<HandleExpectSoundCommand>());
    sm.register_update_system(std::make_unique<HandleOpenThreadCommand>());
    sm.register_update_system(std::make_unique<HandleSettingsFileCommand>());
    sm.register_update_system(std::make_unique<HandleExpectBackgroundCommand>());
    sm.register_update_system(std::make_unique<HandleExpectNotifyKindCommand>());
    sm.register_update_system(std::make_unique<HandleExpectMockJournalCommand>());
    sm.register_update_system(std::make_unique<HandleExpectSavedViewsCommand>());
    sm.register_update_system(std::make_unique<HandleExpectConfirmQuitCommand>());
    sm.register_update_system(std::make_unique<HandleExpectLoginItemCommand>());
    sm.register_update_system(std::make_unique<HandleExpectFontFaceCommand>());
    sm.register_update_system(std::make_unique<HandleExpectDrawableGlyphCommand>());
    sm.register_update_system(std::make_unique<HandleExpectTitleEmojiCommand>());
    sm.register_update_system(std::make_unique<HandleExpectMockOutboundCallsCommand>());
    sm.register_update_system(std::make_unique<HandleExpectMockCreatedAtCallsCommand>());
    sm.register_update_system(std::make_unique<HandleRefreshListCommand>());
    sm.register_update_system(std::make_unique<HandleHoldModifierCommand>());
    sm.register_update_system(std::make_unique<HandleExpectMockIssueArgCommand>());
    sm.register_update_system(std::make_unique<HandleOpenBugReportCommand>());
    sm.register_update_system(std::make_unique<HandleExpectOverlayWriteCommand>());
    sm.register_update_system(std::make_unique<HandleOverlayNegativeCommands>());
    sm.register_update_system(std::make_unique<HandlePressCaptureHotkeyCommand>());
    sm.register_update_system(std::make_unique<HandleFileDropCommands>());
    sm.register_update_system(std::make_unique<HandleExpectCreateTitleCommand>());
    sm.register_update_system(std::make_unique<HandleExpectDraftContainsCommand>());
    sm.register_update_system(std::make_unique<HandleExpectCreateAutocompactCommand>());
    sm.register_update_system(std::make_unique<HandleExpectMockResolveHasCommand>());
    sm.register_update_system(std::make_unique<HandleExpectRowOrderCommand>());
    sm.register_update_system(std::make_unique<HandleRefreshWebPinsCommand>());
    sm.register_update_system(std::make_unique<HandleMockWebArchiveCommand>());
    sm.register_update_system(std::make_unique<HandleMockReleaseListCommand>());
    sm.register_update_system(std::make_unique<HandleMockReleaseArchiveCommand>());
    sm.register_update_system(std::make_unique<HandleFacesMovingCommand>());
    sm.register_update_system(std::make_unique<HandleQueueCommands>());
    sm.register_update_system(std::make_unique<HandleExpectMockSpaceWriteCommand>());
    sm.register_update_system(std::make_unique<HandleMockLiveCommands>());
    sm.register_update_system(std::make_unique<HandleRowFacesCommands>());
    sm.register_update_system(std::make_unique<HandleExpectMockCreateSensitiveCommand>());
    sm.register_update_system(std::make_unique<HandleExpectMockCreateBornSensitiveCommand>());
    sm.register_update_system(std::make_unique<HandleOpenCompanionCommand>());
    sm.register_update_system(std::make_unique<HandleExpectScrollYCommand>());
    sm.register_update_system(std::make_unique<HandleExpectFileCommand>());
    sm.register_update_system(std::make_unique<HandleExpectCacheWipedCommand>());
    sm.register_update_system(std::make_unique<HandleExpectCachedCommand>());
    sm.register_update_system(std::make_unique<HandleDetachThreadCommand>());
    sm.register_update_system(std::make_unique<HandleExpectTextDrawnCommand>());
    sm.register_update_system(std::make_unique<HandleSeedReplyDraftCommand>());
    sm.register_update_system(std::make_unique<HandleExpectReplyDraftCommand>());
    sm.register_update_system(std::make_unique<HandleSubmitThenFocusCommand>());
    sm.register_update_system(std::make_unique<HandleSubmitThenRetargetCommand>());
    sm.register_update_system(std::make_unique<HandleReleaseCompactionCommand>());
    sm.register_update_system(std::make_unique<HandleReleaseDormantHistoryCommand>());
    sm.register_update_system(std::make_unique<HandleKickoffThenFocusCommand>());
    sm.register_update_system(std::make_unique<HandleExpectBackendMessageCommand>());
    sm.register_update_system(std::make_unique<HandleExpectUploadCancelledCommand>());
    sm.register_update_system(std::make_unique<HandleExpectBackendStateCommand>());
    sm.register_update_system(std::make_unique<HandleExpectNoUiCommand>());
    sm.register_update_system(std::make_unique<HandleExpectOpenCommand>());
    sm.register_update_system(std::make_unique<HandleNativeModeCommand>());
    sm.register_update_system(std::make_unique<HandleNativeMouseCommand>());
    sm.register_update_system(std::make_unique<HandleNativeClickTargetCommand>());
    sm.register_update_system(std::make_unique<HandleNativeDragResizeCommand>());
    sm.register_update_system(std::make_unique<HandleNativeDragCommands>());
    sm.register_update_system(std::make_unique<HandleNativeKeyCommand>());
    sm.register_update_system(std::make_unique<HandleExpectContentSizeCommand>());
    sm.register_update_system(std::make_unique<HandleWindowedSmokeCommand>());
    sm.register_update_system(std::make_unique<HandleCaptureReceiptCommand>());
    sm.register_update_system(std::make_unique<HandleCaptureMarkerCommand>());
    sm.register_update_system(std::make_unique<HandlePresentedCommand>());
    sm.register_update_system(std::make_unique<HandleNativeMenuInjectCommand>());
    sm.register_update_system(std::make_unique<HandleNativeMenuWalkCommand>());
    sm.register_update_system(std::make_unique<HandleSnoozePromptInjectCommand>());
    sm.register_update_system(std::make_unique<HandleQuitSheetCommand>());
    sm.register_update_system(std::make_unique<HandleSnoozeStoreExpectCommand>());
    sm.register_update_system(std::make_unique<HandleExpectUiRowsJoinCommand>());
    sm.register_update_system(std::make_unique<HandleExpectUiRelCommand>());
    sm.register_update_system(std::make_unique<HandleExpectLabelFitsCommand>());
    sm.register_update_system(std::make_unique<HandleExpectTextLeftOfCommand>());
    sm.register_update_system(std::make_unique<HandleUiMarkCommands>());
    sm.register_update_system(std::make_unique<HandleDoubleClickWordCommand>());
    sm.register_update_system(std::make_unique<HandleHoverUICommand>());
    sm.register_update_system(std::make_unique<HandleMouseDownUICommand>());
    sm.register_update_system(
        std::make_unique<HandleExpectChildrenInsideCommand>());
    sm.register_update_system(std::make_unique<HandleExpectA11yCommand>());
    sm.register_update_system(std::make_unique<HandleExpectNoA11yCommand>());
    sm.register_update_system(std::make_unique<HandleA11yPressCommand>());
    sm.register_update_system(
        std::make_unique<HandleExpectA11yPressRefusedCommand>());
    sm.register_update_system(std::make_unique<HandleExpectHitTargetsCommand>());
    sm.register_update_system(std::make_unique<HandleExpectTooltipsCommand>());
}

}  // namespace hanabi::e2e
