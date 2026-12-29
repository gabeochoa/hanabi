// The row menu and the menus beside it.
//
// Split out of sidebar_unit.cpp for build speed: the methods here
// are unchanged, and a one-line edit now recompiles this unit rather
// than every method the class draws with. docs/perf/BUILD_SPEED.md has
// the measurements.
#include "system_prelude.h"
#include "ui_imports.h"  // hanabi::ui::div, not the library's (check_div_routing.py)
#include "system_units.h"
#include "sidebar_system.h"
#include "thread_actions.h"

namespace ecs {

void SidebarSystem::render_row_menu(UIContext<InputAction>& ctx, Entity& uiRoot,
                     AppComponent& app) {
    if (!app.rowMenuOpen) return;
    // A new OPENING (a different target than the one the native state
    // was built for) resets the native arm, whichever site set
    // rowMenuOpen -- the sidebar row, the home card, the view shelf.
    {
        const std::string want = !app.rowMenuViewId.empty()
                                     ? "view:" + app.rowMenuViewId
                                     : "session:" + app.rowMenuSessionId;
        if (app.rowMenuNativeScope != want) {
            if (app.nativeRowMenu.open())
                hanabi::native_menu::cancel(app.nativeRowMenu.generation);
            app.nativeRowMenu.clear();
            app.rowMenuNativeTried = false;
            app.rowMenuNativeScope = want;
        }
    }
    if (app.rowMenuViewId.rfind(kFolderMenuPrefix, 0) == 0) {
        render_folder_menu(ctx, uiRoot, app);
        return;
    }
    if (app.rowMenuViewId == kSavedMenuId) {
        render_saved_menu(ctx, uiRoot, app);
        return;
    }
    if (app.rowMenuViewId == kManageMenuId) {
        render_manage_menu(ctx, uiRoot, app);
        return;
    }
    if (app.rowMenuViewId == kListMenuId) {
        render_list_menu(ctx, uiRoot, app);
        return;
    }
    if (app.rowMenuViewId == kBulkMoveMenuId) {
        render_bulk_move_menu(ctx, uiRoot, app);
        return;
    }
    if (app.rowMenuViewId.rfind(kSpaceMenuPrefix, 0) == 0) {
        render_space_menu(ctx, uiRoot, app);
        return;
    }
    if (!app.rowMenuViewId.empty()) {
        render_view_menu(ctx, uiRoot, app);
        return;
    }
    const api::SessionSummary* target = app.find_summary(app.rowMenuSessionId);
    if (target == nullptr) {
        if (!app.nativeRowMenu.open())
            hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, -1);
        app.close_row_menu();
        return;
    }
    render_thread_menu(ctx, uiRoot, app, *target);
}

// The builder and the dispatch stay where the row menu always had
// them, with the menu's own rendering between the two. That is the
// order a reader meets them in, and it means a verb somebody adds to
// either half lands in the half it belongs to rather than in a copy.
namespace thread_actions {
namespace {

