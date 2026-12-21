#pragma once

// Files `/issue` requests (api/issue_runner.h) off the frame, one at a time,
// and says what became of each: the issue's id and a Copy for its link, or the
// refusal with the command handed back to the composer it was typed in.

#include <sys/sysctl.h>

#include <chrono>
#include <cstdlib>
#include <future>
#include <string>

#include "../api/issue_runner.h"
#include "../version.h"
#include "components.h"

namespace ecs {

inline std::string macos_version() {
    char buf[64] = {0};
    size_t len = sizeof buf;
    if (::sysctlbyname("kern.osproductversion", buf, &len, nullptr, 0) == 0 && buf[0] != 0)
        return std::string("macOS ") + buf;
    return {};
}

struct IssueSystem : afterhours::System<AppComponent> {
    void for_each_with(afterhours::Entity&, AppComponent& app, float) override {
        using namespace std::chrono_literals;
        if (app.issuePending && app.issueFuture.valid() &&
            app.issueFuture.wait_for(0s) == std::future_status::ready) {
            auto r = app.issueFuture.get();
            app.issuePending = false;
            if (r.ok) {
                app.lastIssueUrl = r.value.url;
                app.slashNotice = "Filed " + r.value.id + ".";
                app.slashNoticePane = app.issuePane;
                app.raise_copy_toast("Filed " + r.value.id, r.value.url);
            } else {
                app.issueError = r.error;
                app.issueRestoreDraft = "/issue " + app.issueText;
                app.issueRestoreSessionId = app.issueSession;
                app.slashNotice = r.error;
                app.slashNoticePane = app.issuePane;
            }
        }
        if (app.issuePending || app.requestIssueText.empty()) return;
        app.issueText = std::move(app.requestIssueText);
        app.requestIssueText.clear();
        app.issueSession = app.requestIssueSession;
        app.issuePane = app.requestIssuePane;
        api::issues::Context ctx;
        ctx.version = hanabi::kVersion;
        ctx.os = macos_version();
        ctx.surface = "composer";
        if (const char* u = std::getenv("USER")) ctx.reporter = u;
        ctx.sessionId = app.issueSession;
        app.issuePending = true;
        const std::string text = app.issueText;
        app.issueFuture = std::async(std::launch::async, [text, ctx] {
            return api::issues::file(text, ctx, api::issues::Board::App);
        });
    }
};

}  // namespace ecs
