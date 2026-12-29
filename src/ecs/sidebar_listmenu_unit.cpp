// Saved, list, folder and view menus.
//
// Split out of sidebar_unit.cpp for build speed: the methods here
// are unchanged, and a one-line edit now recompiles this unit rather
// than every method the class draws with. docs/perf/BUILD_SPEED.md has
// the measurements.
#include "system_prelude.h"
#include "ui_imports.h"  // hanabi::ui::div, not the library's (check_div_routing.py)
#include "system_units.h"
#include "sidebar_system.h"

namespace ecs {

void SidebarSystem::render_saved_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app) {
    hanabi::prof::Scope _p("sidebar.saved_menu");
    auto& store = Settings::get().saved_views_mut();
    std::vector<hanabi::surface::MenuItem> items;
    {
        hanabi::surface::MenuItem head{"Saved views", "saved_menu_head", false, true};
        items.push_back(std::move(head));
    }
    bool any = false;
    const auto hooks = search_hooks(app);
    if (!savedMenuKey_.matches(app.sessionCatalogRevision, hooks.revision,
                               store.shelves())) {
        // Facts once a row, every view judged in that pass. The old
        // shape enriched the whole catalog once per view on every frame
        // the menu stood open.
        savedMenuCounts_.clear();
        std::vector<const hanabi::views::SavedView*> views;
        for (const auto& v : store.shelves())
            if (!v.builtIn && !v.hidden) views.push_back(&v);
        const auto now = static_cast<std::int64_t>(std::time(nullptr));
        const auto count_row = [&](const auto& row) {
            auto facts = model::search_facts(row);
            if constexpr (std::is_same_v<
                              std::decay_t<decltype(row)>,
                              api::catalog_packed::Probe>) {
                if (hooks.enrichProbe) hooks.enrichProbe(row, facts);
            } else if (hooks.enrich) {
                hooks.enrich(row, facts);
            }
            for (const auto* v : views) {
                if (!hanabi::views::keeps(*v, row, facts, now)) continue;
                if (v->badge == "unread" && !facts.unread) continue;
                ++savedMenuCounts_[v->id];
            }
        };
        for (const auto& row : app.sessions) count_row(row);
        if (std::any_of(views.begin(), views.end(), [](const auto* v) {
                return v->scope == hanabi::views::Scope::Archived ||
                       v->scope == hanabi::views::Scope::Spaces;
            })) {
            const auto cold = cold_rows(app, 0);
            cold.scanProbes(count_row);
        }
        savedMenuKey_.store(app.sessionCatalogRevision, hooks.revision,
                            store.shelves());
    }
    for (const auto& v : store.shelves()) {
        if (v.builtIn || v.hidden) continue;
        any = true;
        const int count = savedMenuCounts_[v.id];
        hanabi::surface::MenuItem m{
            (app.savedViewId == v.id ? "\xe2\x9c\x93 " : "   ") + v.name +
                (count > 0 ? "   " + std::to_string(count) : ""),
            "saved_menu_" + v.id, false, false};
        m.action_id = "view:" + v.id;
        items.push_back(std::move(m));
    }
    if (!any) {
        hanabi::surface::MenuItem m{"No saved views yet", "saved_menu_empty", false, true};
        items.push_back(std::move(m));
    }
    items.push_back(hanabi::surface::MenuItem::divider("saved_menu_rule"));
    if (!app.savedViewId.empty()) {
        for (const auto& [label, action] :
             std::vector<std::pair<const char*, const char*>>{
                 {"Edit saved view\xe2\x80\xa6", "edit"},
                 {"Duplicate", "duplicate"},
                 {"Copy as Search", "copy_search"},
                 {"Hide", "hide"},
                 {"Clear saved view", "clear"}}) {
            hanabi::surface::MenuItem m{label, std::string("saved_menu_") + action,
                                        false, false};
            m.action_id = action;
            items.push_back(std::move(m));
        }
    }
    {
        hanabi::surface::MenuItem m{"Save current filter as view\xe2\x80\xa6",
                                    "saved_menu_save", false, false};
        m.action_id = "save";
        items.push_back(std::move(m));
    }
    {
        hanabi::surface::MenuItem m{"Manage views\xe2\x80\xa6", "saved_menu_manage",
                                    false, false};
        m.action_id = "manage";
        items.push_back(std::move(m));
    }
    const auto picked = run_simple_menu(ctx, uiRoot, app, "saved", "saved_menu",
                                        "SAVED VIEWS", items, 8895);
    if (!picked || picked->empty()) return;
    if (picked->rfind("view:", 0) == 0) {
        app.savedViewId = picked->substr(5);
        Settings::get().set_selected_view(app.savedViewId);
        // A view stands on the panel it was saved from; selecting one
        // clears the live search, because the query is in the view now.
        if (const auto* v = store.find(app.savedViewId)) {
            const std::string panel =
                v->scope == hanabi::views::Scope::Archived ? "archived"
                : v->scope == hanabi::views::Scope::Pinned ? "pinned"
                : v->scope == hanabi::views::Scope::Snoozed ? "snoozed"
                : v->scope == hanabi::views::Scope::Automations ? "automations"
                : v->scope == hanabi::views::Scope::Spaces ? "spaces"
                : v->attention == hanabi::views::Attention::Blocked ? "blocked"
                : v->attention == hanabi::views::Attention::Review ? "review"
                                                                    : "home";
            app.sidebarPanel = panel;
            Settings::get().set_sidebar_panel(panel);
        }
        app.searchQuery.clear();
        app.subagentSidebarOpen = false;
    } else if (*picked == "clear") {
        select_panel(app, "home");
    } else if (*picked == "edit") {
        open_view_editor(app, app.savedViewId);
    } else if (*picked == "duplicate") {
        if (const auto id = store.duplicate(app.savedViewId); !id.empty())
            Settings::get().save_views();
    } else if (*picked == "copy_search") {
        if (const auto* v = store.find(app.savedViewId)) app.searchQuery = v->query;
    } else if (*picked == "hide") {
        store.set_hidden(app.savedViewId, true);
        Settings::get().save_views();
        select_panel(app, "home");
    } else if (*picked == "manage") {
        app.settingsPane = "custom-views";
        app.requestOpenTab = model::surface_tab_id(model::Surface::Settings);
        app.requestOpenTabKeep = true;
    } else if (*picked == "save") {
        open_view_editor(app);
    }
}