    // The verb behind a row, kept beside the items rather than on
    // them: the menu item is what AppKit and the drawn menu share, and
    // what a pick means in this app isn't theirs to know.
    enum class Action {
        Open,
        OpenPinned,
        OpenSplit,
        Rename,
        Fork,
        OpenForkSource,
        Copy,
        Share,
        Pin,
        ExportClipboard,
        OpenWeb,
        Archive,
        Settle,
        Sound,
        Theme,
        Snooze,
        ResetOrder,
        Halt,
        HaltSubtree,
        Resume,
        MoveSpace,
        MoveFolder,
        Companion,
        DeleteChat,
        Divider,  // a group hairline; never activates
    };
    struct Built {
        std::vector<hanabi::surface::MenuItem> items;
        std::vector<Action> actions;  // one a row, in the same order
        std::string targetId;
        std::string orderKey;
    };

bool run_built(AppComponent& app, const Built& built,
               const std::string& pickedAction);

Built build(AppComponent& app, const api::SessionSummary& targetRow,
            const std::string& orderKey) {
    const api::SessionSummary* target = &targetRow;
    Built built;
    built.targetId = target->id;
    built.orderKey = orderKey;
    std::vector<Action>& actions = built.actions;
    std::vector<hanabi::surface::MenuItem>& items = built.items;
    std::string haltSubtreeLabel;
    // Every row carries a stable action_id: the native menu's pick lands a
    // frame or more after this list was built, and is resolved against
    // the SNAPSHOT the menu opened with, by id -- never by index into
    // this frame's vector. A toggle's id names its DIRECTION ("archive" /
    // "unarchive"), so a pick made under the old state is refused if the
    // state changed underneath rather than inverting the new one.
    const auto add = [&](const char* label, const char* name, Action a,
                         const char* actionId, bool disabled = false,
                         bool destructive = false) {
        hanabi::surface::MenuItem m{label, name, destructive, disabled};
        m.action_id = actionId;
        items.push_back(std::move(m));
        actions.push_back(a);
    };
    const auto divider = [&](const char* name) {
        items.push_back(hanabi::surface::MenuItem::divider(name));
        actions.push_back(Action::Divider);
    };
    const bool alreadyOpen = [&] {
        const auto* strip = find_singleton<TabStripComponent>();
        return strip != nullptr && model::session_is_open(*strip, target->id);
    }();
    add("Open", "row_menu_open", Action::Open, "open");
    add("Open & Pin", "row_menu_open_pin", Action::OpenPinned, "open_pin");
    divider("row_menu_divider_open");
    add("Open in Split", "row_menu_open_split", Action::OpenSplit, "open_split", alreadyOpen);
    // The Companion's roster lives here rather than as a fifth header
    // glyph. It needs the conversation open, because the roster reads
    // what that conversation produced.
    const bool providerChat = api::chat_provider::is_id(target->id);
    const api::Client* owner = app.client_for(target->id);
    if (!providerChat)
        add("Companion", "row_menu_companion", Action::Companion, "companion",
            !alreadyOpen);
    divider("row_menu_divider_split");
    add("Rename\xe2\x80\xa6", "row_menu_rename", Action::Rename, "rename",
        !(owner && owner->supports_rename()));
    add("Fork Session", "row_menu_fork", Action::Fork, "fork",
        !(owner && owner->supports_fork()));
    // The way back. The catalog carries a fork's provenance and nothing
    // drew it, so a fork whose source's tab had closed was a dead end --
    // the reader had to remember a title and go searching. Absent rather
    // than dimmed on a session that isn't a fork, the way the combined
    // archive row is absent once archived. No catalog lookup for the
    // source's title, and none to decide whether to offer it: the source
    // may be archived or unlisted, and opening a named session already
    // outruns the list.
    if (!api::fork_source_of(*target).empty())
        add("Open Fork Source", "row_menu_open_fork_source",
            Action::OpenForkSource, "open_fork_source");
    divider("row_menu_divider_rename");
    const bool webBase = model::has_web_base(app.webBaseUrl);
    {
        hanabi::surface::MenuItem m{"Copy", "row_menu_copy", false, false};
        m.action_id = "copy";
        const auto leaf = [&](const char* label, const char* dbg, const char* id, bool off) {
            hanabi::surface::MenuLeaf l;
            l.label = label;
            l.debug_name = dbg;
            l.action_id = id;
            l.disabled = off;
            m.children.push_back(std::move(l));
        };
        leaf("Copy Title", "row_menu_copy_title", "copy_title", target->title.empty());
        if (!providerChat)
            leaf("Copy Weblink", "row_menu_copy_weblink", "copy_weblink", !webBase);
        leaf("Copy Deeplink", "row_menu_copy_deeplink", "copy_deeplink", false);
        leaf("Copy Session ID", "row_menu_copy_id", "copy_id", false);
        items.push_back(std::move(m));
        actions.push_back(Action::Copy);
    }
    if (!providerChat) {
        add("Share\xe2\x80\xa6", "row_menu_share", Action::Share, "share");
        add("Open in Web", "row_menu_open_web", Action::OpenWeb, "open_web", !webBase);
    }
    divider("row_menu_divider_copy");
    add("Export to Clipboard", "row_menu_export_clipboard", Action::ExportClipboard,
        "export_clipboard", app.session_with_messages(target->id) == nullptr);
    divider("row_menu_divider_export");
    if (const api::Session* attached = app.session_with_messages(target->id);
        attached != nullptr && owner && owner->supports_halt()) {
        const auto observed = hanabi::halt::Observation::from_state(
            target->id, attached->halted, attached->halted_by, attached->halted_reason);
        const auto rows = hanabi::halt::rows_for(
            observed, api::session_may_halt(*attached), attached->sub_agents.size());
        const bool busy = app.halt_in_flight_for(target->id);
        if (rows.resume) add("Resume", "row_menu_resume", Action::Resume, "resume", busy);
        if (rows.halt) add("Halt", "row_menu_halt", Action::Halt, "halt", busy);
        if (rows.halt_subtree) {
            const std::size_t n = attached->sub_agents.size();
            haltSubtreeLabel = n == 1 ? std::string("Halt with 1 Sub-agent")
                                      : "Halt with " + std::to_string(n) + " Sub-agents";
            add(haltSubtreeLabel.c_str(), "row_menu_halt_subtree", Action::HaltSubtree,
                "halt_subtree", busy);
        }
        if (rows.any()) divider("row_menu_divider_halt");
    }
    add(target->starred ? "Unpin" : "Pin", "row_menu_pin", Action::Pin,
        target->starred ? "unpin" : "pin");
    {
        const int soundNow = Settings::get().get_sound_override(target->id);
        hanabi::surface::MenuItem m{"Notifications", "row_menu_notifications", false, false};
        m.action_id = "notifications";
        const auto leaf = [&](const char* label, const char* dbg, const char* id, bool off) {
            hanabi::surface::MenuLeaf l;
            l.label = label;
            l.debug_name = dbg;
            l.action_id = id;
            l.disabled = off;
            m.children.push_back(std::move(l));
        };
        leaf(target->muted ? "Unmute" : "Mute", "row_menu_mute",
             target->muted ? "unmute" : "mute", false);
        // The one-shot finish watch, in the direction it would move, so a
        // pick made under an old snapshot is refused rather than inverted.
        leaf(Settings::get().finish_watch(target->id)
                 ? "Don't notify me when finished"
                 : "Notify me when finished",
             "row_menu_finish_watch",
             Settings::get().finish_watch(target->id) ? "finish_watch_off"
                                                      : "finish_watch_on",
             false);
        m.children.push_back(hanabi::surface::MenuLeaf::divider("row_menu_sound_divider"));
        for (const hanabi::session_sound::Tone t : hanabi::session_sound::kMenuOrder) {
            hanabi::surface::MenuLeaf l;
            l.label = hanabi::session_sound::menu_label(t, Settings::get().get_notification_sound());
            l.debug_name = hanabi::session_sound::debug_name(t);
            l.action_id = hanabi::session_sound::action_id(t);
            l.disabled = hanabi::session_sound::to_int(t) == soundNow;
            m.children.push_back(std::move(l));
        }
        items.push_back(std::move(m));
        actions.push_back(Action::Sound);
    }
    {
        const hanabi::session_theme::Choice now =
            hanabi::session_theme::parse(Settings::get().get_session_theme(target->id));
        hanabi::surface::MenuItem m{"Theme", "row_menu_theme", false, false};
        m.action_id = "theme";
        const auto leaf = [&](const std::string& label, const std::string& dbg, const std::string& key,
                              bool off) {
            hanabi::surface::MenuLeaf l;
            l.label = label;
            l.debug_name = dbg;
            l.action_id = hanabi::session_theme::action_id(key);
            l.disabled = off;
            m.children.push_back(std::move(l));
        };
        leaf("Default", "row_menu_theme_inherit", "inherit", now.inherits());
        for (const auto& preset : hanabi::theme_presets::kPresets) {
            const bool current =
                now.palette == preset.key ||
                (now.palette.empty() && now.mode == preset.key);
            leaf(preset.label, std::string("row_menu_theme_") + preset.key,
                 preset.key, current);
        }
        m.children.push_back(hanabi::surface::MenuLeaf::divider("row_menu_theme_divider"));
        leaf("App accent", "row_menu_theme_accent_inherit", "accent-inherit", now.accent.empty());
        for (const theme::Swatch& s : theme::kAccentSwatches)
            leaf(s.label, std::string("row_menu_theme_") + s.key, s.key, now.accent == s.key);
        items.push_back(std::move(m));
        actions.push_back(Action::Theme);
    }
    if (owner && owner->supports_inbox_state()) {
        const auto snoozed = app.snooze_of(target->id);
        const std::int64_t inboxNow = capture_clock::inbox_now();
        const auto rowDue = hanabi::snooze_menu::due_at(
            snoozed ? std::optional<std::int64_t>(snoozed->snoozed_until) : std::nullopt,
            snoozed ? snoozed->snoozed_at : std::nullopt, inboxNow,
            {target->last_event_unix_ms, target->last_run_complete_unix_ms});
        items.push_back(hanabi::snooze_menu::to_menu_item<hanabi::surface::MenuItem, hanabi::surface::MenuLeaf>(hanabi::snooze_menu::item(
            rowDue, inboxNow, "row_menu_snooze",
            !app.snooze_available() || app.snooze_busy(target->id),
            hanabi::native_snooze_prompt::available())));
        actions.push_back(Action::Snooze);
    }
    // Move to Space (the reference's refile): a submenu of the viewer's
    // Spaces, and out of every Space when the thread is in one.
    if (owner && owner->supports_refile() && !app.spaces.empty()) {
        hanabi::surface::MenuItem m{"Move to Space", "row_menu_move_space", false,
                                    !app.refiles.empty()};
        m.action_id = "move_space";
        const std::string current = target->space_group.rfind("space:", 0) == 0
                                        ? target->space_group.substr(6)
                                        : std::string();
        int k = 0;
        for (const auto& sp : app.spaces) {
            hanabi::surface::MenuLeaf leaf;
            leaf.label = sp.name.empty() ? std::string("Space") : sp.name;
            leaf.debug_name = "row_menu_move_space_" + std::to_string(k++);
            leaf.action_id = "space:" + sp.id;
            leaf.disabled = sp.id == current;
            m.children.push_back(std::move(leaf));
        }
        if (!current.empty()) {
            m.children.push_back(hanabi::surface::MenuLeaf::divider("row_menu_move_space_div"));
            hanabi::surface::MenuLeaf out;
            out.label = "Out of its Space";
            out.debug_name = "row_menu_move_space_out";
            out.action_id = "space:none";
            m.children.push_back(std::move(out));
        }
        items.push_back(std::move(m));
        actions.push_back(Action::MoveSpace);
    }
    // Move to Folder: the viewer's web-app folders, a new one, and out of
    // its folder when it is in one.
    if (!providerChat && app.client && app.client->supports_web_routes()) {
        hanabi::surface::MenuItem m{"Move to Folder", "row_menu_move_folder", false, false};
        m.action_id = "move_folder";
        const std::string current = target->web_folder.rfind("folder:", 0) == 0
                                        ? target->web_folder.substr(7)
                                        : std::string();
        int k = 0;
        for (const auto& f : app.webFolders.folders) {
            hanabi::surface::MenuLeaf leaf;
            leaf.label = f.name;
            leaf.debug_name = "row_menu_move_folder_" + std::to_string(k++);
            leaf.action_id = "folder:" + f.id;
            leaf.disabled = f.id == current;
            m.children.push_back(std::move(leaf));
        }
        if (!app.webFolders.folders.empty())
            m.children.push_back(hanabi::surface::MenuLeaf::divider("row_menu_move_folder_div"));
        hanabi::surface::MenuLeaf made;
        made.label = "New Folder\xe2\x80\xa6";
        made.debug_name = "row_menu_move_folder_new";
        made.action_id = "folder:new";
        m.children.push_back(std::move(made));
        if (!current.empty()) {
            hanabi::surface::MenuLeaf out;
            out.label = "Out of its Folder";
            out.debug_name = "row_menu_move_folder_out";
            out.action_id = "folder:none";
            m.children.push_back(std::move(out));
        }
        items.push_back(std::move(m));
        actions.push_back(Action::MoveFolder);
    }
    divider("row_menu_divider_mute");
    const bool archivedNow = model::is_archived(*target);
    // Settled is this Mac's filing, so it's offered on every thread a
    // backend can list rather than behind a capability. An archived
    // thread doesn't get the row: archive already says the more final
    // thing, and two ways to file the same row out of sight is a
    // question the menu shouldn't ask. The direction rides the action
    // id, the way Archive's does, so a pick made under an old snapshot
    // can't invert a state that moved.
    if (!archivedNow) {
        // One row, not two. This menu already nearly fills a 760pt
        // window, and the opt-out is a rare act that doesn't earn
        // pushing Archive out of sight.
        const bool settledNow = settlement_of_thread(app, *target).settled;
        const bool optedOut =
            Settings::get().settlement_record(target->id).auto_opt_out;
        hanabi::surface::MenuItem m{"Settle", "row_menu_settle", false, false};
        m.action_id = "settle_menu";
        const auto leaf = [&](const char* label, const char* dbg,
                              const char* id) {
            hanabi::surface::MenuLeaf l;
            l.label = label;
            l.debug_name = dbg;
            l.action_id = id;
            m.children.push_back(std::move(l));
        };
        leaf(settledNow ? "Un-settle" : "Settle Thread",
             "row_menu_settle_thread", settledNow ? "unsettle" : "settle");
        leaf(optedOut ? "Auto-settle This Thread" : "Never Auto-settle",
             "row_menu_auto_settle",
             optedOut ? "auto_settle_on" : "auto_settle_off");
        items.push_back(std::move(m));
        actions.push_back(Action::Settle);
    }
    add(archivedNow ? "Unarchive" : "Archive", "row_menu_archive", Action::Archive,
        archivedNow ? "unarchive" : "archive");
    if (providerChat)
        add("Delete chat", "row_menu_delete_chat", Action::DeleteChat,
            "delete_chat", false, true);
    if (app.rowOrder.count(orderKey) != 0) {
        divider("row_menu_divider_archive");
        add("Reset Order", "row_menu_reset_order", Action::ResetOrder, "reset_order");
    }

    return built;
}

}  // namespace
}  // namespace thread_actions

