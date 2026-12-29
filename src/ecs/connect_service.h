#pragma once

// Connection > Services, and the Connect Service sheet behind it.
//
// Butterfly owns the services, so this file holds no config of its own: the
// row draws whatever discovery last said, and the sheet sends one provider
// document to Butterfly to test or to write. Save doesn't rebuild anything
// here either. It raises butterflyReloadRequested and the backend switch
// refetches discovery, which is how a service saved in this sheet reaches
// the sidebar without a relaunch.
//
// The round trips run on a worker, because a test against an address that
// doesn't answer takes as long as its timeout does and the window shouldn't
// spend that time frozen. One at a time, sheet and row together, since two
// would race Butterfly's state.
//
// Validation stays Butterfly's, apart from empty fields and the proxy port.
// It knows which addresses it will dial and what a provider file may hold,
// and a second copy of those rules here would drift from the one that
// decides. Its refusal comes back in its own words and stays in the sheet,
// beside the fields that caused it.

#include <chrono>
#include <future>
#include <string>
#include <utility>

#include "../../vendor/nlohmann/json.hpp"
#include "../ui/edged_field.h"
#include "../ui/link_detect.h"  // hanabi::links::open, for the providers folder
#include "../ui/overlay_lifecycle.h"
#include "../ui/secondary_surface.h"
#include "keyboard_focus.h"
#include "ui_imports.h"

namespace ecs {

namespace connect_service {

// The templates, in the order ConnectService::kind counts them. The ids are
// Butterfly's own spellings for a provider file.
inline constexpr const char* kKinds[4] = {"pelican", "muse", "openai_compat",
                                          "butterfly_remote"};
inline constexpr const char* kTitles[4] = {
    "Pelican", "Muse", "OpenAI-compatible or local server", "Remote Butterfly"};
inline constexpr const char* kDebug[4] = {"pelican", "muse", "local_server",
                                          "remote_butterfly"};

inline std::string trimmed(std::string in) {
    const std::size_t first = in.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    return in.substr(first, in.find_last_not_of(" \t\r\n") - first + 1);
}

// A provider id from the name the reader chose: lowercase words joined by
// dashes, inside the alphabet and length the settings parser allows. The
// sheet shows the file it makes rather than offering the id as a field,
// because nobody connects a service in order to name a file.
inline std::string slug(const std::string& name) {
    std::string out;
    for (const unsigned char c : name) {
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
            out.push_back(static_cast<char>(c));
        else if (c >= 'A' && c <= 'Z')
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        else if (!out.empty() && out.back() != '-')
            out.push_back('-');
        if (out.size() >= 64) break;
    }
    while (!out.empty() && out.back() == '-') out.pop_back();
    return out;
}

// What a kind is called in the Services list. An unknown one shows as
// Butterfly spelled it: it's serving something this build hasn't heard of,
// and hiding the row would be worse than showing a plain word.
inline std::string kind_label(const std::string& kind) {
    if (kind == "pelican") return "Pelican";
    if (kind == "muse") return "Muse";
    if (kind == "openai_compat") return "Chat server";
    if (kind == "butterfly_remote") return "Remote Butterfly";
    return kind;
}

// The providers folder is only this Mac's to open when Butterfly is. A
// Butterfly across Tailscale reports a path on its own disk, and handing
// that path to Finder here would open whatever happens to share the name.
inline bool on_this_mac(const std::string& url) {
    return url.find("//127.0.0.1") != std::string::npos ||
           url.find("//localhost") != std::string::npos ||
           url.find("//[::1]") != std::string::npos;
}

// A folder path as a file URL, with the characters a path may hold and a
// URL may not taken care of. A providers folder under a name with a space
// in it is ordinary, not an edge case.
inline std::string file_url(const std::string& path) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out = "file://";
    for (const unsigned char c : path) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                           (c >= '0' && c <= '9') || c == '/' || c == '.' ||
                           c == '-' || c == '_' || c == '~';
        if (plain) {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 15]);
        }
    }
    return out;
}

// Butterfly's test detail is a clause, and the client may add a model
// list after it. The sheet shows it as the sentence it nearly is.
inline std::string as_sentence(std::string words) {
    words = trimmed(words);
    if (words.empty()) return words;
    if (words[0] >= 'a' && words[0] <= 'z')
        words[0] = static_cast<char>(words[0] - 'a' + 'A');
    const char last = words.back();
    if ((last >= 'a' && last <= 'z') || (last >= 'A' && last <= 'Z') ||
        (last >= '0' && last <= '9') || last == ')')
        words.push_back('.');
    return words;
}

