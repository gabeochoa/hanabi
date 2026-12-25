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
        if (!expect && !storage && !eval && !panel) return;
        const ecs::AppComponent* app = app_component();
        if (app == nullptr || app->backend_label != "mock") {
            within::fail_terminal(cmd, "the plugin commands refuse a non-mock backend");
            return;
        }
        if (panel) {
            // expect_web_panel <id>: the reader's page is loaded, visible
            // and wide, and it has called no bridge because there isn't one
            // in it. The printed address stops at the path, the way mounted()
            // hands it over.
            std::string seen;
            for (const auto& m : hanabi::plugins::native::mounted()) {
                seen += std::format(" [{} {} loaded={} visible={} bridge={} "
                                    "window={} {}]",
                                    m.key, m.url, m.loaded, m.visible,
                                    m.bridge_calls, m.window_number, m.error);
                if (m.web_panel && m.key == "web:" + cmd.arg(0) && m.loaded &&
                    m.visible && m.bridge_calls == 0 && m.w > 300 && m.h > 200) {
                    std::printf("[web-panel-proof] id=%s window=%ld "
                                "frame=%.0f,%.0f,%.0fx%.0f bridge=%llu url=%s\n",
                                cmd.arg(0).c_str(), m.window_number, m.x, m.y, m.w,
                                m.h, static_cast<unsigned long long>(m.bridge_calls),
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
                cmd, std::format("expect_web_panel {}: mounted{}", cmd.arg(0),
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