void SidebarSystem::render_thread_menu(UIContext<InputAction>& ctx,
                                       Entity& uiRoot, AppComponent& app,
                                       const api::SessionSummary& targetRow) {
    const api::SessionSummary* target = &targetRow;
    const std::string orderKey = group_key_for(*target);
    thread_actions::Built built = thread_actions::build(app, *target, orderKey);
    std::vector<hanabi::surface::MenuItem>& items = built.items;

    hanabi::surface::MenuMetrics metrics;
    metrics.width = hanabi::surface::kContextMenuW;
    const std::string targetId = target->id;
    const std::string scope = "session:" + targetId;
    const char* subOverlay = std::getenv("HANABI_TEST_SUBMENU");

    // The native arm: on the frame the menu opens, hand it to AppKit and
    // keep only the snapshot; on later frames read AppKit's answer. When
    // the native arm is unavailable (headless, another platform, a
    // window we do not own) the drawn menu below is the menu, as before.
    hanabi::surface::MenuResult result;
    std::string pickedAction;  // the pick, as an id
    if (!app.rowMenuNativeTried) {
        app.rowMenuNativeTried = true;
        app.rowMenuFocusBefore = static_cast<long long>(ctx.focus_id);
        hanabi::surface::native_menu_open(app.nativeRowMenu, scope, "row_menu", items,
                                          app.rowMenuX, app.rowMenuY,
                                          static_cast<long long>(ctx.focus_id));
    }
    if (app.nativeRowMenu.open()) {
        // AppKit owns the keyboard while it tracks: the Escape / arrows /
        // Return a person presses are the menu's. sokol still sees the
        // key events and the intent systems turn them into
        // CloseContextMenu / arrow / activate for the DRAWN menu -- which
        // is not drawn. Left standing, Escape's intent closed this menu
        // state under AppKit and Return's activated the drawn arm's row.
        // Drained and discarded here, every frame, as the drawn arm's
        // take_menu_keys would have consumed them.
        (void)menu_keys_for(app);
        result = hanabi::surface::native_menu_frame(ctx, uiRoot, 8890, "row_menu",
                                                    app.nativeRowMenu, scope);
        if (result.activated != hanabi::surface::kNoMenuRow)
            pickedAction = app.nativeRowMenu.action_of(result.activated, result.activated_child);
    } else {
        result = hanabi::surface::context_menu(
            ctx, uiRoot, 8890, metrics, app.rowMenuX, app.rowMenuY,
            "CONVERSATION", "row_menu", items, app.menuCursor,
            menu_keys_for(app), hanabi::surface::kContextMenuLayer,
            subOverlay != nullptr ? std::string_view(subOverlay)
                                  : std::string_view());
        if (result.activated != hanabi::surface::kNoMenuRow)
            pickedAction = result.activated_action.empty() ? items[result.activated].action_id
                                                           : result.activated_action;
    }

    if (result.activated != hanabi::surface::kNoMenuRow) {
        // Resolve the pick by its ID against THIS frame's items: the row
        // index belonged to the snapshot; the action belongs to the id. A
        // toggle whose direction no longer matches the target's state is
        // absent from this frame's items and so is refused, not inverted.
        (void)thread_actions::run_built(app, built, pickedAction);
        if (!app.nativeRowMenu.open())
            hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, result.eater_id,
                                                      result.activated_entity);
        app.close_row_menu();
        return;
    }
    if (result.dismissed || result.cancelled) {
        if (!app.nativeRowMenu.open())
            hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, result.eater_id,
                                                      result.activated_entity);
        if (hanabi::latency::trace_on())
            std::fprintf(stderr, "[latency] row menu closed (presented=%llu dismissed=%d cancelled=%d)\n",
                         static_cast<unsigned long long>(hanabi::latency::presented_frames()),
                         result.dismissed ? 1 : 0, result.cancelled ? 1 : 0);
        app.close_row_menu();
    } else if (hanabi::latency::trace_on()) {
        std::fprintf(stderr, "[latency] row menu built (presented=%llu)\n",
                     static_cast<unsigned long long>(hanabi::latency::presented_frames()));
    }
}