// What a machine's state is called beside its dot. Butterfly's spelling
// stays in the document; the reader gets words, and a state this build
// hasn't heard of still shows rather than hiding the machine.
inline std::string state_label(const std::string& state) {
    if (state == "ok") return "Answering";
    if (state == "refused") return "Refused";
    if (state == "timed_out") return "Timed out";
    if (state == "unreachable") return "No route";
    if (state == "name_not_found") return "Name not found";
    if (state == "tls") return "TLS failed";
    if (state == "unauthorized") return "Token refused";
    if (state == "http_error") return "HTTP error";
    if (state == "wrong_protocol") return "Not a Butterfly";
    if (state == "closed") return "Closed early";
    if (state == "config") return "Not configured";
    if (state == "not_checked") return "Not checked";
    return state;
}

inline constexpr const char* kMachineIcons[6] = {"node", "cpu", "network",
                                                 "drive", "home", "atom"};

// The facts under a machine's name: what it is, what it's running, and
// the trace id the other end can also name. No address, ever.
inline std::string machine_facts(const api::butterfly::MachineInfo& m) {
    std::string out = m.this_machine ? "This machine" : "Remote Butterfly";
    const auto add = [&](const std::string& fact) {
        if (!fact.empty()) out += "  \xc2\xb7  " + fact;
    };
    add(m.platform == "darwin" ? "macOS" : m.platform);
    if (m.version >= 0) add("Butterfly " + std::to_string(m.version));
    add(std::to_string(m.services) + (m.services == 1 ? " service" : " services"));
    if (m.latency_ms > 0) add(std::to_string(m.latency_ms) + " ms");
    if (!m.trace_id.empty()) add("trace " + m.trace_id);
    if (!m.this_machine && !m.reported_name.empty() && m.reported_name != m.name)
        add("calls itself " + m.reported_name);
    return out;
}

inline const char* permission_words(int state) {
    return state == 1 ? "allowed" : state == 2 ? "not allowed"
           : state == 3 ? "not asked yet" : "unknown";
}

// The provider document one template makes, or the reason there isn't one
// yet. Only the fields that template needs go in, and optional ones stay
// out entirely when they're empty, so the file Butterfly writes reads the
// way a person would have written it.
inline std::string provider_json(const AppComponent::ConnectService& s,
                                 std::string* problem) {
    using nlohmann::json;
    const int kind = std::clamp(s.kind, 0, 3);
    const std::string name = trimmed(s.names[static_cast<std::size_t>(kind)]);
    const auto refuse = [&](const std::string& why) {
        *problem = why;
        return std::string();
    };
    if (name.empty()) return refuse("Give the service a name.");
    const std::string id = slug(name);
    if (id.empty())
        return refuse("That name doesn't make a usable file name. Use some letters.");

    json doc;
    doc["id"] = id;
    doc["name"] = name;
    doc["kind"] = kKinds[kind];
    const auto need = [&](const char* label, const std::string& typed,
                          std::string* out) {
        *out = trimmed(typed);
        if (!out->empty()) return true;
        *problem = std::string(label) + " is empty.";
        return false;
    };
    std::string a, b, c, d;

    if (kind == 0) {
        if (!need("Host", s.host, &a) || !need("Mint host", s.mintHost, &b) ||
            !need("Verifier", s.verifier, &c) || !need("Proxy host", s.proxyHost, &d))
            return {};
        const std::string port = trimmed(s.proxyPort);
        int value = 0;
        for (const char ch : port) {
            if (ch < '0' || ch > '9') { value = -1; break; }
            value = value * 10 + (ch - '0');
            if (value > 65535) break;
        }
        if (port.empty() || value < 1 || value > 65535)
            return refuse("The proxy port needs to be a number from 1 to 65535.");
        doc["type"] = "journal";
        doc["host"] = a;
        doc["mint_host"] = b;
        doc["verifier"] = c;
        doc["proxy_host"] = d;
        doc["proxy_port"] = value;
        if (!trimmed(s.appId).empty()) doc["app_id"] = trimmed(s.appId);
    } else if (kind == 3) {
        if (!need("Address", s.urls[3], &a)) return {};
        doc["url"] = a;
        if (!trimmed(s.tokenEnv).empty()) doc["token_env"] = trimmed(s.tokenEnv);
    } else {
        const std::size_t at = static_cast<std::size_t>(kind);
        if (!need("Address", s.urls[at], &a) || !need("Model", s.models[at], &b))
            return {};
        doc["base_url"] = a;
        doc["model"] = b;
        // The bridge keeps conversations of its own, so it has to know which
        // chat a completion belongs to. No other server learns a chat id.
        if (kind == 1) doc["send_chat_id"] = true;
        else if (!trimmed(s.keyEnv).empty()) doc["api_key_env"] = trimmed(s.keyEnv);
    }
    return doc.dump();
}

}  // namespace connect_service

