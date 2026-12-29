#pragma once

// What a script can say about a mounted plugin, which is a native web view
// the widget registry can't see: that a placement holds a loaded page whose
// bridge has actually been used, that its storage kept a value, and a script
// to run in the page so the proof can press the sample's own Save button.



struct HandlePluginCommands
    : afterhours::System<afterhours::testing::PendingE2ECommand> {
    static std::string joined(const afterhours::testing::PendingE2ECommand& cmd,
                              std::size_t from) {
        std::string out;
        for (std::size_t i = from; i < cmd.args.size(); ++i) {
            if (cmd.arg(i).rfind("within=", 0) == 0) continue;
            if (!out.empty()) out.push_back(' ');
            out += cmd.arg(i);
        }
        if (out.size() >= 2 && out.front() == '"' && out.back() == '"')
            out = out.substr(1, out.size() - 2);
        return out;
    }

    void for_each_with(afterhours::Entity& e,
                       afterhours::testing::PendingE2ECommand& cmd, float) override {
        if (cmd.is_consumed()) return;
        const bool expect = cmd.is("expect_plugin");
        const bool storage = cmd.is("expect_plugin_storage");
        const bool eval = cmd.is("plugin_eval");
        const bool panel = cmd.is("expect_web_panel");
        const bool mounts = cmd.is("expect_web_mounts");
        const bool widget = cmd.is("expect_chat_widget");
        const bool widget_eval = cmd.is("chat_widget_eval");
        const bool html_preview = cmd.is("expect_html_preview");
        if (!expect && !storage && !eval && !panel && !mounts && !widget && !widget_eval &&
            !html_preview)
            return;
        const ecs::AppComponent* app = app_component();
        // A count carries nothing about a page, and a backend switch is
        // exactly what a script needs it across. Everything that reads or
        // runs a page stays mock-only.
        if (app == nullptr || (!mounts && app->backend_label != "mock")) {
            within::fail_terminal(cmd, "the plugin commands refuse a non-mock backend");
            return;
        }
        if (widget_eval) {
            // Poke a widget's own buttons. Mock-backed only, like the rest
            // of these: a script must never run in a real chat's card.
            if (!cmd.has_args(2) ||
                !hanabi::plugins::native::widget_evaluate(cmd.arg(0), joined(cmd, 1))) {
                within::fail_terminal(cmd, "chat_widget_eval needs a mounted widget and a script");
                return;
            }
            cmd.consume();
            return;
        }
        if (html_preview) {
            // expect_html_preview [gone] [find=1]: the script-off page view
            // really loaded in a real window, or really went away when the
            // file closed. `find=1` also asks WebKit's own finder to have
            // highlighted a match.
            const auto state = hanabi::plugins::native::html_preview_state();
            bool gone = false, wantFind = false;
            for (const std::string& arg : cmd.args) {
                if (arg == "gone") gone = true;
                else if (arg == "find=1") wantFind = true;
            }
            const bool ok = gone ? !state.mounted
                                 : state.mounted && state.loaded && state.visible &&
                                       state.w > 100 && state.h > 80 &&
                                       (!wantFind || state.find_found);
            if (ok) {
                std::printf("[html-preview-proof] mounted=%d loaded=%d visible=%d "
                            "find=%d blocked=%llu frame=%.0f,%.0f,%.0fx%.0f\n",
                            state.mounted ? 1 : 0, state.loaded ? 1 : 0,
                            state.visible ? 1 : 0, state.find_found ? 1 : 0,
                            static_cast<unsigned long long>(state.blocked), state.x,
                            state.y, state.w, state.h);
                std::fflush(stdout);
                cmd.consume();
                return;
            }
            if (within::budget_open(e.id, cmd)) { cmd.retry(); return; }
            within::fail_terminal(
                cmd, std::format("expect_html_preview: mounted={} loaded={} visible={} "
                                 "find={} blocked={} {:.0f}x{:.0f}",
                                 state.mounted, state.loaded, state.visible,
                                 state.find_found, state.blocked, state.w, state.h));
            return;
        }
        if (widget) {
            // expect_chat_widget <id> [blocked=N] [visible=0|1]: a sandboxed
            // widget actually loaded in the transcript, its bridge used, and
            // optionally how many navigations the sandbox refused.
            int wantBlocked = -1, wantVisible = 1;
            for (std::size_t i = 1; i < cmd.args.size(); ++i) {
                const std::string& arg = cmd.arg(i);
                if (arg.rfind("blocked=", 0) == 0) wantBlocked = std::atoi(arg.c_str() + 8);
                else if (arg.rfind("visible=", 0) == 0) wantVisible = std::atoi(arg.c_str() + 8);
            }
            std::string seen;
            for (const auto& m : hanabi::plugins::native::widgets_mounted()) {
                seen += std::format(" [{} loaded={} visible={} bridge={} blocked={} {:.0f}x{:.0f}]",
                                    m.widget_id, m.loaded, m.visible, m.bridge_calls,
                                    m.blocked, m.w, m.h);
                if (m.widget_id != cmd.arg(0)) continue;
                if (m.loaded && m.bridge_calls >= 1 &&
                    (wantVisible == 0 ? !m.visible : (m.visible && m.w > 100 && m.h > 40)) &&
                    (wantBlocked < 0 || static_cast<int>(m.blocked) >= wantBlocked)) {
                    std::printf("[chat-widget-proof] id=%s loaded=%d visible=%d bridge=%llu "
                                "blocked=%llu frame=%.0f,%.0f,%.0fx%.0f\n",
                                m.widget_id.c_str(), m.loaded ? 1 : 0, m.visible ? 1 : 0,
                                static_cast<unsigned long long>(m.bridge_calls),
                                static_cast<unsigned long long>(m.blocked),
                                m.x, m.y, m.w, m.h);
                    std::fflush(stdout);
                    cmd.consume();
                    return;
                }
            }
            if (within::budget_open(e.id, cmd)) { cmd.retry(); return; }
            within::fail_terminal(cmd, std::format("expect_chat_widget {}: mounted{}",
                                                   cmd.arg(0),
                                                   seen.empty() ? " (nothing)" : seen));
            return;
        }
        if (mounts) {
            // expect_web_mounts <count> [hosted=N]: what the mount pass
            // asked the native host for, background tabs included, and how
            // many of them had a drawn pane. This is the headless half of
            // expect_web_panel -- it says the pass ran and what it asked
            // for, never that a page loaded, because no window did.
            int wantHosted = -1;
            bool bad = !cmd.has_args(1);
            for (std::size_t i = 1; i < cmd.args.size(); ++i) {
                const std::string& arg = cmd.arg(i);
                if (arg.rfind("within=", 0) == 0) continue;
                if (arg.rfind("hosted=", 0) != 0 || arg.size() <= 7) {
                    bad = true;
                    continue;
                }
                wantHosted = 0;
                for (const char c : arg.substr(7)) {
                    if (c < '0' || c > '9') bad = true;
                    else wantHosted = wantHosted * 10 + (c - '0');
                }
            }
            if (bad) {
                within::fail_terminal(cmd,
                                      "expect_web_mounts requires <count> [hosted=N]");
                return;
            }
            // Zero also answers for the shortcut, but only when the
            // native host really holds nothing. The shortcut is taken
            // exactly when no install, page or standing view exists, so
            // this is that fact checked rather than assumed -- which is
            // what lets a script say a native chat mounted no web view.
            const bool none = cmd.arg_as<int>(0) == 0 &&
                              app->webMountsRequested <= 0 &&
                              hanabi::plugins::native::mounted().empty();
            if ((none || app->webMountsRequested == cmd.arg_as<int>(0)) &&
                (wantHosted < 0 || app->webMountsHosted == wantHosted)) {
                cmd.consume();
                return;
            }
            if (within::budget_open(e.id, cmd)) {
                cmd.retry();
                return;
            }
            within::fail_terminal(
                cmd, std::format("expect_web_mounts {}: requested={} hosted={} "
                                 "(-1 means the mount pass took its shortcut)",
                                 cmd.arg(0), app->webMountsRequested,
                                 app->webMountsHosted));
            return;
        }
        if (panel) {
            // expect_web_panel <id> [count=N] [visible=N]: the reader's
            // pages for one configured panel. Bare, it asks for a loaded
            // page somebody can see; the count form asks for exactly that
            // many loaded mounts, background tabs included, which is what
            // a windowed proof needs to say two pages are really two views
            // rather than one view moved twice. `visible=` counts the ones
            // in a drawn pane. No page may have called a bridge, because
            // there isn't one in it, and the printed addresses stop at the
            // path, the way mounted() hands them over.
            int wantCount = -1;
            int wantVisible = -1;
            bool bad = !cmd.has_args(1);
            for (std::size_t i = 1; i < cmd.args.size(); ++i) {
                const std::string& arg = cmd.arg(i);
                if (arg.rfind("within=", 0) == 0) continue;
                const auto number = [&](const char* name, int& dst) {
                    const std::string prefix = std::string(name) + "=";
                    if (arg.rfind(prefix, 0) != 0) return false;
                    const std::string value = arg.substr(prefix.size());
                    if (value.empty() || value.size() > 3) { bad = true; return true; }
                    int held = 0;
                    for (const char c : value) {
                        if (c < '0' || c > '9') { bad = true; return true; }
                        held = held * 10 + (c - '0');
                    }
                    dst = held;
                    return true;
                };
                if (!number("count", wantCount) &&
                    !number("visible", wantVisible))
                    bad = true;
            }
            if (bad) {
                within::fail_terminal(
                    cmd, "expect_web_panel requires <id> [count=N] [visible=N]");
                return;
            }
            std::string seen;
            std::vector<hanabi::plugins::native::Mounted> pages;
            for (const auto& m : hanabi::plugins::native::mounted()) {
                seen += std::format(" [{} {} {} loaded={} visible={} bridge={} "
                                    "window={} {:.0f}x{:.0f} {}]",
                                    m.key, m.plugin_id, m.url, m.loaded, m.visible,
                                    m.bridge_calls, m.window_number, m.w, m.h,
                                    m.error);
                if (m.web_panel && m.plugin_id == cmd.arg(0)) pages.push_back(m);
            }
            const auto count = [&](auto&& holds) {
                int held = 0;
                for (const auto& m : pages)
                    if (holds(m)) ++held;
                return held;
            };
            const int loaded = count([](const auto& m) { return m.loaded; });
            const int visible = count([](const auto& m) {
                return m.loaded && m.visible && m.w > 0 && m.h > 0;
            });
            const bool quiet = count([](const auto& m) {
                                   return m.bridge_calls != 0;
                               }) == 0;
            // A Multiplex cell is a real pane for a page, so the floor is
            // a cell's, not the drawer's.
            const bool roomy = count([](const auto& m) {
                                   return m.loaded && m.visible && m.w > 100 &&
                                          m.h > 80;
                               }) > 0;
            const bool ok = quiet &&
                            (wantCount < 0
                                 ? roomy
                                 : loaded == wantCount &&
                                       static_cast<int>(pages.size()) == wantCount) &&
                            (wantVisible < 0 || visible == wantVisible);
            if (ok) {
                for (const auto& m : pages)
                    std::printf("[web-panel-proof] id=%s key=%s window=%ld "
                                "frame=%.0f,%.0f,%.0fx%.0f loaded=%d visible=%d "
                                "bridge=%llu url=%s\n",
                                cmd.arg(0).c_str(), m.key.c_str(), m.window_number,
                                m.x, m.y, m.w, m.h, m.loaded ? 1 : 0,
                                m.visible ? 1 : 0,
                                static_cast<unsigned long long>(m.bridge_calls),
                                m.url.c_str());
                std::fflush(stdout);
                cmd.consume();
                return;
            }
            if (within::budget_open(e.id, cmd)) {
                cmd.retry();
                return;
            }
            within::fail_terminal(
                cmd, std::format("expect_web_panel {}: loaded={} visible={} "
                                 "mounted{}",
                                 cmd.arg(0), loaded, visible,
                                 seen.empty() ? " (nothing)" : seen));
            return;
        }
        if (eval) {
            if (!cmd.has_args(2) ||
                !hanabi::plugins::native::evaluate(cmd.arg(0), joined(cmd, 1))) {
                within::fail_terminal(
                    cmd, "plugin_eval needs a mounted placement and a script");
                return;
            }
            cmd.consume();
            return;
        }
        if (storage) {
            const std::string want = joined(cmd, 2);
            std::string got;
            for (const auto& held : hanabi::plugins::state().installs)
                if (held.manifest.id == cmd.arg(0) && !held.deleted)
                    got = hanabi::plugins::storage_get(held.key(), cmd.arg(1)).value_or("");
            if (cmd.has_args(3) && got == want) {
                std::printf("[plugin-proof] storage %s %s=%s\n", cmd.arg(0).c_str(),
                            cmd.arg(1).c_str(), got.c_str());
                std::fflush(stdout);
                cmd.consume();
                return;
            }
            if (within::budget_open(e.id, cmd)) {
                cmd.retry();
                return;
            }
            within::fail_terminal(cmd, std::format("expect_plugin_storage {} {}: held '{}', "
                                                   "wanted '{}'",
                                                   cmd.arg(0), cmd.arg(1), got, want));
            return;
        }
        // expect_plugin <placement> <plugin-id>: loaded, visible, and the
        // page has spoken to the host at least twice, which is what separates
        // a running plugin from a web view showing an error page.
        std::string seen;
        for (const auto& m : hanabi::plugins::native::mounted()) {
            seen += std::format(" [{} {} loaded={} visible={} bridge={} window={} {}]",
                                m.placement, m.url, m.loaded, m.visible, m.bridge_calls,
                                m.window_number, m.error);
            if (m.placement != cmd.arg(0)) continue;
            bool right = false;
            for (const auto& held : hanabi::plugins::state().installs)
                right = right || (held.key() == m.key && held.manifest.id == cmd.arg(1));
            if (right && m.loaded && m.visible && m.bridge_calls >= 2 && m.w > 100 &&
                m.h > 80) {
                std::printf("[plugin-proof] placement=%s plugin=%s window=%ld "
                            "frame=%.0f,%.0f,%.0fx%.0f bridge=%llu url=%s\n",
                            m.placement.c_str(), cmd.arg(1).c_str(), m.window_number, m.x,
                            m.y, m.w, m.h, static_cast<unsigned long long>(m.bridge_calls),
                            m.url.c_str());
                std::fflush(stdout);
                cmd.consume();
                return;
            }
        }
        if (within::budget_open(e.id, cmd)) {
            cmd.retry();
            return;
        }
        within::fail_terminal(
            cmd, std::format("expect_plugin {} {}: mounted{}", cmd.arg(0), cmd.arg(1),
                             seen.empty() ? " (nothing)" : seen));
    }
};