namespace thread_actions {
namespace {

bool run_built(AppComponent& app, const Built& built,
               const std::string& pickedAction) {
    const std::vector<hanabi::surface::MenuItem>& items = built.items;
    const std::vector<Action>& actions = built.actions;
    const std::string& targetId = built.targetId;
    const std::string& orderKey = built.orderKey;
    const api::SessionSummary* target = app.find_summary(targetId);
    if (target != nullptr) {
        std::size_t row = hanabi::surface::kNoMenuRow;
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (pickedAction.empty()) break;
            if (items[i].action_id == pickedAction) row = i;
            for (const hanabi::surface::MenuLeaf& leaf : items[i].children)
                if (!leaf.disabled && leaf.action_id == pickedAction) row = i;
        }
        if (row == hanabi::surface::kNoMenuRow || items[row].disabled)
            return false;
        switch (actions[row]) {
            case Action::Open:
                app.requestOpenTab = targetId;
                app.requestOpenTabPane = app.focusedPane;
                app.requestOpenTabKeep = false;
                break;
            case Action::OpenPinned:
                app.requestOpenTab = targetId;
                app.requestOpenTabPane = app.focusedPane;
                app.requestOpenTabKeep = true;
                app.requestOpenTabPin = true;
                break;
            case Action::OpenSplit:
                app.requestSplitOpen = targetId;
                break;
            case Action::Companion:
                app.companionRosterOpen = true;
                break;
            case Action::Rename:
                app.renameOpen = true;
                app.renameSessionId = targetId;
                app.renameDraft = target->title;
                app.renameError.clear();
                app.renameSubmit = false;
                break;
            case Action::Fork:
                if (!app.forkPending && app.requestForkSourceId.empty()) {
                    app.requestForkSourceId = targetId;
                    app.requestForkMessage.reset();
                    app.requestForkTitle.clear();
                    app.requestForkPane = app.focusedPane;
                }
                break;
            case Action::OpenForkSource: {
                // Read at click time off the row the pick resolved against,
                // then an ordinary open: an existing tab is focused, a
                // closed one comes back the way a sidebar click brings it.
                const api::SessionSummary* fork = app.find_summary(targetId);
                const std::string source =
                    fork != nullptr ? api::fork_source_of(*fork) : std::string();
                if (!source.empty()) {
                    app.requestOpenTab = source;
                    app.requestOpenTabPane = app.focusedPane;
                    app.requestOpenTabKeep = false;
                    app.requestOpenTabPin = false;
                }
                break;
            }
            case Action::Copy:
                if (pickedAction == "copy_title") {
                    hanabi::clipboard::set_text(target->title);
                } else if (pickedAction == "copy_weblink") {
                    if (const std::string url = model::web_url_for(app.webBaseUrl, targetId);
                        !url.empty())
                        hanabi::clipboard::set_text(url);
                } else if (pickedAction == "copy_deeplink") {
                    hanabi::clipboard::set_text(model::deep_link_for(targetId));
                } else if (pickedAction == "copy_id") {
                    hanabi::clipboard::set_text(targetId);
                }
                break;
            case Action::Share: {
                const api::SessionSummary* s = app.find_summary(targetId);
                const auto payload = hanabi::share::session_link(
                    s ? s->title : std::string(), model::web_url_for(app.webBaseUrl, targetId),
                    model::deep_link_for(targetId));
                hanabi::clipboard::set_text(payload.text);
                hanabi::test_hooks::record_clipboard_text(payload.text);
                app.raise_toast(payload.notice, std::string(), AppComponent::ToastUndo::None);
                break;
            }
            case Action::OpenWeb:
                if (const std::string url = model::web_url_for(app.webBaseUrl, targetId);
                    !url.empty())
                    hanabi::links::open(url);
                break;
            case Action::Archive:
                app.requestToggleArchive = targetId;
                break;
            case Action::Pin:
                app.requestToggleStar = targetId;
                break;
            case Action::Settle:
                if (pickedAction == "auto_settle_off" ||
                    pickedAction == "auto_settle_on") {
                    set_thread_auto_opt_out(
                        targetId, pickedAction == "auto_settle_off");
                } else if (const auto* s = app.find_summary(targetId)) {
                    pickedAction == "unsettle" ? unsettle_thread(*s)
                                               : settle_thread(*s);
                }
                break;
            case Action::ExportClipboard:
                if (const auto payload = hanabi::transcript_copy::export_clipboard_payload(
                        app.session_with_messages(targetId),
                        app.find_summary(targetId),
                        targetId))
                    hanabi::clipboard::set_text(*payload);
                break;
            case Action::Theme:
                if (const auto key = hanabi::session_theme::picked_key(pickedAction)) {
                    const hanabi::session_theme::Choice next = hanabi::session_theme::apply_pick(
                        hanabi::session_theme::parse(Settings::get().get_session_theme(targetId)), *key);
                    Settings::get().set_session_theme(targetId, hanabi::session_theme::serialize(next));
                }
                break;
            case Action::Sound:
                if (pickedAction == "finish_watch_on" ||
                    pickedAction == "finish_watch_off") {
                    Settings::get().set_finish_watch(
                        targetId, pickedAction == "finish_watch_on");
                } else if (pickedAction == "mute" || pickedAction == "unmute") {
                    app.requestToggleMute = targetId;
                } else if (pickedAction.rfind("sound:", 0) == 0) {
                    if (const auto t = hanabi::session_sound::parse(pickedAction.substr(6))) {
                        Settings::get().set_sound_override(targetId, hanabi::session_sound::to_int(*t));
                        app.requestTonePreview = hanabi::session_sound::to_int(*t);
                    }
                }
                break;
            case Action::Snooze:
                if (pickedAction == hanabi::snooze_menu::kCustomId) {
                    app.requestSnoozeCustom = targetId;
                } else if (const auto pick = hanabi::snooze_menu::parse(pickedAction)) {
                    hanabi::inbox_sync::SnoozeRequest req;
                    req.session_id = targetId;
                    req.until = pick->until;
                    app.inbox.request = req;
                }
                break;
            case Action::ResetOrder:
                app.requestResetRowOrder = orderKey;
                break;
            case Action::MoveFolder:
                if (pickedAction == "folder:new") {
                    app.renameOpen = true;
                    app.renameSessionId = std::string(model::kNewFolderPrefix) + targetId;
                    app.renameDraft.clear();
                    app.renameError.clear();
                } else if (pickedAction.rfind("folder:", 0) == 0) {
                    const std::string fid = pickedAction.substr(7);
                    AppComponent::WebFolderOp op;
                    op.kind = AppComponent::WebFolderOp::Kind::File;
                    op.session = targetId;
                    op.id = fid == "none" ? std::string() : fid;
                    app.webFolderQueue.push_back(op);
                }
                break;
            case Action::MoveSpace:
                if (pickedAction.rfind("space:", 0) == 0) {
                    const std::string sp = pickedAction.substr(6);
                    app.requestRefileId = targetId;
                    app.requestRefileSpace = sp == "none" ? std::string() : sp;
                }
                break;
            case Action::Halt:
                app.request_halt(targetId, hanabi::halt::Intent::Halt, app.focusedPane);
                break;
            case Action::HaltSubtree:
                app.request_halt(targetId, hanabi::halt::Intent::HaltSubtree, app.focusedPane);
                break;
            case Action::Resume:
                app.request_halt(targetId, hanabi::halt::Intent::Resume, app.focusedPane);
                break;
            case Action::DeleteChat:
                app.requestDeleteChat = targetId;
                break;
            case Action::Divider:
                break;
        }
        return true;
    }
    return false;
}

}  // namespace