void SidebarSystem::render_list_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app) {
    hanabi::prof::Scope _p("sidebar.list_menu");
    const std::string active = hanabi::sidebar_query::last_active_value(app.searchQuery);
    const bool isDate = !active.empty() && active != "today" && active != "yesterday";
    // Checked is a menu state, not words in the label: AppKit puts
    // the check in its gutter, and the drawn menu does the same.
    bool ticked = false;
    const auto tick = [&ticked](std::string label, bool on) {
        ticked = on;
        return label;
    };
    std::vector<hanabi::surface::MenuItem> items;
    const auto add = [&](std::string label, const char* dbg, const std::string& action,
                         bool disabled = false) {
        hanabi::surface::MenuItem m{std::move(label), dbg, false, disabled};
        m.action_id = action;
        m.checked = ticked;
        ticked = false;
        items.push_back(std::move(m));
    };
    const auto addc = [&](std::string label, std::string dbg,
                          const std::string& action, bool on,
                          bool disabled = false) {
        hanabi::surface::MenuItem m{std::move(label), std::move(dbg), false, disabled};
        m.action_id = action;
        m.checked = on;
        items.push_back(std::move(m));
    };
    const auto section = [&](const char* label, const char* dbg) {
        hanabi::surface::MenuItem m{label, dbg, false, true};
        m.header = true;
        items.push_back(std::move(m));
    };
    const auto submenu = [&](const char* label, const char* dbg,
                             std::vector<std::pair<std::string, std::string>> leaves) {
        hanabi::surface::MenuItem m{label, dbg, false, false};
        m.action_id = dbg;
        for (auto& [text, action] : leaves) {
            hanabi::surface::MenuLeaf l;
            l.label = std::move(text);
            l.debug_name = std::string(dbg) + "_" + action;
            l.action_id = std::move(action);
            m.children.push_back(std::move(l));
        }
        items.push_back(std::move(m));
    };
    add(app.bulk.selecting ? std::string("Done selecting") : std::string("Select threads\xe2\x80\xa6"),
        "list_menu_select", "select");
    items.push_back(hanabi::surface::MenuItem::divider("list_menu_select_rule"));
    const std::string grouping = Settings::get().get_session_grouping();
    section("Group by", "list_menu_group");
    for (const auto& [label, value] :
         std::vector<std::pair<const char*, const char*>>{
             {"Nothing (flat list)", "flat"}, {"Status", "status"},
             {"Folder (web app)", "folder"}, {"Space (the server)", "space"},
             {"Origin (where it started)", "origin"},
             {"Node (attached machine)", "node"}})
        addc(label, std::string("list_menu_group_group:") + value, std::string("group:") + value,
             grouping == value);
    items.push_back(hanabi::surface::MenuItem::divider("list_menu_group_rule"));
    const model::Grouping g = model::grouping_from(grouping);
    add(tick(g == model::Grouping::Folder ? "Only threads in no folder"
             : g == model::Grouping::Node  ? "Only threads on no node"
             : g == model::Grouping::Space ? "Only threads in no Space (Personal)"
             : g == model::Grouping::Status
                   ? "Only ungrouped \xe2\x80\x94 every thread has a status"
             : g == model::Grouping::Origin
                   ? "Only ungrouped \xe2\x80\x94 every thread has an origin"
                   : "Only ungrouped \xe2\x80\x94 nothing is grouped",
             Settings::get().get_only_ungrouped()),
        "list_menu_only_ungrouped", "only_ungrouped",
        !model::grouping_has_ungrouped(g));
    add(tick("Needs you first", Settings::get().get_needs_you_first()),
        "list_menu_needs_first", "needs_first");
    const std::string sort = Settings::get().get_sort_order();
    section("Sort by", "list_menu_sort");
    for (const auto& [label, value] :
         std::vector<std::pair<const char*, const char*>>{
             {"Recent activity", "activity"}, {"Oldest first", "oldest"},
             {"Newest created first", "newest"}})
        addc(label, std::string("list_menu_sort_sort:") + value, std::string("sort:") + value,
             sort == value);
    items.push_back(hanabi::surface::MenuItem::divider("list_menu_rule"));
    // Show only rows rewrite search tokens, so they light the count
    // pill and can be saved as a view. Choosing and typing are one act.
    section("Show only", "list_menu_show_only");
    for (const auto& [label, token] :
         std::vector<std::pair<const char*, const char*>>{
             {"My sessions", "is:mine"}, {"Unread", "is:unread"},
             {"Running", "is:running"}, {"Needs me", "is:needs-me"},
             {"Pinned", "is:pinned"}})
        addc(label, std::string("list_menu_show_only_token:") + token, std::string("token:") + token,
             hanabi::sidebar_query::has_token(app.searchQuery, token));
    add(tick("Include sub-agents", Settings::get().get_search_include_subagents()),
        "list_menu_include_subagents", "include_subagents");
    add(tick("Search content", Settings::get().get_search_content()),
        "list_menu_search_content", "search_content");
    add(tick("Include settings", Settings::get().get_search_include_settings()),
        "list_menu_include_settings", "include_settings");
    add(tick("Include archived", Settings::get().get_search_include_archived()),
        "list_menu_include_archived", "include_archived");
    section("Show on rows", "list_menu_show_on_rows");
    {
        const Settings& marks = Settings::get();
        for (const auto& [label, action, on] :
             std::vector<std::tuple<const char*, const char*, bool>>{
                 {"Pin", "mark:pin", marks.get_mark_pin()},
                 {"Sub-agent total", "mark:subagent_total",
                  marks.get_mark_subagent_total()},
                 {"Working sub-agents", "mark:working_subagents",
                  marks.get_mark_working_subagents()},
                 {"Last updated", "mark:last_updated",
                  marks.get_mark_last_updated()},
                 {"Status marks", "mark:status", marks.get_mark_status()},
                 {"Muted bell", "mark:muted_bell", marks.get_mark_muted_bell()},
                 {"Archive mark", "mark:archive", marks.get_mark_archive()}})
            addc(label, std::string("list_menu_") + action, action, on);
    }
    section("Last active", "list_menu_last_active");
    add(tick("Any time", active.empty()), "list_menu_any_time", "any");
    add(tick("Today", active == "today"), "list_menu_today", "today");
    add(tick("Yesterday", active == "yesterday"), "list_menu_yesterday", "yesterday");
    add(tick("Last 3 days", active == "3d"), "list_menu_last_3", "last:3d");
    add(tick("Last 7 days", active == "7d"), "list_menu_last_7", "last:7d");
    add(tick("Last 30 days", active == "30d"), "list_menu_last_30", "last:30d");
    add(tick(isDate && active.find('d') == std::string::npos
                 ? "On " + active + "\xe2\x80\xa6"
                 : std::string("Choose date\xe2\x80\xa6"),
             isDate && active.find('d') == std::string::npos),
        "list_menu_choose_date", "date");
    // These three still live here because their reference homes -- the
    // menu-bar chips for automations and sub-agents -- don't exist yet.
    // They sit below the reference's own sections rather than breaking
    // the order a reader sees first.
    add(tick("Show hidden sessions", Settings::get().get_show_hidden_sessions()),
        "list_menu_hidden", "hidden");
    add(tick(app.automationCount == 0
                 ? std::string("Automations \xc2\xb7 none")
                 : "Automations \xc2\xb7 " + std::to_string(app.automationCount),
             app.showAutomation),
        "list_menu_automations", "automations");
    add(tick("Show sub-agents", app.subagentSidebarOpen), "list_menu_subagents",
        "subagents");
    add("Open search panel", "list_menu_search_panel", "search_panel");
    auto& store = Settings::get().saved_views_mut();
    add("Save Current Filter As\xe2\x80\xa6", "list_menu_save", "save");
    if (store.has_deleted_built_ins())
        add("Restore Default Views", "list_menu_restore", "restore");
    if (!store.hidden_panels().empty()) {
        std::vector<std::pair<std::string, std::string>> leaves;
        for (const auto* def : store.hidden_panels())
            leaves.emplace_back("Show " + def->name, "show:" + def->id);
        submenu("Hidden views", "list_menu_hidden_views", std::move(leaves));
    }

    const auto picked = run_simple_menu(ctx, uiRoot, app, "list", "list_menu",
                                        "FILTER", items, 8893);
    if (!picked || picked->empty()) return;
    const std::string& a = *picked;
    namespace sq = hanabi::sidebar_query;
    if (a == "select") {
        if (app.bulk.selecting) {
            app.bulk.requestEnd = true;
            app.bulk.endReason = "menu";
        } else app.bulk.selecting = true;
    } else if (a.rfind("group:", 0) == 0) {
        Settings::get().set_session_grouping(a.substr(6));
        app.sidebarGroupingOverride.clear();
    } else if (a.rfind("sort:", 0) == 0) {
        Settings::get().set_sort_order(a.substr(5));
    } else if (a == "only_ungrouped") {
        Settings::get().set_only_ungrouped(!Settings::get().get_only_ungrouped());
    } else if (a == "needs_first") {
        Settings::get().set_needs_you_first(!Settings::get().get_needs_you_first());
    } else if (a.rfind("mark:", 0) == 0) {
        Settings& marks = Settings::get();
        const std::string mark = a.substr(5);
        if (mark == "pin") marks.set_mark_pin(!marks.get_mark_pin());
        else if (mark == "subagent_total")
            marks.set_mark_subagent_total(!marks.get_mark_subagent_total());
        else if (mark == "working_subagents")
            marks.set_mark_working_subagents(!marks.get_mark_working_subagents());
        else if (mark == "last_updated")
            marks.set_mark_last_updated(!marks.get_mark_last_updated());
        else if (mark == "status") marks.set_mark_status(!marks.get_mark_status());
        else if (mark == "muted_bell")
            marks.set_mark_muted_bell(!marks.get_mark_muted_bell());
        else if (mark == "archive") marks.set_mark_archive(!marks.get_mark_archive());
    } else if (a.rfind("token:", 0) == 0) {
        app.searchQuery = sq::toggled_token(app.searchQuery, a.substr(6));
    } else if (a == "include_subagents") {
        Settings::get().set_search_include_subagents(
            !Settings::get().get_search_include_subagents());
        app.requestSubagentRefresh = true;
    } else if (a == "search_content") {
        Settings::get().set_search_content(!Settings::get().get_search_content());
    } else if (a == "include_settings") {
        Settings::get().set_search_include_settings(
            !Settings::get().get_search_include_settings());
    } else if (a == "include_archived") {
        Settings::get().set_search_include_archived(
            !Settings::get().get_search_include_archived());
    } else if (a.rfind("last:", 0) == 0) {
        app.searchQuery = sq::with_last_active(app.searchQuery, a.substr(5));
    } else if (a == "search_panel") {
        app.requestOpenTab =
            model::surface_tab_id(model::Surface::Search, app.searchQuery);
        app.requestOpenTabKeep = true;
    } else if (a == "automations") {
        app.showAutomation = !app.showAutomation;
    } else if (a == "subagents") {
        app.subagentSidebarOpen = !app.subagentSidebarOpen;
        Settings::get().set_subagent_sidebar_open(app.subagentSidebarOpen);
        app.requestSubagentRefresh = app.subagentSidebarOpen;
    } else if (a == "hidden") {
        Settings::get().set_show_hidden_sessions(
            !Settings::get().get_show_hidden_sessions());
    } else if (a == "any") {
        app.searchQuery = sq::with_last_active(app.searchQuery, "");
    } else if (a == "today" || a == "yesterday") {
        app.searchQuery = sq::with_last_active(app.searchQuery, a);
    } else if (a == "date") {
        app.renameOpen = true;
        app.renameSessionId = std::string(model::kLastActiveDatePrompt);
        app.renameDraft = isDate ? active : std::string();
        app.renameError.clear();
    } else if (a.rfind("show:", 0) == 0) {
        if (store.show_panel(a.substr(5))) Settings::get().save_views();
    } else if (a == "save") {
        open_save_view_prompt(app);
    } else if (a == "restore") {
        if (store.restore_defaults() > 0) Settings::get().save_views();
    }
}