inline void SettingsSystem::drive_butterfly_work(AppComponent& app) {
    auto& s = app.connectService;
    if (s.work == 0) return;
    if (!s.pending.valid() ||
        s.pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return;
    const int work = s.work;
    const auto [ok, words] = s.pending.get();
    s.work = 0;
    if (work == 1) {
        s.statusOk = ok;
        s.status = words.empty()
                       ? (ok ? "It answered." : "It didn't answer.")
                       : connect_service::as_sentence(words);
    } else if (work == 2) {
        if (!ok) {
            s.statusOk = false;
            s.status = words.empty() ? "Butterfly didn't save it." : words;
            return;
        }
        s.close();
        app.butterflyReloadRequested = true;
    } else {
        s.notice = ok ? std::string()
                      : (words.empty() ? "Butterfly didn't finish that."
                                       : words);
        // Butterfly re-read its folder, asked a machine again, or saved
        // the catalog; this window still holds the old discovery until
        // the backend switch asks again.
        if (ok) {
            if (work == 5) s.editingMachine.clear();
            app.butterflyReloadRequested = true;
        }
    }
}

inline void SettingsSystem::render_services_row(UIContext<InputAction>& ctx,
                                                Entity& parent,
                                                AppComponent& app) {
    namespace cs = connect_service;
    auto& s = app.connectService;
    const api::butterfly::State& butterfly = api::butterfly::state();
    row_name(ctx, parent, 180, "Machines and services", "settings_services");
    if (butterfly.connected && !butterfly.name.empty())
        readout_line(ctx, parent, 181, butterfly.name, "settings_butterfly_name",
                     false);
    pendingRowLine_ = nullptr;
    // A keyboard activation of this row belongs to no one button in it, so
    // it can't be left standing for a control to collect.
    rowActivate_ = false;

    const float w = content_w();
    // The store pane's button, for the same reason it has one: Settings'
    // action_button also answers to a keyboard activation of the whole row,
    // which is right for a row with one button and wrong for a row with three.
    const bool busy = s.work != 0;
    bool anchored = false;
    const auto press = [&](Entity& into, int at, const std::string& label,
                           const std::string& dbg, bool primary) {
        const float bw = std::ceil(theme::text_px(
                             label.c_str(), theme::type::SM,
                             afterhours::colors::FontWeight::Medium)) +
                         24.0f;
        hanabi::control::State state;
        state.disabled = busy;
        const theme::Color filled = hanabi::control::filled_fill(
            state, theme::resolved().accent_fill, card_color());
        auto btn = button(ctx, mk(into, at),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(std::min(w, bw)), pixels(28)})
                .with_margin(Margin{.right = pixels(8)})
                .with_custom_background(
                    primary ? filled
                            : theme::over_opacity(theme::text_primary(),
                                                  card_color(), 0.10))
                .with_custom_hover_bg(primary ? filled
                                              : theme::button_hover_on(card_color()))
                .with_custom_text_color(
                    busy ? theme::disabled_text()
                         : primary ? theme::on_accent() : theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_font_weight(afterhours::colors::FontWeight::Medium)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_disabled(busy)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_corner_radius(7.0f)
                .with_debug_name(dbg));
        hanabi::a11y::set_name(btn.ent(), label);
        if (!anchored) { anchored = true; anchor_control(btn.ent()); }
        return !busy && static_cast<bool>(btn);
    };
    const auto start_reload = [&] {
        s.notice.clear();
        s.work = 3;
        s.pending = std::async(std::launch::async, [] {
            std::string error;
            const bool ok = api::butterfly::reload(&error);
            return std::pair<bool, std::string>{ok, error};
        });
    };

    if (!butterfly.connected) {
        // One line, and no buttons that can't work. A Butterfly somebody
        // named is the one exception: reloading is exactly what fixes a
        // process that has since come back, so that button stands alone.
        help_line(ctx, parent, 182,
                  butterfly.error.empty()
                      ? "Butterfly isn't connected, so services can't be changed here."
                      : butterfly.error,
                  "connect_service_disconnected");
        if (!butterfly.url.empty()) {
            if (!s.notice.empty())
                help_line(ctx, parent, 183, s.notice, "connect_service_notice");
            auto row = div(ctx, mk(parent, 184),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(w), pixels(40)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name("connect_service_upkeep"));
            if (press(row.ent(), 1,
                      s.work == 3 ? "Reloading\xe2\x80\xa6" : "Reload services",
                      "connect_service_reload", false))
                start_reload();
        }
        return;
    }


    int id = 400;
    const auto subhead = [&](const std::string& text, const std::string& dbg) {
        div(ctx, mk(parent, id++),
            ComponentConfig{}
                .with_label(text)
                .with_size(ComponentSize{pixels(w), pixels(28)})
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_font_weight(afterhours::colors::FontWeight::SemiBold)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name(dbg));
    };

    if (!butterfly.machines.empty()) subhead("Machines", "machine_heading");
    for (const api::butterfly::MachineInfo& m : butterfly.machines) {
        const std::string key = m.this_machine ? std::string("\x01this") : m.id;
        const std::string dbg = "machine_" + (m.this_machine ? std::string("this") : m.id);
        const std::string tail = cs::state_label(m.state);
        const theme::Color dot = m.ok ? theme::success()
                                 : m.state == "not_checked" ? theme::text_faint()
                                 : m.state == "unauthorized" || m.state == "config"
                                       ? theme::warning()
                                       : theme::destructive();
        auto row = div(ctx, mk(parent, id++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(36)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(dbg));
        hanabi::a11y::set_name(row.ent(), m.name + ", " + tail + ". " + m.detail);
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(16), pixels(36)})
                .with_transparent_bg().with_roundness(0.0f)
                .with_on_draw_fg([dot](RectangleType r) {
                    afterhours::draw_circle(
                        static_cast<int>(r.x + r.width * 0.5f),
                        static_cast<int>(r.y + r.height * 0.5f),
                        hanabi::viewport::px(4.0f), dot);
                })
                .with_debug_name(dbg + "_dot"));
        div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(24), pixels(36)})
                .with_transparent_bg().with_roundness(0.0f)
                .with_on_draw_fg(hanabi::icons::draw_fg(
                    m.icon.empty() ? "node" : m.icon, "", theme::text_secondary(), 15.0f))
                .with_debug_name(dbg + "_icon"));
        const float tailW = std::ceil(theme::text_px(tail.c_str(), theme::type::SM)) + 10.0f;
        const float buttonsW = m.this_machine ? 76.0f : 148.0f;
        div(ctx, mk(row.ent(), 3),
            ComponentConfig{}
                .with_label(m.name)
                .with_size(ComponentSize{
                    pixels(std::max(60.0f, w - 40.0f - tailW - buttonsW)), pixels(36)})
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(form_body_px())
                .with_font_weight(afterhours::colors::FontWeight::Medium)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name(dbg + "_name"));
        div(ctx, mk(row.ent(), 4),
            ComponentConfig{}
                .with_label(tail)
                .with_size(ComponentSize{pixels(tailW), pixels(36)})
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_text_color(m.ok ? theme::text_secondary() : dot)
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Right)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name(dbg + "_state"));
        int at = 5;
        if (!m.this_machine &&
            press(row.ent(), at++, s.work == 4 ? "Asking\xe2\x80\xa6" : "Retry",
                  dbg + "_retry", false)) {
            s.notice.clear(); s.work = 4;
            const std::string wanted = m.id;
            s.pending = std::async(std::launch::async, [wanted] {
                std::string error;
                return std::pair<bool, std::string>{
                    api::butterfly::diagnose(wanted, &error), error};
            });
        }
        if (press(row.ent(), at++, "Edit\xe2\x80\xa6", dbg + "_edit", false)) {
            s.editingMachine = key;
            s.machineName = m.name;
            s.machineIcon = m.icon.empty() ? "node" : m.icon;
            s.machineFocusFrames = 3;
        }
        help_line(ctx, parent, id++, cs::machine_facts(m), dbg + "_facts");
        // A machine that answered needs no sentence. One that didn't gets
        // the specific reason, because the dot alone sends the reader to
        // check the wrong thing.
        if (!m.ok && !m.detail.empty())
            help_line(ctx, parent, id++,
                      cs::as_sentence(m.detail), dbg + "_detail");
        if (m.this_machine)
            help_line(ctx, parent, id++,
                      std::string("Your permissions: notifications ") +
                          cs::permission_words(native_permission_notifications()) +
                          ", screen recording " +
                          cs::permission_words(native_permission_screen_recording()) + ".",
                      dbg + "_permissions");
        if (s.editingMachine != key) continue;

        auto fieldRow = div(ctx, mk(parent, id++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(42)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg().with_roundness(0.0f)
                .with_debug_name(dbg + "_editor"));
        auto chrome = hanabi::ui::built_config(
            ComponentConfig{}
                .with_size(ComponentSize{pixels(std::max(120.0f, w - 150.0f)), pixels(36)})
                .with_custom_background(theme::panel_bg_2())
                .with_border(theme::border(), pixels(1.0f))
                .with_corner_radius(hanabi::surface::kControlCorner)
                .with_disabled(busy));
        auto input = hanabi::ui::edged_text_input(
            ctx, mk(fieldRow.ent(), 1), s.machineName, chrome, dbg + "_name_field",
            theme::type::chrome_points(theme::type::INPUT_PT), "");
        hanabi::a11y::set_name(input.ent(), "Machine name");
        if (s.machineFocusFrames > 0) {
            --s.machineFocusFrames;
            if (!busy) ctx.set_focus(focusable_field(input.ent()));
        }
        if (press(fieldRow.ent(), 2, s.work == 5 ? "Saving\xe2\x80\xa6" : "Save",
                  dbg + "_save", true)) {
            using nlohmann::json;
            json doc;
            if (m.this_machine) doc["this_machine"] = true;
            else doc["id"] = m.id;
            doc["name"] = cs::trimmed(s.machineName);
            doc["icon"] = s.machineIcon;
            s.notice.clear(); s.work = 5;
            const std::string body = doc.dump();
            s.pending = std::async(std::launch::async, [body] {
                std::string error;
                return std::pair<bool, std::string>{
                    api::butterfly::save_machine(body, &error), error};
            });
        }
        if (press(fieldRow.ent(), 3, "Cancel", dbg + "_cancel", false))
            s.editingMachine.clear();
        auto iconRow = div(ctx, mk(parent, id++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(40)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg().with_roundness(0.0f)
                .with_debug_name(dbg + "_icons"));
        int slot = 1;
        for (const char* icon : cs::kMachineIcons) {
            const bool chosen = s.machineIcon == icon;
            auto btn = button(ctx, mk(iconRow.ent(), slot++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(36), pixels(32)})
                    .with_margin(Margin{.right = pixels(6)})
                    .with_custom_background(chosen ? theme::selected_bg()
                                                   : theme::over_opacity(theme::text_primary(), card_color(), 0.08))
                    .with_custom_hover_bg(theme::button_hover_on(card_color()))
                    .with_click_activation(ClickActivationMode::Press)
                    .with_disabled(busy)
                    .with_corner_radius(7.0f)
                    .with_on_draw_fg(hanabi::icons::draw_fg(
                        icon, "", chosen ? theme::text_primary() : theme::text_secondary(), 16.0f))
                    .with_debug_name(dbg + "_icon_" + icon));
            hanabi::a11y::set_name(btn.ent(), std::string("Icon ") + icon +
                                                  (chosen ? ", selected" : ""));
            if (btn && !busy) s.machineIcon = icon;
        }
        if (!m.this_machine) {
            for (const int move : {-1, 1}) {
                if (!press(iconRow.ent(), slot++, move < 0 ? "Earlier" : "Later",
                           dbg + (move < 0 ? "_earlier" : "_later"), false))
                    continue;
                using nlohmann::json;
                const std::string body = json{{"id", m.id}, {"move", move}}.dump();
                s.notice.clear(); s.work = 5;
                s.pending = std::async(std::launch::async, [body] {
                    std::string error;
                    return std::pair<bool, std::string>{
                        api::butterfly::save_machine(body, &error), error};
                });
            }
        }
    }
    subhead("Services", "connect_service_heading");
    id = 190;
    if (std::none_of(butterfly.services.begin(), butterfly.services.end(),
                     [](const auto& service) { return service.kind != "butterfly_remote"; })) {
        help_line(ctx, parent, id++, "No services yet.", "connect_service_none");
    }
    for (const api::butterfly::ServiceInfo& service : butterfly.services) {
        if (service.kind == "butterfly_remote") continue;  // a machine, above
        const std::string dbg = "connect_service_service_" + service.id;
        const std::string tail =
            cs::kind_label(service.kind) +
            (service.ok ? "" : "  \xc2\xb7  not available");
        const float tailW =
            std::min(w * 0.5f, std::ceil(theme::text_px(tail.c_str(), theme::type::SM)) + 12.0f);
        auto row = div(ctx, mk(parent, id++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(32)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(dbg));
        hanabi::a11y::set_name(row.ent(), service.name + ", " + tail);
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_label(service.name.empty() ? service.id : service.name)
                .with_size(ComponentSize{pixels(std::max(40.0f, w - tailW)), pixels(32)})
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(form_body_px())
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name(dbg + "_name"));
        div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label(tail)
                .with_size(ComponentSize{pixels(tailW), pixels(32)})
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_text_color(service.ok ? theme::text_secondary()
                                                   : theme::destructive())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Right)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name(dbg + "_kind"));
        // Butterfly's own words about a service that isn't working. A
        // working one needs no sentence under it.
        if (!service.ok && !service.detail.empty())
            help_line(ctx, parent, id++, service.detail, dbg + "_detail");
    }
    if (!s.notice.empty())
        help_line(ctx, parent, id++, s.notice, "connect_service_notice");


    // Two lines rather than one that wraps where it lands: connecting is the
    // ask, and the folder and reload are upkeep beside each other. A narrow
    // pane keeps all three this way too.
    auto open = div(ctx, mk(parent, id++),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(w), pixels(40)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("connect_service_actions"));
    if (press(open.ent(), 1, "Connect Service\xe2\x80\xa6", "connect_service_open", true)) {
        s.close();
        s.open = true;
        s.focusFrames = 3;
    }
    auto upkeep = div(ctx, mk(parent, id++),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(w), pixels(40)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("connect_service_upkeep"));
    int at = 1;
    if (!butterfly.providers_dir.empty() && cs::on_this_mac(butterfly.url) &&
        press(upkeep.ent(), at++, "Open providers folder", "connect_service_folder",
              false))
        hanabi::links::open(cs::file_url(butterfly.providers_dir));
    if (!butterfly.machines.empty() &&
        press(upkeep.ent(), at++, s.work == 4 ? "Asking\xe2\x80\xa6" : "Check machines",
              "machine_check_all", false)) {
        s.notice.clear(); s.work = 4;
        s.pending = std::async(std::launch::async, [] {
            std::string error;
            return std::pair<bool, std::string>{api::butterfly::diagnose("", &error), error};
        });
    }
    if (press(upkeep.ent(), at++, s.work == 3 ? "Reloading\xe2\x80\xa6" : "Reload services",
              "connect_service_reload", false))
        start_reload();
}