std::vector<hanabi::surface::MenuItem> items_for(AppComponent& app,
                                                 const std::string& sessionId,
                                                 const std::string& orderKey) {
    const auto* target = app.find_summary(sessionId);
    if (target == nullptr) return {};
    return build(app, *target, orderKey).items;
}

bool run(AppComponent& app, const std::string& sessionId,
         const std::string& orderKey, const std::string& actionId) {
    const auto* target = app.find_summary(sessionId);
    if (target == nullptr) return false;
    // Rebuilt at pick time, never the snapshot the palette ranked: a
    // toggle whose direction moved under the open palette is absent
    // here and refused, the same rule a native menu pick gets.
    return run_built(app, build(app, *target, orderKey), actionId);
}

// Everything build() read, folded into one number a cache key can carry
// a frame without building a menu to find out whether it changed. It
// lives beside build() on purpose: a verb that starts reading new
// state has to add that state here in the same edit, or count it into
// the per-thread revision below, or the palette will hold the old row
// until something else moves.
std::uint64_t signature(AppComponent& app, const std::string& sessionId,
                        const std::string& orderKey) {
    const auto* target = app.find_summary(sessionId);
    if (target == nullptr) return 0;
    std::uint64_t h = 1469598103934665603ULL;
    const auto mix = [&](std::string_view v) {
        for (const unsigned char c : v) { h ^= c; h *= 1099511628211ULL; }
        h ^= 0xff; h *= 1099511628211ULL;
    };
    const auto num = [&](std::int64_t v) { mix(std::to_string(v)); };
    mix(target->id); mix(target->title); mix(target->space_group);
    mix(target->web_folder); mix(api::fork_source_of(*target));
    mix(orderKey); mix(app.webBaseUrl);
    num(target->starred); num(target->muted);
    num(model::is_archived(*target));
    num(target->last_event_unix_ms.value_or(0));
    num(target->last_run_complete_unix_ms.value_or(0));
    num(static_cast<std::int64_t>(app.rowOrderRevision));
    num(!app.refiles.empty()); num(app.snooze_available());
    num(app.snooze_busy(target->id)); num(app.halt_in_flight_for(target->id));
    if (const auto snoozed = app.snooze_of(target->id)) {
        num(snoozed->snoozed_until);
        num(snoozed->snoozed_at.value_or(0));
    }
    // Snooze labels are clock text. A minute is the finest thing they
    // say, so a minute is how often they may move the corpus.
    num(capture_clock::inbox_now() / 60000);
    if (const auto* attached = app.session_with_messages(target->id)) {
        num(1); num(attached->halted); num(api::session_may_halt(*attached));
        num(static_cast<std::int64_t>(attached->sub_agents.size()));
        mix(attached->halted_by); mix(attached->halted_reason);
    }
    const api::Client* owner = app.client_for(target->id);
    num(owner != nullptr && owner->supports_rename());
    num(owner != nullptr && owner->supports_fork());
    num(owner != nullptr && owner->supports_halt());
    num(owner != nullptr && owner->supports_inbox_state());
    num(owner != nullptr && owner->supports_refile());
    num(app.client && app.client->supports_web_routes());
    // The deliberate per-thread choices this Mac holds, as one
    // revision. A verb that starts reading another such store counts
    // that store into the revision in the same edit, and this
    // signature doesn't have to learn the store's name.
    num(static_cast<std::int64_t>(Settings::get().thread_state_revision()));
    num(Settings::get().get_notification_sound());
    for (const auto& sp : app.spaces) { mix(sp.id); mix(sp.name); }
    for (const auto& f : app.webFolders.folders) { mix(f.id); mix(f.name); }
    return h;
}

}  // namespace thread_actions