void SidebarSystem::render_folder_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app) {
    const std::string folderId = app.rowMenuViewId.substr(std::string(kFolderMenuPrefix).size());
    const api::folders::Folder* target = app.webFolders.find(folderId);
    if (target == nullptr) {
        if (!app.nativeRowMenu.open())
            hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, -1);
        app.close_row_menu();
        return;
    }
    std::vector<hanabi::surface::MenuItem> items;
    {
        hanabi::surface::MenuItem r{"Rename Folder\xe2\x80\xa6", "folder_menu_rename", false, false};
        r.action_id = "rename";
        items.push_back(std::move(r));
        hanabi::surface::MenuItem d{"Delete Folder", "folder_menu_delete", true, false};
        d.action_id = "delete";
        items.push_back(std::move(d));
    }
    hanabi::surface::MenuMetrics metrics;
    metrics.width = hanabi::surface::kContextMenuW;
    const std::string scope = "folder:" + folderId;
    const std::string folderName = target->name;
    hanabi::surface::MenuResult result;
    std::string pickedAction;
    if (!app.rowMenuNativeTried) {
        app.rowMenuNativeTried = true;
        app.rowMenuFocusBefore = static_cast<long long>(ctx.focus_id);
        hanabi::surface::native_menu_open(app.nativeRowMenu, scope, "folder_menu", items,
                                          app.rowMenuX, app.rowMenuY,
                                          static_cast<long long>(ctx.focus_id));
    }
    if (app.nativeRowMenu.open()) {
        (void)menu_keys_for(app);
        result = hanabi::surface::native_menu_frame(ctx, uiRoot, 8892, "folder_menu",
                                                    app.nativeRowMenu, scope);
        if (result.activated != hanabi::surface::kNoMenuRow)
            pickedAction = app.nativeRowMenu.action_of(result.activated);
    } else {
        result = hanabi::surface::context_menu(
            ctx, uiRoot, 8892, metrics, app.rowMenuX, app.rowMenuY, "FOLDER", "folder_menu",
            items, app.menuCursor, menu_keys_for(app), hanabi::surface::kContextMenuLayer,
            std::string_view());
        if (result.activated != hanabi::surface::kNoMenuRow)
            pickedAction = items[result.activated].action_id;
    }
    if (result.activated != hanabi::surface::kNoMenuRow) {
        if (pickedAction == "rename") {
            app.renameOpen = true;
            app.renameSessionId = std::string(model::kRenameFolderPrefix) + folderId;
            app.renameDraft = folderName;
            app.renameError.clear();
        } else if (pickedAction == "delete") {
            AppComponent::WebFolderOp op;
            op.kind = AppComponent::WebFolderOp::Kind::Delete;
            op.id = folderId;
            op.name = folderName;
            for (const auto& [sid, fid] : app.webFolders.membership)
                if (fid == folderId) op.members.push_back(sid);
            std::sort(op.members.begin(), op.members.end());
            app.webFolderQueue.push_back(op);
        }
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
        app.close_row_menu();
    }
}

