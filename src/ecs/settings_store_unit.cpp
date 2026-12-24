// Settings > Store: browse configured stores, read a plugin's detail, consent
// to what it asks for, and choose where it lives.
//
// The pane is drawn as a block rather than row by row, the way Keyboard's
// chord lists are, because a catalog isn't a fixed set of controls. The
// registry still names the three things a reader can search for, and this
// file is where all three actually happen.
#include "system_prelude.h"
#include "ui_imports.h"

#include "../plugins/plugin_host.h"
#include "settings_system.h"

namespace ecs {
namespace {

namespace plugins = hanabi::plugins;
namespace st = api::store;

std::string store_key_name(const plugins::State& s, const std::string& key) {
    const std::size_t at = key.rfind('\n');
    const std::string url = at == std::string::npos ? key : key.substr(0, at);
    const std::string id = at == std::string::npos ? std::string() : key.substr(at + 1);
    for (std::size_t i = 0; i < s.stores.size(); ++i)
        if (s.stores[i].config.url == url) return std::to_string(i) + "_" + id;
    return "local_" + id;
}

const char* source_label(plugins::Source source) {
    switch (source) {
        case plugins::Source::File: return "From .settings.json";
        case plugins::Source::Environment: return "This launch";
        case plugins::Source::Settings: return "Added here";
    }
    return "Added here";
}

}  // namespace

void SettingsSystem::render_store_pane(UIContext<InputAction>& ctx, Entity& parent,
                                       AppComponent& app) {
    plugins::ensure_loaded(app.backendSettings.stores);
    plugins::drive(true);
    plugins::State& s = plugins::state();
    const float w = content_w();
    int id = 1200;

    const auto text = [&](Entity& into, int at, const std::string& words, float width,
                          float height, theme::Color ink, float px, const std::string& dbg,
                          afterhours::colors::FontWeight weight =
                              afterhours::colors::FontWeight::Regular) {
        div(ctx, mk(into, at),
            ComponentConfig{}
                .with_label(words.empty() ? std::string(" ") : words)
                .with_size(ComponentSize{pixels(std::max(20.0f, width)), pixels(height)})
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_text_color(ink)
                .with_font_size(px)
                .with_font_weight(weight)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name(dbg));
    };
    const auto wrapped = [&](Entity& into, int at, const std::string& words,
                             const std::string& dbg, theme::Color ink = theme::text_secondary()) {
        if (words.empty()) return;
        const auto lines = wrap_form_text(words, theme::type::SM, w - 12.0f);
        auto block = div(ctx, mk(into, at),
                         ComponentConfig{}
                             .with_size(ComponentSize{pixels(w), children()})
                             .with_flex_direction(FlexDirection::Column)
                             .with_flex_wrap(FlexWrap::NoWrap)
                             .with_padding(Padding{.top = pixels(4), .bottom = pixels(6)})
                             .with_transparent_bg()
                             .with_roundness(0.0f)
                             .with_debug_name(dbg));
        int k = 0;
        for (const std::string& line : lines) {
            ++k;
            div(ctx, mk(block.ent(), k),
                ComponentConfig{}
                    .with_label(line)
                    .with_size(ComponentSize{pixels(w), pixels(17)})
                    .with_transparent_bg()
                    .with_custom_text_color(ink)
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_roundness(0.0f)
                    .with_debug_name(dbg + "_" + std::to_string(k)));
        }
    };
    const auto press = [&](Entity& into, int at, const std::string& label, float width,
                           const std::string& dbg, bool primary = false, bool enabled = true) {
        auto btn = button(ctx, mk(into, at),
                          ComponentConfig{}
                              .with_label(label)
                              .with_size(ComponentSize{pixels(width), pixels(28)})
                              .with_margin(Margin{.right = pixels(8)})
                              .with_custom_background(
                                  primary ? theme::accent()
                                          : theme::over_opacity(theme::text_primary(),
                                                                card_color(), 0.10))
                              .with_custom_hover_bg(primary ? theme::accent()
                                                            : theme::button_hover_on(card_color()))
                              .with_custom_text_color(primary ? theme::Color{255, 255, 255, 255}
                                                              : theme::text_primary())
                              .with_font_size(theme::type::SM)
                              .with_font_weight(afterhours::colors::FontWeight::Medium)
                              .with_alignment(TextAlignment::Center)
                              .with_justify_content(JustifyContent::Center)
                              .with_align_items(AlignItems::Center)
                              .with_cursor(afterhours::ui::CursorType::Pointer)
                              .with_click_activation(ClickActivationMode::Press)
                              .with_disabled(!enabled)
                              .with_text_overflow(TextOverflow::Ellipsis)
                              .with_corner_radius(7.0f)
                              .with_debug_name(dbg));
        hanabi::a11y::set_name(btn.ent(), label);
        return enabled && static_cast<bool>(btn);
    };
    const auto row_of = [&](Entity& into, int at, float height, const std::string& dbg) {
        return div(ctx, mk(into, at),
                   ComponentConfig{}
                       .with_size(ComponentSize{pixels(w), pixels(height)})
                       .with_flex_direction(FlexDirection::Row)
                       .with_flex_wrap(FlexWrap::NoWrap)
                       .with_align_items(AlignItems::Center)
                       .with_transparent_bg()
                       .with_roundness(0.0f)
                       .with_debug_name(dbg));
    };
    const auto field = [&](Entity& into, int at, std::string& value, float width,
                           const std::string& dbg, const char* placeholder,
                           const std::string& name) {
        auto chrome = hanabi::surface::field(std::max(60.0f, width), 11, 30.0f);
        chrome.with_border(theme::border_raised(), pixels(1.0f));
        chrome.with_margin(Margin{.right = pixels(8)});
        auto input = hanabi::ui::edged_text_input(ctx, mk(into, at), value, chrome, dbg,
                                                  theme::type::MD, placeholder);
        hanabi::a11y::set_name(input.ent(), name);
    };
    const auto rule = [&](Entity& into, int at) {
        div(ctx, mk(into, at),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(1)})
                .with_custom_background(
                    theme::over_opacity(theme::text_secondary(), card_color(), 0.10))
                .with_roundness(0.0f)
                .with_debug_name("settings_store_rule_" + std::to_string(at)));
    };
    // One placement switch with its name. The same control on the consent
    // page, the detail and the installed list, because it's one choice.
    const auto placement_switch = [&](Entity& into, int at, st::Placement p, bool on,
                                      const std::string& dbg) {
        auto cell = div(ctx, mk(into, at),
                        ComponentConfig{}
                            .with_size(ComponentSize{pixels(std::min(164.0f, w / 3.0f)), pixels(34)})
                            .with_flex_direction(FlexDirection::Row)
                            .with_flex_wrap(FlexWrap::NoWrap)
                            .with_align_items(AlignItems::Center)
                            .with_transparent_bg()
                            .with_roundness(0.0f)
                            .with_debug_name(dbg + "_cell"));
        const bool flipped = switch_button(ctx, cell.ent(), 1, on, dbg,
                                           std::string("Show in ") + st::placement_label(p));
        text(cell.ent(), 2, "  " + std::string(st::placement_label(p)), std::min(122.0f, w / 3.0f - 42.0f), 34,
             theme::text_primary(), theme::type::SM, dbg + "_label");
        return flipped;
    };

    if (!s.notice.empty() || !s.error.empty()) {
        Entity& card = form_card(ctx, parent, id, "");
        id += 2;
        wrapped(card, 1, s.error.empty() ? s.notice : s.error, "settings_store_notice",
                s.error.empty() ? theme::text_primary() : theme::destructive());
    }

    // ---- one plugin, in detail or on its consent page ----
    if (s.view != plugins::View::Browse) {
        const std::string key = s.selected;
        const st::Manifest* known = plugins::manifest_of(key);
        if (known == nullptr) {
            plugins::back_to_browse();
            return;
        }
        const st::Manifest manifest = *known;
        st::Install* held = plugins::install_of(key);
        const bool installed = held != nullptr && !held->deleted;
        const std::string name = store_key_name(s, key);
        auto top = row_of(parent, id++, 36, "settings_store_top");
        if (press(top.ent(), 1, s.view == plugins::View::Consent ? "Back to details"
                                                                  : "Back to plugins",
                  140, "settings_store_back")) {
            if (s.view == plugins::View::Consent) s.view = plugins::View::Detail;
            else plugins::back_to_browse();
            return;
        }
        Entity& card = form_card(ctx, parent, id, manifest.name);
        id += 2;
        text(card, 1, manifest.summary, w, 22, theme::text_primary(), theme::type::MD,
             "settings_store_summary", afterhours::colors::FontWeight::Medium);
        std::string meta = "Version " + manifest.version;
        if (!manifest.author.empty()) meta += "  \xc2\xb7  " + manifest.author;
        if (!manifest.license.empty()) meta += "  \xc2\xb7  " + manifest.license;
        if (const plugins::StoreState* store = plugins::store_of(key.substr(0, key.rfind('\n'))))
            meta += "  \xc2\xb7  " + store->name();
        text(card, 2, meta, w, 18, theme::text_secondary(), theme::type::SM,
             "settings_store_meta");

        if (s.view == plugins::View::Consent) {
            wrapped(card, 3,
                    installed ? "Review what " + manifest.name +
                                    " may do before this version runs. Nothing changes until "
                                    "you confirm."
                              : manifest.name +
                                    " runs as a web page in an isolated view. It can ask "
                                    "Hanabi for the things below, and nothing else.",
                    "settings_store_consent_intro");
            rule(card, 4);
            if (manifest.permissions.empty())
                wrapped(card, 5, "It asks for nothing from Hanabi.",
                        "settings_store_consent_none");
            int at = 10;
            for (const std::string& permission : manifest.permissions) {
                const st::PermissionInfo* info = st::permission_info(permission);
                if (info == nullptr) continue;
                text(card, at, info->label, w, 22, theme::text_primary(), theme::type::MD,
                     "settings_store_permission_" + permission,
                     afterhours::colors::FontWeight::Medium);
                wrapped(card, at + 1, info->detail,
                        "settings_store_permission_detail_" + permission);
                at += 2;
            }
            rule(card, at++);
            text(card, at++, "Show it in", w, 22, theme::text_primary(), theme::type::MD,
                 "settings_store_consent_places", afterhours::colors::FontWeight::Medium);
            auto places = row_of(card, at++, 38, "settings_store_consent_placements");
            int cell = 1;
            for (st::Placement p : manifest.placements) {
                const bool on = std::find(s.consent_placements.begin(),
                                          s.consent_placements.end(), p) !=
                                s.consent_placements.end();
                if (placement_switch(places.ent(), cell++, p, on,
                                     std::string("settings_store_consent_") +
                                         st::placement_id(p))) {
                    if (on) std::erase(s.consent_placements, p);
                    else s.consent_placements.push_back(p);
                }
            }
            wrapped(card, at++,
                    "A placement holds one plugin, so turning this one on there turns the "
                    "previous one off. Its code loads from " +
                        st::origin_of(manifest.entry_url) + ".",
                    "settings_store_consent_origin");
            auto actions = row_of(card, at++, 40, "settings_store_consent_actions");
            if (press(actions.ent(), 1, installed ? "Confirm and update" : "Install", 170,
                      "settings_store_consent_install", true)) {
                plugins::consent_install(key);
                return;
            }
            if (press(actions.ent(), 2, "Cancel", 90, "settings_store_consent_cancel")) {
                s.view = plugins::View::Detail;
                return;
            }
            return;
        }

        if (const auto error = s.detail_errors.find(key); error != s.detail_errors.end())
            wrapped(card, 3, "The full detail couldn't be read: " + error->second,
                    "settings_store_detail_error", theme::destructive());
        else if (s.details.count(key) == 0 && s.busy())
            wrapped(card, 3, "Reading the full detail\xe2\x80\xa6", "settings_store_loading");
        wrapped(card, 4, manifest.description, "settings_store_description");
        rule(card, 5);
        text(card, 6, "What it may ask Hanabi for", w, 22, theme::text_primary(),
             theme::type::MD, "settings_store_permissions_heading",
             afterhours::colors::FontWeight::Medium);
        if (manifest.permissions.empty())
            wrapped(card, 7, "Nothing. It's a page, and it stays one.",
                    "settings_store_permissions_none");
        int at = 10;
        for (const std::string& permission : manifest.permissions) {
            const st::PermissionInfo* info = st::permission_info(permission);
            if (info != nullptr)
                text(card, at++, "\xe2\x80\xa2  " + std::string(info->label), w, 20,
                     theme::text_secondary(), theme::type::SM,
                     "settings_store_detail_permission_" + permission);
        }
        rule(card, at++);
        if (!installed) {
            auto actions = row_of(card, at++, 42, "settings_store_detail_actions");
            if (press(actions.ent(), 1, "Install\xe2\x80\xa6", 130, "settings_store_install",
                      true)) {
                plugins::open_consent(key);
                return;
            }
            return;
        }
        const bool paused = !held->consent_covers_manifest();
        const bool update =
            st::compare_versions(manifest.version, held->manifest.version) > 0;
        if (paused)
            wrapped(card, at++,
                    "Paused. This version asks for more than you granted, so it won't run "
                    "until you review it.",
                    "settings_store_paused", theme::destructive());
        else if (update)
            wrapped(card, at++,
                    "Version " + manifest.version + " is available. You have " +
                        held->manifest.version + ".",
                    "settings_store_update_note");
        text(card, at++, "Show it in", w, 22, theme::text_primary(), theme::type::MD,
             "settings_store_places_heading", afterhours::colors::FontWeight::Medium);
        auto places = row_of(card, at++, 38, "settings_store_detail_placements");
        int cell = 1;
        for (st::Placement p : held->manifest.placements)
            if (placement_switch(places.ent(), cell++, p, held->shows(p),
                                 "settings_store_placement_" + name + "_" +
                                     st::placement_id(p))) {
                plugins::set_placement(key, p, !held->shows(p));
                return;
            }
        auto actions = row_of(card, at++, 42, "settings_store_installed_actions");
        int button_at = 1;
        if (paused || update) {
            if (press(actions.ent(), button_at++, paused ? "Review permissions\xe2\x80\xa6"
                                                          : "Update\xe2\x80\xa6",
                      180, "settings_store_update", true)) {
                plugins::open_consent(key);
                return;
            }
        }
        if (press(actions.ent(), button_at++, "Remove plugin", 140, "settings_store_uninstall")) {
            plugins::uninstall(key);
            return;
        }
        return;
    }

    // ---- browse ----
    if (!s.stores.empty()) {
        Entity& search = form_card(ctx, parent, id, "Plugins");
        id += 2;
        auto row = row_of(search, 1, 42, "settings_store_search_row");
        field(row.ent(), 1, s.query, w - 128.0f, "settings_store_search", "Search plugins",
              "Search plugins");
        if (press(row.ent(), 2, s.busy() ? "Refreshing\xe2\x80\xa6" : "Refresh", 112,
                  "settings_store_refresh", false, !s.busy()))
            plugins::request_refresh();
    }

    // Installed first, including anything whose store isn't configured any
    // more: a plugin somebody chose shouldn't become unmanageable because an
    // address went away.
    std::vector<st::Install*> installed;
    for (st::Install& held : s.installs)
        if (!held.deleted && st::matches(held.manifest, s.query)) installed.push_back(&held);
    if (!installed.empty()) {
        Entity& card = form_card(ctx, parent, id, "Installed");
        id += 2;
        int at = 1;
        for (st::Install* held : installed) {
            if (at > 1) rule(card, at++);
            const std::string key = held->key();
            const std::string name = store_key_name(s, key);
            auto top = row_of(card, at++, 34, "settings_store_installed_" + name);
            if (press(top.ent(), 1, held->manifest.name, std::max(120.0f, w - 190.0f),
                      "settings_store_installed_open_" + name)) {
                plugins::open_detail(key);
                return;
            }
            text(top.ent(), 2,
                 held->consent_covers_manifest() ? held->manifest.version : "Paused", 170, 34,
                 theme::text_secondary(), theme::type::SM,
                 "settings_store_installed_meta_" + name);
            auto places = row_of(card, at++, 38, "settings_store_installed_places_" + name);
            int cell = 1;
            for (st::Placement p : held->manifest.placements)
                if (placement_switch(places.ent(), cell++, p, held->shows(p),
                                     "settings_store_placement_" + name + "_" +
                                         st::placement_id(p))) {
                    plugins::set_placement(key, p, !held->shows(p));
                    return;
                }
        }
    }

    for (const plugins::StoreState& store : s.stores) {
        Entity& card = form_card(ctx, parent, id, store.name());
        id += 2;
        int at = 1;
        if (store.info && !store.info->description.empty())
            wrapped(card, at++, store.info->description, "settings_store_description_card");
        if (!store.error.empty())
            wrapped(card, at++, "Couldn't reach this store: " + store.error,
                    "settings_store_error", theme::destructive());
        if (!store.sync_error.empty())
            wrapped(card, at++, "Installs didn't sync: " + store.sync_error,
                    "settings_store_sync_error", theme::destructive());
        if (!store.loaded && store.error.empty())
            wrapped(card, at++, "Reading the catalog\xe2\x80\xa6", "settings_store_reading");
        int shown = 0;
        for (const st::Manifest& manifest : store.catalog) {
            if (!st::matches(manifest, s.query)) continue;
            if (shown++ > 0 || at > 1) rule(card, at++);
            const std::string key = plugins::key_of(store.config.url, manifest.id);
            const std::string name = store_key_name(s, key);
            st::Install* held = plugins::install_of(key);
            const bool is_installed = held != nullptr && !held->deleted;
            auto top = row_of(card, at++, 34, "settings_store_row_" + name);
            text(top.ent(), 1, manifest.name, std::max(100.0f, w - 150.0f), 34,
                 theme::text_primary(), theme::type::MD, "settings_store_name_" + name,
                 afterhours::colors::FontWeight::SemiBold);
            const std::string action =
                !is_installed ? "View"
                : st::compare_versions(manifest.version, held->manifest.version) > 0
                    ? "Update"
                    : "Installed";
            if (press(top.ent(), 2, action, 112, "settings_store_plugin_" + name,
                      action == "Update")) {
                plugins::open_detail(key);
                return;
            }
            text(card, at++, manifest.summary, w, 20, theme::text_secondary(), theme::type::SM,
                 "settings_store_row_summary_" + name);
            std::string meta = manifest.version;
            if (!manifest.author.empty()) meta += "  \xc2\xb7  " + manifest.author;
            for (st::Placement p : manifest.placements)
                meta += "  \xc2\xb7  " + std::string(st::placement_label(p));
            text(card, at++, meta, w, 18, theme::text_faint(), theme::type::XS,
                 "settings_store_row_meta_" + name);
        }
        if (store.loaded && shown == 0)
            wrapped(card, at++,
                    s.query.empty() ? "This store has no plugins yet."
                                    : "No plugin here matches that search.",
                    "settings_store_empty");
        if (store.rejected > 0)
            wrapped(card, at++,
                    std::to_string(store.rejected) +
                        " catalog entries weren't shown because this build couldn't stand "
                        "behind them.",
                    "settings_store_rejected");
        if (store.truncated)
            wrapped(card, at++, "The catalog is longer than Hanabi reads in one visit.",
                    "settings_store_truncated");
    }

    Entity& stores = form_card(ctx, parent, id, "Plugin stores");
    id += 2;
    int at = 1;
    if (s.stores.empty())
        wrapped(stores, at++,
                "Hanabi ships with no store. Add the address of one you trust and its plugins "
                "appear here; nothing is installed until you choose it and see what it asks "
                "for.",
                "settings_store_none");
    for (std::size_t i = 0; i < s.stores.size(); ++i) {
        const plugins::StoreState& store = s.stores[i];
        if (at > 1) rule(stores, at++);
        auto row = row_of(stores, at++, 36, "settings_store_config_" + std::to_string(i));
        const bool removable = store.config.source == plugins::Source::Settings;
        text(row.ent(), 1,
             store.config.url + "  \xc2\xb7  " + source_label(store.config.source) +
                 (store.info && store.info->install_sync ? "  \xc2\xb7  install sync" : ""),
             std::max(100.0f, w - (removable ? 110.0f : 0.0f)), 36, theme::text_primary(),
             theme::type::SM, "settings_store_url_" + std::to_string(i));
        if (removable &&
            press(row.ent(), 2, "Remove", 92, "settings_store_remove_" + std::to_string(i))) {
            plugins::remove_store(store.config.url);
            return;
        }
    }
    auto add = row_of(stores, at++, 44, "settings_store_add_row");
    field(add.ent(), 1, s.new_store_url, w - 138.0f, "settings_store_new_url",
          "https://example.com/store", "Store URL");
    if (press(add.ent(), 2, "Add store", 122, "settings_store_add", true)) {
        s.error = plugins::add_store(s.new_store_url);
        if (s.error.empty()) {
            s.new_store_url.clear();
        }
        return;
    }
    wrapped(stores, at++,
            "A store that needs a token belongs in .settings.json, where the credential stays "
            "out of exported settings. Plain HTTP works only on this Mac.",
            "settings_store_help");
}

}  // namespace ecs