std::optional<std::string> SidebarSystem::run_simple_menu(
    UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app,
    const std::string& scope, const char* dbg, const char* title,
    const std::vector<hanabi::surface::MenuItem>& items, int base) {
    hanabi::surface::MenuMetrics metrics;
    metrics.width = 260.0f;
    hanabi::surface::MenuResult result;
    std::string picked;
    if (!app.rowMenuNativeTried) {
        app.rowMenuNativeTried = true;
        app.rowMenuFocusBefore = static_cast<long long>(ctx.focus_id);
        hanabi::surface::native_menu_open(app.nativeRowMenu, scope, dbg, items,
                                          app.rowMenuX, app.rowMenuY,
                                          static_cast<long long>(ctx.focus_id));
    }
    if (app.nativeRowMenu.open()) {
        (void)menu_keys_for(app);
        result = hanabi::surface::native_menu_frame(ctx, uiRoot, base, dbg,
                                                    app.nativeRowMenu, scope);
        if (result.activated != hanabi::surface::kNoMenuRow)
            picked = app.nativeRowMenu.action_of(result.activated, result.activated_child);
    } else {
        result = hanabi::surface::context_menu(
            ctx, uiRoot, base, metrics, app.rowMenuX, app.rowMenuY, title, dbg,
            items, app.menuCursor, menu_keys_for(app),
            hanabi::surface::kContextMenuLayer, std::string_view());
        if (result.activated != hanabi::surface::kNoMenuRow)
            picked = result.activated_action.empty()
                         ? items[result.activated].action_id
                         : result.activated_action;
    }
    if (result.activated == hanabi::surface::kNoMenuRow &&
        !result.dismissed && !result.cancelled)
        return std::nullopt;
    if (!app.nativeRowMenu.open())
        hanabi::surface::drawn_menu_restore_focus(
            ctx, app.rowMenuFocusBefore, result.eater_id, result.activated_entity);
    app.close_row_menu();
    if (result.activated == hanabi::surface::kNoMenuRow || picked.empty())
        return std::string();
    return picked;
}