void SidebarSystem::render_group_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app) {
    const std::string groupId =
        app.rowMenuViewId.substr(std::string(kGroupMenuPrefix).size());
    const auto* held = Settings::get().get_thread_groups().find(groupId);
    if (held == nullptr) {
        if (!app.nativeRowMenu.open())
            hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, -1);
        app.close_row_menu();
        return;
    }
    const auto group = *held;
    const std::string key = hanabi::thread_groups::section_key(groupId);
    const bool collapsed = app.collapsedFolders.count(key) > 0;
    std::vector<hanabi::surface::MenuItem> items;
    const auto add = [&](std::string label, const char* dbg, const char* action,
                         bool destructive = false) {
        hanabi::surface::MenuItem m{std::move(label), dbg, destructive, false};
        m.action_id = action;
        items.push_back(std::move(m));
    };
    add("Rename Group\xe2\x80\xa6", "group_menu_rename", "rename");
    {
        hanabi::surface::MenuItem m{"Icon", "group_menu_icon", false, false};
        m.action_id = "icon";
        for (const auto& icon : hanabi::thread_groups::kIcons) {
            hanabi::surface::MenuLeaf leaf;
            leaf.label = icon.label;
            leaf.debug_name = std::string("group_menu_icon_") + icon.key;
            leaf.action_id = std::string("icon:") + icon.key;
            leaf.checked = group.icon == icon.key;
            m.children.push_back(std::move(leaf));
        }
        items.push_back(std::move(m));
    }
    {
        hanabi::surface::MenuItem m{"Colour", "group_menu_colour", false, false};
        m.action_id = "colour";
        for (const auto& colour : hanabi::thread_groups::kColours) {
            hanabi::surface::MenuLeaf leaf;
            leaf.label = colour.label;
            leaf.debug_name = std::string("group_menu_colour_") + colour.key;
            leaf.action_id = std::string("colour:") + colour.key;
            leaf.checked = group.colour == colour.key;
            m.children.push_back(std::move(leaf));
        }
        items.push_back(std::move(m));
    }
    items.push_back(hanabi::surface::MenuItem::divider("group_menu_rule"));
    // The direction rides the action id, the way Archive's does, so a
    // pick made under an old snapshot can't fold a group somebody
    // just opened.
    add(collapsed ? "Expand Group" : "Collapse Group", "group_menu_collapse",
        collapsed ? "expand" : "collapse");
    // The threads aren't deleted and they don't move house: whatever
    // Space or folder held each one before holds it again.
    add("Delete Group", "group_menu_delete", "delete", true);

    const auto picked = run_simple_menu(ctx, uiRoot, app, "thread-group:" + groupId,
                                        "group_menu", "THREAD GROUP", items, 8892);
    if (!picked || picked->empty()) return;
    if (*picked == "rename") {
        app.renameOpen = true;
        app.renameSessionId = std::string(model::kRenameGroupPrefix) + groupId;
        app.renameDraft = group.name;
        app.renameError.clear();
        return;
    }
    if (*picked == "collapse" || *picked == "expand") {
        if (*picked == "collapse")
            app.collapsedFolders.insert(key);
        else
            app.collapsedFolders.erase(key);
        app.foldAllFolders = false;
        Settings::get().set_collapsed_sections(std::vector<std::string>(
            app.collapsedFolders.begin(), app.collapsedFolders.end()));
        return;
    }
    auto store = Settings::get().get_thread_groups();
    if (picked->rfind("icon:", 0) == 0)
        hanabi::thread_groups::set_icon(store, groupId, picked->substr(5));
    else if (picked->rfind("colour:", 0) == 0)
        hanabi::thread_groups::set_colour(store, groupId, picked->substr(7));
    else if (*picked == "delete") {
        hanabi::thread_groups::remove(store, groupId);
        app.collapsedFolders.erase(key);
        Settings::get().set_collapsed_sections(std::vector<std::string>(
            app.collapsedFolders.begin(), app.collapsedFolders.end()));
    } else {
        return;
    }
    Settings::get().set_thread_groups(std::move(store));
}