inline void SettingsSystem::render_connect_service_sheet(
    UIContext<InputAction>& ctx, AppComponent& app) {
    namespace cs = connect_service;
    auto& s = app.connectService;
    if (!s.open) return;
    if (app.escape == EscapeIntent::CloseConnectService) {
        s.close();
        return;
    }
    constexpr int kLayer = 13;
    const bool busy = s.work != 0;
    s.kind = std::clamp(s.kind, 0, 3);
    const int kind = s.kind;
    // Pelican carries a journal endpoint, so it asks for more than the
    // others. The sheet takes the height its template needs instead of
    // leaving the short ones standing in an empty box.
    const int fieldRows = kind == 0 ? 6 : kind == 2 ? 4 : 3;

    Entity& uiRoot = ui_imm::getUIRootEntity();
    const float sw = hanabi::viewport::width();
    const float sh = hanabi::viewport::height();
    const float wantedW = 520.0f;
    const float innerGuess = std::min(wantedW, std::max(200.0f, sw - 48.0f)) -
                             2.0f * hanabi::surface::kSheetPadH;
    const auto statusLines = s.status.empty()
                                 ? std::vector<std::string>{}
                                 : wrap_form_text(s.status, theme::type::SM,
                                                  innerGuess - 12.0f);
    const float statusH = statusLines.empty()
                              ? 8.0f
                              : 16.0f * static_cast<float>(statusLines.size()) + 12.0f;
    const float wantedH = 2.0f * hanabi::surface::kSheetPadV + 26.0f + 150.0f +
                          14.0f + 42.0f * static_cast<float>(fieldRows) +
                          20.0f + statusH + 50.0f;
    const auto panelRect = hanabi::surface::centered(sw, sh, wantedW, wantedH);
    const float innerW = panelRect.width - 2.0f * hanabi::surface::kSheetPadH;

    auto backdrop = button(ctx, mk(uiRoot, 8700),
                           hanabi::surface::scrim(sw, sh, kLayer - 1)
                               .with_debug_name("connect_service_backdrop"));
    if (!busy && hanabi::overlay::dismisses(static_cast<bool>(backdrop),
                                            ctx.mouse.pos.x, ctx.mouse.pos.y,
                                            panelRect)) {
        s.close();
        return;
    }
    auto panel = div(ctx, mk(uiRoot, 8710),
                     hanabi::surface::sheet(panelRect, kLayer)
                         .with_debug_name("connect_service_panel"));
    Entity& p = panel.ent();

    const auto label = [&](Entity& into, int at, const std::string& text, float width,
                           float height, theme::Color ink, float px,
                           const std::string& dbg) {
        div(ctx, mk(into, at),
            ComponentConfig{}
                .with_label(text.empty() ? std::string(" ") : text)
                .with_size(ComponentSize{pixels(std::max(20.0f, width)), pixels(height)})
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_text_color(ink)
                .with_font_size(px)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_render_layer(kLayer)
                .with_debug_name(dbg));
    };
    const auto row_of = [&](Entity& into, int at, float height, const std::string& dbg) {
        return div(ctx, mk(into, at),
                   ComponentConfig{}
                       .with_size(ComponentSize{pixels(innerW), pixels(height)})
                       .with_flex_direction(FlexDirection::Row)
                       .with_flex_wrap(FlexWrap::NoWrap)
                       .with_align_items(AlignItems::Center)
                       .with_transparent_bg()
                       .with_roundness(0.0f)
                       .with_render_layer(kLayer)
                       .with_debug_name(dbg));
    };
    const auto gap = [&](Entity& into, int at, float width, float height,
                         const std::string& dbg) {
        div(ctx, mk(into, at),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(width), pixels(height)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(kLayer)
                .with_debug_name(dbg));
    };

    label(p, 1, "Connect Service", innerW, 26, theme::text_primary(),
          theme::type::LG, "connect_service_title");

    // What the reader is connecting comes first, because it decides every
    // field below it.
    for (int k = 0; k < 4; ++k) {
        const bool chosen = k == kind;
        hanabi::control::State state;
        state.selected = chosen;
        state.disabled = busy;
        auto option = button(ctx, mk(p, 10 + k),
            hanabi::surface::option_row(innerW, 32.0f, state, kLayer)
                // The check carries the inset too: padding on a labelled
                // button pushes nothing, since a label isn't a child.
                .with_label((chosen ? "  \xe2\x9c\x93  " : "       ") +
                            std::string(cs::kTitles[k]))
                .with_margin(Margin{.top = pixels(k == 0 ? 10.0f : 4.0f)})
                .with_font_size(theme::type::SM)
                .with_font_weight(chosen ? afterhours::colors::FontWeight::Medium
                                         : afterhours::colors::FontWeight::Regular)
                .with_alignment(TextAlignment::Left)
                .with_align_items(AlignItems::Center)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name(std::string("connect_service_template_") + cs::kDebug[k]));
        hanabi::a11y::set_name(option.ent(), std::string(cs::kTitles[k]) +
                                                 (chosen ? ", selected" : ""));
        if (option && !busy && !chosen) {
            s.kind = k;
            s.status.clear();
            s.focusFrames = 2;
        }
    }

    const float labelW = std::min(132.0f, innerW * 0.32f);
    int id = 20;
    const auto field = [&](Entity& into, int at, std::string& value, float width,
                           const std::string& dbg, const char* placeholder,
                           const std::string& name) -> Entity& {
        auto chrome = hanabi::ui::built_config(
            ComponentConfig{}
                          .with_size(ComponentSize{pixels(std::max(50.0f, width)),
                                                   pixels(36)})
                          .with_custom_background(theme::panel_bg_2())
                          .with_border(theme::border(), pixels(1.0f))
                          .with_corner_radius(hanabi::surface::kControlCorner)
                          .with_disabled(busy)
                          .with_render_layer(kLayer));
        auto input = hanabi::ui::edged_text_input(
            ctx, mk(into, at), value, chrome, dbg,
            theme::type::chrome_points(theme::type::INPUT_PT), placeholder);
        hanabi::a11y::set_name(input.ent(), name);
        return input.ent();
    };
    const auto field_row = [&](const std::string& name, std::string& value,
                               const std::string& dbg, const char* placeholder) -> Entity& {
        auto row = row_of(p, id, 42, dbg + "_row");
        id += 1;
        label(row.ent(), 1, name, labelW, 42, theme::text_secondary(),
              theme::type::SM, dbg + "_label");
        return field(row.ent(), 2, value, innerW - labelW, dbg, placeholder, name);
    };

    gap(p, 19, innerW, 14, "connect_service_fields_gap");
    const std::size_t at = static_cast<std::size_t>(kind);
    Entity& nameField = field_row("Name", s.names[at], "connect_service_name", "");
    // The caret lands in the first field, the way the rename prompt's does.
    // A short window rather than one frame, because the field has to have
    // been rendered once before it can be grabbed.
    if (s.focusFrames > 0) {
        --s.focusFrames;
        if (!busy) ctx.set_focus(focusable_field(nameField));
    }
    if (kind == 0) {
        field_row("Host", s.host, "connect_service_host", "");
        field_row("Mint host", s.mintHost, "connect_service_mint_host", "");
        field_row("Verifier", s.verifier, "connect_service_verifier", "");
        auto row = row_of(p, id++, 42, "connect_service_proxy_row");
        label(row.ent(), 1, "Proxy", labelW, 42, theme::text_secondary(),
              theme::type::SM, "connect_service_proxy_label");
        const float portW = 92.0f;
        field(row.ent(), 2, s.proxyHost, std::max(60.0f, innerW - labelW - portW - 8.0f),
              "connect_service_proxy_host", "", "Proxy host");
        gap(row.ent(), 3, 8, 1, "connect_service_proxy_gap");
        field(row.ent(), 4, s.proxyPort, portW, "connect_service_proxy_port", "",
              "Proxy port");
        field_row("App ID", s.appId, "connect_service_app_id", "Optional");
    } else if (kind == 3) {
        field_row("Address", s.urls[at], "connect_service_url", "http://studio:18620");
        field_row("Token env var", s.tokenEnv, "connect_service_token_env", "Optional");
    } else {
        field_row("Address", s.urls[at], "connect_service_url",
                  kind == 1 ? "" : "http://127.0.0.1:8000/v1");
        field_row("Model", s.models[at], "connect_service_model", "");
        if (kind == 2)
            field_row("API key env var", s.keyEnv, "connect_service_key_env",
                      "Optional");
    }

    const std::string file = cs::slug(cs::trimmed(s.names[at]));
    label(p, 40, file.empty() ? std::string() : file + ".json", innerW, 20,
          theme::text_faint(), theme::type::XS, "connect_service_id");

    for (std::size_t k = 0; k < statusLines.size(); ++k)
        label(p, 50 + static_cast<int>(k), statusLines[k], innerW, 16,
              s.statusOk ? theme::success() : theme::destructive(),
              theme::type::SM, "connect_service_status_" + std::to_string(k + 1));
    gap(p, 59, innerW, statusLines.empty() ? statusH : 12.0f,
        "connect_service_status_gap");

    auto actions = row_of(p, 70, 50, "connect_service_sheet_actions");
    const auto sheet_button = [&](int atId, const std::string& text, float width,
                                  bool primary, const std::string& dbg) {
        hanabi::control::State state;
        state.disabled = busy;
        auto btn = button(ctx, mk(actions.ent(), atId),
            hanabi::surface::action_button(width, primary, kLayer, state)
                .with_label(text)
                .with_font_size(theme::type::SM)
                .with_justify_content(JustifyContent::Center)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name(dbg));
        hanabi::a11y::set_name(btn.ent(), text);
        return !busy && static_cast<bool>(btn);
    };
    const auto start = [&](int work) {
        std::string problem;
        const std::string doc = cs::provider_json(s, &problem);
        if (doc.empty()) {
            s.statusOk = false;
            s.status = problem;
            return;
        }
        s.status.clear();
        s.work = work;
        s.pending = std::async(std::launch::async, [doc, work] {
            std::string words;
            const bool ok = work == 1 ? api::butterfly::test_provider(doc, &words)
                                      : api::butterfly::save_provider(doc, &words);
            return std::pair<bool, std::string>{ok, words};
        });
    };
    if (sheet_button(1, s.work == 1 ? "Testing\xe2\x80\xa6" : "Test Connection",
                     140.0f, false, "connect_service_test"))
        start(1);
    gap(actions.ent(), 2, std::max(0.0f, innerW - 332.0f), 1,
        "connect_service_actions_gap");
    if (sheet_button(3, "Cancel", 92.0f, false, "connect_service_cancel")) {
        s.close();
        return;
    }
    gap(actions.ent(), 4, 8, 1, "connect_service_save_gap");
    // Save doesn't wait for a passing test. A local server that isn't
    // running yet is still worth writing down, and Butterfly refuses the
    // document itself when it can't honour it.
    if (sheet_button(5, s.work == 2 ? "Saving\xe2\x80\xa6" : "Save", 92.0f, true,
                     "connect_service_save"))
        start(2);
}

}  // namespace ecs