void SidebarSystem::select_panel(AppComponent& app, const std::string& id) {
    if (id == "artifacts") {
        // A pane, not a carve: the library opens and the sidebar selection
        // stays exactly where it was.
        app.requestOpenTab = model::surface_tab_id(model::Surface::Artifacts);
        app.requestOpenTabKeep = true;
        app.view = SmartView::Chat;
        return;
    }
    if (id == "spaces") {
        // A board, not a carve: the pane opens and the sidebar selection
        // stays exactly where it was.
        if (!spaces_hold_data(app)) return;
        app.requestOpenTab = model::surface_tab_id(model::Surface::Spaces);
        app.requestOpenTabKeep = true;
        app.view = SmartView::Chat;
        return;
    }
    if (id == "settings") {
        app.requestOpenTab = model::surface_tab_id(model::Surface::Settings);
        app.requestOpenTabKeep = true;
        return;
    }
    // In Settings the shelf is how the reader gets back, so a panel
    // click also returns the pane to a conversation -- the nearest
    // tab in this group, Settings left open behind it. Recording the
    // panel alone gave no feedback at all, because showSettings keeps
    // the settings list in the lower half and lights no panel. With
    // Settings as the only tab there's nothing to return to, so
    // closing it is the way back to Home.
    if (app.showSettings) {
        const std::string settingsId =
            model::surface_tab_id(model::Surface::Settings);
        std::string back;
        if (const auto* strip = find_singleton<TabStripComponent>()) {
            int at = -1;
            int settingsGroup = app.focusedPane;
            for (auto tabId : strip->tabOrder) {
                auto o = EntityHelper::getEntityForID(tabId);
                if (o.valid() && o->has<Tab>() &&
                    o->get<Tab>().sessionId == settingsId)
                    settingsGroup = o->get<Tab>().group;
            }
            std::vector<std::string> group;
            for (auto tabId : strip->tabOrder) {
                auto o = EntityHelper::getEntityForID(tabId);
                if (!o.valid() || !o->has<Tab>()) continue;
                if (o->get<Tab>().group != settingsGroup) continue;
                if (o->get<Tab>().sessionId == settingsId)
                    at = static_cast<int>(group.size());
                group.push_back(o->get<Tab>().sessionId);
            }
            for (int d = 1; back.empty() && d < static_cast<int>(group.size()); ++d)
                for (int i : {at - d, at + d})
                    if (i >= 0 && i < static_cast<int>(group.size()) &&
                        group[static_cast<std::size_t>(i)] != settingsId) {
                        back = group[static_cast<std::size_t>(i)];
                        break;
                    }
        }
        if (!back.empty()) {
            app.requestOpenTab = back;
            app.requestOpenTabKeep = true;
        } else {
            app.requestCloseActiveTab = true;
        }
    }
    app.sidebarPanel = id;
    Settings::get().set_sidebar_panel(id);
    app.savedViewId.clear();
    Settings::get().set_selected_view("");
    app.subagentSidebarOpen = false;
    if (app.bulk.selecting) {
        app.bulk.requestEnd = true;
        app.bulk.endReason = "panel";
    }
}


}  // namespace ecs