void SidebarSystem::render_view_menu(UIContext<InputAction>& ctx, Entity& uiRoot,
                      AppComponent& app) {
    auto& store = Settings::get().saved_views_mut();
    const hanabi::views::SavedView* target = store.find(app.rowMenuViewId);
    if (target == nullptr) {
        if (!app.nativeRowMenu.open())
            hanabi::surface::drawn_menu_restore_focus(ctx, app.rowMenuFocusBefore, -1);
        app.close_row_menu();
        return;
    }
    const std::string viewId = target->id;
    const std::string viewName = target->name;
    const bool builtIn = target->builtIn;
    std::vector<hanabi::surface::MenuItem> items;
    const auto add = [&](std::string label, const char* dbg, const char* action,
                         bool destructive = false) {
        hanabi::surface::MenuItem m{std::move(label), dbg, destructive, false};
        m.action_id = action;
        items.push_back(std::move(m));
    };
    // Built-ins are locked: launch seeding replaces them with the app's
    // definition, so there's no rename or edit to offer. Hiding one is
    // real, and the hidden line is the way back.
    if (!builtIn) add("Rename\xe2\x80\xa6", "view_menu_rename", "rename");
    if (builtIn) {
        add("Hide", "view_menu_hide", "hide");
        add("Move Up", "view_menu_move_up", "move_up");
        add("Move Down", "view_menu_move_down", "move_down");
    } else {
        add("Delete", "view_menu_delete", "delete", true);
    }
    add(viewId == "home" ? "Save Home as view\xe2\x80\xa6"
                         : "Save Current Filter As\xe2\x80\xa6",
        "view_menu_save_current", "save_current");
    if (store.has_deleted_built_ins())
        add("Restore Default Views", "view_menu_restore_defaults", "restore_defaults");

    const auto picked = run_simple_menu(ctx, uiRoot, app, "view:" + viewId,
                                        "view_menu", "VIEW", items, 8891);
    if (!picked || picked->empty()) return;
    if (*picked == "rename") {
        app.renameOpen = true;
        app.renameSessionId = std::string(model::kRenameViewPrefix) + viewId;
        app.renameDraft = viewName;
        app.renameError.clear();
    } else if (*picked == "hide" || *picked == "delete") {
        delete_view(app, store, viewId);
    } else if (*picked == "move_up" || *picked == "move_down") {
        if (store.move_panel(viewId, *picked == "move_up" ? -1 : 1))
            Settings::get().save_views();
    } else if (*picked == "save_current") {
        open_save_view_prompt(app);
    } else if (*picked == "restore_defaults") {
        if (store.restore_defaults() > 0) Settings::get().save_views();
    }
}


}  // namespace ecs
