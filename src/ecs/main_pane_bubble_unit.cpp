// Message actions, the message menu and the bubble itself.
//
// Split out of main_pane_rows_unit.cpp for build speed: the methods here
// are unchanged, and a one-line edit now recompiles this unit rather
// than every method the class draws with. docs/perf/BUILD_SPEED.md has
// the measurements.
#include "system_prelude.h"
#include "ui_imports.h"  // hanabi::ui::div, not the library's (check_div_routing.py)
#include "main_pane_system.h"

namespace ecs {

void MainPaneSystem::message_actions(UIContext<InputAction>& ctx, Entity& turn, Entity& hoverTurn,
                     bool isUser, int index, const std::string& key,
                     const std::string& rawText, int64_t sentAt,
                     bool retryable,
                     const std::string& localId,
                     const std::vector<api::Attachment>& attachments,
                     const std::string& pending,
                     bool live, float paneWidth) {
    model::PaneState* state = message_action_state();
    AppComponent* app = app_singleton();
    Pane* pane = painting_pane();
    const int paneIndex = app && pane ? pane_index(*app, *pane) : 0;
    const std::string paneSuffix = paneIndex == 0 ? "" : "_2";
    const bool copied = recently_copied(key);
    const bool retried = recently_retried(key);
    const bool hovering = ctx.mouse_was_in_subtree(hoverTurn.id) ||
                          hanabi::test_hooks::force_hover("msg:" + key);
    const bool focused = state && state->focusedMessageActionKey == key;
    const api::Message* msg = renderMessages_ && index >= 0 &&
        index < static_cast<int>(renderMessages_->size()) ? &(*renderMessages_)[index] : nullptr;
    const bool raw = msg && raw_message(*msg, index);
    const bool starred = turn_starred_at(index);
    // The verbs wait for the reply to settle: copying or quoting half
    // a sentence isn't a thing the row should offer, but its time is.
    const bool verbs = !live && (copied || retried || hovering || focused || raw);
    auto bar = div(ctx, mk(turn, 8),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(hanabi::transcript::kFooterVerb)})
            .with_margin(Margin{.top = pixels(hanabi::transcript::kFooterGap)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(isUser ? JustifyContent::FlexEnd : JustifyContent::FlexStart)
            .with_transparent_bg().with_roundness(0.0f)
            .with_debug_name("msg_actions" + paneSuffix));
    std::vector<Entity*> verbEnts;
    const auto verb = [&](int id, const std::string& dbg, const char* name,
                          bool active, const std::function<void(RectangleType, theme::Color)>& draw) -> Entity& {
        const theme::Color ink = active ? theme::accent() : stamp_ink(true);
        auto b = div(ctx, mk(bar.ent(), id),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(28), pixels(28)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::over_opacity(theme::roles().tab_ink, theme::canvas(), 0.09))
                .with_corner_radius(6.0f)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_on_draw_fg([draw, ink](RectangleType r){ draw(r, ink); })
                .with_debug_name(dbg));
        hanabi::a11y::set_name(b.ent(), name);
        b.ent().addComponentIfMissing<afterhours::ui::HasClickListener>([](Entity&){});
        verbEnts.push_back(&b.ent());
        return b.ent();
    };
    const auto spacer = [&](int id){
        div(ctx, mk(bar.ent(), id), ComponentConfig{}.with_size(ComponentSize{pixels(28),pixels(28)})
            .with_transparent_bg().with_debug_name("msg_verb_slot"));
    };
    const auto time_row = [&]{
        std::string stamp = pending;
        if (stamp.empty() && show_times()) stamp = fmtutil::footer_time(sentAt);
        if (stamp.empty()) return;
        // The date divider already names the day, so a narrow footer
        // keeps the clock whole instead of clipping "11:36 A" at the
        // pane edge. Verbs on hover take their room first.
        const float avail = paneWidth - ((verbs || starred) ? 116.0f : 0.0f) - 14.0f;
        if (avail < 36.0f) return;
        if (pending.empty() &&
            numeric_text::width(stamp, theme::type::CAPTION_PT, true) > avail)
            stamp = fmtutil::clock_time_12(sentAt);
        const float stampW = std::min(
            avail + 8.0f,
            numeric_text::width(stamp, theme::type::CAPTION_PT, true) + 8.0f);
        auto stampRow = div(
            ctx, mk(bar.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(stampW), pixels(28)})
                .with_margin(isUser ? Margin{.left = pixels(6)}
                                    : Margin{.right = pixels(6)})
                .with_padding(Padding{.left = pixels(4)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("msg_time"));
        numeric_row(ctx, stampRow.ent(), stamp, 28.0f, stamp_ink(),
                    theme::type::CAPTION_PT, true, avail);
    };
    const auto verbs_row = [&]{
        if (!verbs && !starred) return;
        if (verbs) {
            Entity& copy = verb(10,"msg_copy_btn"+paneSuffix, copied?"Copied":"Copy message", copied,
                [](RectangleType r, theme::Color c){ draw_copy_action(r,c); });
            if (copy.get<afterhours::ui::HasClickListener>().down) {
                hanabi::clipboard::set_text(rawText);
                hanabi::test_hooks::record_clipboard_text(rawText);
                record_copied(key);
            }
        } else spacer(10);
        Entity& star = verb(12,"msg_star_btn"+paneSuffix, starred?"Unstar this turn":"Star this turn", starred,
            [](RectangleType r, theme::Color c){
                hanabi::icons::draw_at("star", r.x+r.width*.5f, r.y+r.height*.5f, 10.0f, c); });
        if (star.get<afterhours::ui::HasClickListener>().down && renderMessages_) {
            const std::string_view tk = hanabi::transcript_copy::turn_key_at(*renderMessages_, index);
            if (!tk.empty()) {
                Settings::get().set_turn_starred(renderSessionId_, turn_star_key(tk), !starred);
                if (starred) Settings::get().set_turn_starred(renderSessionId_, std::string(tk), false);
                model::transcript_ledgers().mark_all_dirty();
            }
        }
        if (!verbs) return;
        std::vector<std::string> handles;
        for (const auto& a: attachments) handles.push_back(a.name.empty()?a.media_type:a.name);
        if (hanabi::reply_quote::is_offered(rawText,!handles.empty()) && app && pane && pane->openSession) {
            Entity& q = verb(15,"msg_quote_btn"+paneSuffix,"Quote in composer",false,
                [](RectangleType r, theme::Color c){ draw_quote_action(r,c); });
            if (q.get<afterhours::ui::HasClickListener>().down) {
                if (const auto seed=hanabi::reply_quote::seed(rawText,handles)) {
                    const std::string& draftKey=pane->openSession->summary.id;
                    auto& cs=model::pane_states().touch(model::pane_key(paneIndex,draftKey));
                    cs.replyDraft=*seed+cs.replyDraft;
                    api::disk_cache::save_draft(model::persisted_reply_key(paneIndex,draftKey),cs.replyDraft);
                    cs.persistedReplyDraft=cs.replyDraft;
                    app->focusedPane=paneIndex; app->request_composer_focus();
                }
            }
        }
        if (!isUser && msg) {
            Entity& r = verb(17,"msg_raw_btn"+paneSuffix, raw?"Show rendered message":"Show markdown source", raw,
                [](RectangleType rc, theme::Color c){
                    float cx=rc.x+rc.width*.5f, cy=rc.y+rc.height*.5f;
                    afterhours::draw_line_ex({cx+2,cy-5},{cx-2,cy+5},1.2f,c);
                    afterhours::draw_line_ex({cx-4,cy-3},{cx,cy},1.2f,c);
                    afterhours::draw_line_ex({cx-4,cy+3},{cx,cy},1.2f,c);
                    afterhours::draw_line_ex({cx+4,cy-3},{cx,cy},1.2f,c);
                    afterhours::draw_line_ex({cx+4,cy+3},{cx,cy},1.2f,c);
                });
            if (r.get<afterhours::ui::HasClickListener>().down && app) {
                const std::string rk=raw_key(*msg,index);
                if (raw) app->rawMsgs.erase(rk); else app->rawMsgs.insert(rk);
                invalidate_item_geometry(index);
            }
        }
        if (retryable) {
            Entity& r = verb(20,"msg_retry_btn"+paneSuffix, retried?"Queued":"Retry", retried,
                [](RectangleType rc, theme::Color c){ draw_retry_action(rc,c); });
            if (r.get<afterhours::ui::HasClickListener>().down && app && pane && pane->openSession) {
                app->requestRetrySessionId=pane->openSession->summary.id;
                api::OutgoingMessage retry;
                retry.local_id=localId.empty()?api::attachments::make_local_id():localId;
                retry.text=rawText; retry.attachments=attachments;
                retry.target=api::OutgoingTarget{paneIndex,pane->openSession->summary.id,pane->openSession->summary.id};
                if (!retry.attachments.empty()) retry.auto_retry=false;
                app->requestRetryMessage=std::move(retry); record_retried(key);
            }
        }
    };
    if (isUser) { verbs_row(); time_row(); } else { time_row(); verbs_row(); }
    if (state) {
        bool any=false; for(auto*e:verbEnts) any=any||ctx.has_focus(e->id);
        if (any) state->focusedMessageActionKey=key;
    }
}


namespace {

// One transcript download at a time, off the frame, the way the artifact
// viewer runs its exits. The destination is remembered for the toast and
// never logged.
struct MediaExitJob {
    std::future<api::Result<std::uint64_t>> future;
    std::string dest;
    std::string verb;
};
std::optional<MediaExitJob>& media_exit_job() {
    static std::optional<MediaExitJob> job;
    return job;
}

std::string media_downloads_dir() {
    // HANABI_DOWNLOADS_TEST: a script must not write into the reader's own
    // Downloads to prove a download works (the viewer's rule too).
    if (const char* test = std::getenv("HANABI_DOWNLOADS_TEST"); test && *test)
        return test;
    const char* home = std::getenv("HOME");
    return std::string(home != nullptr ? home : ".") + "/Downloads";
}

api::Result<std::uint64_t> copy_media_file(const std::string& from,
                                           const std::string& to) {
    std::ifstream in(from, std::ios::binary);
    std::ofstream out(to, std::ios::binary | std::ios::trunc);
    if (!in || !out)
        return api::Result<std::uint64_t>::failure("That folder couldn't be written to.");
    char buf[32768];
    std::uint64_t written = 0;
    while (in) {
        in.read(buf, sizeof buf);
        const std::streamsize n = in.gcount();
        if (n <= 0) break;
        out.write(buf, n);
        written += static_cast<std::uint64_t>(n);
        if (!out) {
            out.close();
            std::error_code ec;
            std::filesystem::remove(to, ec);
            return api::Result<std::uint64_t>::failure(
                "The write stopped before it finished.");
        }
    }
    return api::Result<std::uint64_t>::success(written);
}

void service_media_exit(AppComponent& app) {
    auto& job = media_exit_job();
    if (!job || !job->future.valid() ||
        job->future.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return;
    const auto result = job->future.get();
    const std::string name = std::filesystem::path(job->dest).filename().string();
    app.raise_toast(result.ok ? job->verb + " " + name
                              : (result.error.empty() ? "That didn't finish."
                                                      : result.error),
                    std::string(), AppComponent::ToastUndo::None);
    job.reset();
}

// Where the bytes come from, in order of how whole they are: an artifact
// streams from the backend even when a preview is sitting here (the
// preview may be a prefix), bytes already complete on this Mac are a
// copy, a first-party attachment goes through the backend's credential,
// and only a public address is fetched without one.
bool start_media_exit(AppComponent& app, const hanabi::media_exit::Target& target,
                      const std::string& dest, const std::string& verb) {
    auto& job = media_exit_job();
    if (job) {
        app.raise_toast("A download is already running.", std::string(),
                        AppComponent::ToastUndo::None);
        return false;
    }
    const std::shared_ptr<api::Client> client = app.client;
    MediaExitJob next;
    next.dest = dest;
    next.verb = verb;
    next.future = std::async(std::launch::async, [client, target, dest] {
        if (client && !target.artifact.empty() && !target.session.empty() &&
            client->client_for(target.session)->supports_artifacts())
            return client->download_artifact(target.session, target.artifact, dest);
        if (!target.bytes_path.empty()) return copy_media_file(target.bytes_path, dest);
        if (client && !target.web_path.empty())
            return client->download_attachment(target.web_path, dest);
        char err[256] = {};
        const long long written =
            native_download_url(target.url.c_str(), dest.c_str(), err, sizeof err);
        return written >= 0
                   ? api::Result<std::uint64_t>::success(
                         static_cast<std::uint64_t>(written))
                   : api::Result<std::uint64_t>::failure(err);
    });
    job = std::move(next);
    return true;
}

void download_media(AppComponent& app, const hanabi::media_exit::Target& target,
                    bool ask) {
    const std::string name = hanabi::media_exit::file_name(target);
    std::string dest;
    if (!ask) {
        const std::string dir = media_downloads_dir();
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        dest = hanabi::artifact_exits::unique_in(dir, name);
    } else if (const char* test = std::getenv("HANABI_SAVE_FILE_TEST");
               test && *test) {
        // The viewer's seam: a script that clicked Save for real would stop
        // against a panel nothing can dismiss.
        dest = test;
    } else if (!hanabi::links::headless()) {
        char chosen[4096] = {};
        if (!native_save_file(name.c_str(), chosen, sizeof chosen)) return;
        dest = chosen;
    }
    if (!dest.empty())
        (void)start_media_exit(app, target, dest, ask ? "Saved" : "Downloaded");
}

bool copy_media_to_pasteboard(const hanabi::media_exit::Target& target, bool image) {
    const std::string staged = hanabi::media_exit::staged_path(target);
    return image ? native_copy_image(staged.c_str())
                 : native_copy_file(staged.c_str());
}

}  // namespace

void MainPaneSystem::offer_media_exits(UIContext<InputAction>& ctx, Entity& ent,
                                       const hanabi::media_exit::Target& target, bool drag) {
    if (!target.present()) return;
    AppComponent* app = app_singleton();
    if (app != nullptr && app->messageMenuOpen && ctx.is_right_click(ent.id))
        app->menuMedia = target;
    // The drag out. afterhours has already decided this press moved far
    // enough to stop being a click, and it withholds the release click on
    // the same test, so a picture dragged to Finder never also opens in
    // the viewer. One session per press: once AppKit owns the gesture the
    // frame loop shouldn't keep asking.
    static bool started = false;
    if (!ctx.mouse.left_down) {
        started = false;
        return;
    }
    if (!drag || started || target.bytes_path.empty() || !ctx.mouse.press_moved ||
        !ctx.is_active(ent.id) || !ent.has<afterhours::ui::UIComponent>())
        return;
    started = true;
    const RectangleType r = painted_rect(ent);
    const std::string staged = hanabi::media_exit::staged_path(target);
    (void)native_begin_file_drag(staged.c_str(), target.image, r.x, r.y, r.width,
                                 r.height);
}

void MainPaneSystem::render_message_menu(UIContext<InputAction>& ctx, Entity& uiRoot, AppComponent& app) {
    service_media_exit(app);
    if (!app.messageMenuOpen) return;
    const std::string scope =
        "message:" + app.messageMenuSessionId + "/" + app.messageMenuMessageId;
    if (app.messageMenuNativeScope != scope) {
        if (app.nativeMessageMenu.open())
            hanabi::native_menu::cancel(app.nativeMessageMenu.generation);
        app.nativeMessageMenu.clear();
        app.messageMenuNativeTried = false;
        app.messageMenuNativeScope = scope;
    }
    const api::Session* session = app.session_with_messages(app.messageMenuSessionId);
    const int at = session == nullptr
                       ? -1
                       : hanabi::transcript_copy::index_of(session->messages,
                                                           app.messageMenuMessageId);
    if (at < 0) {
        app.close_message_menu();
        return;
    }
    const api::Message& target = session->messages[static_cast<std::size_t>(at)];

    std::vector<hanabi::surface::MenuItem> items;
    const auto add_rows = [&](const std::vector<hanabi::media_exit::Row>& rows,
                              const char* divider) {
        if (rows.empty()) return;
        for (const auto& row : rows) {
            hanabi::surface::MenuItem item{row.label, row.debug_name, false, false};
            item.action_id = row.action;
            items.push_back(std::move(item));
        }
        items.push_back(hanabi::surface::MenuItem::divider(divider));
    };
    // What the press was on comes first: the picture or file itself, or
    // the link's own rows, before the message around it.
    add_rows(hanabi::media_exit::rows(app.menuMedia), "message_menu_divider_media");
    if (!app.menuMedia.present())
        add_rows(hanabi::media_exit::link_rows(app.messageMenuLinkId,
                                               app.messageMenuLinkUrl),
                 "message_menu_divider_link");
    if (hanabi::transcript_copy::offers_copy_message(target)) {
        hanabi::surface::MenuItem copyMessage{"Copy Message", "message_menu_copy", false, false};
        copyMessage.action_id = "copy_message";
        items.push_back(std::move(copyMessage));
    }
    hanabi::surface::MenuItem copyTurn{"Copy Turn", "message_menu_copy_turn", false, false};
    copyTurn.action_id = "copy_turn";
    items.push_back(std::move(copyTurn));
    hanabi::surface::MenuItem shareTurn{"Share Turn\xe2\x80\xa6", "message_menu_share_turn", false, false};
    shareTurn.action_id = "share_turn";
    items.push_back(std::move(shareTurn));
    if (!app.menuTableRows.empty()) {
        items.push_back(hanabi::surface::MenuItem::divider("message_menu_divider_table"));
        hanabi::surface::MenuItem copyMd{"Copy Table as Markdown", "message_menu_copy_table_md", false, false};
        copyMd.action_id = "copy_table_md";
        items.push_back(std::move(copyMd));
        hanabi::surface::MenuItem copyTsv{"Copy Table as TSV", "message_menu_copy_table_tsv", false, false};
        copyTsv.action_id = "copy_table_tsv";
        items.push_back(std::move(copyTsv));
    }
    const auto turnSpan = hanabi::transcript_copy::turn_around(session->messages,
                                                               app.messageMenuMessageId);
    const std::string turnId =
        turnSpan.empty() ? app.messageMenuMessageId
                         : session->messages[static_cast<std::size_t>(turnSpan.first)].id;
    const bool turnStarred = (Settings::get().is_turn_starred(app.messageMenuSessionId, turn_star_key(turnId)) || Settings::get().is_turn_starred(app.messageMenuSessionId, turnId));
    items.push_back(hanabi::surface::MenuItem::divider("message_menu_divider_star"));
    hanabi::surface::MenuItem starTurn{turnStarred ? "Unstar Turn" : "Star Turn",
                                       "message_menu_star_turn", false, false};
    starTurn.action_id = turnStarred ? "unstar_turn" : "star_turn";
    items.push_back(std::move(starTurn));

    hanabi::surface::MenuMetrics metrics;
    metrics.width = hanabi::surface::kContextMenuW;
    hanabi::surface::MenuResult result;
    std::string pickedAction;
    if (!app.messageMenuNativeTried) {
        app.messageMenuNativeTried = true;
        hanabi::surface::native_menu_open(app.nativeMessageMenu, scope, "message_menu", items,
                                          app.messageMenuX, app.messageMenuY,
                                          static_cast<long long>(ctx.focus_id));
    }
    if (app.nativeMessageMenu.open()) {
        (void)take_menu_keys(app);
        result = hanabi::surface::native_menu_frame(ctx, uiRoot, 8892, "message_menu",
                                                    app.nativeMessageMenu, scope);
        if (result.activated != hanabi::surface::kNoMenuRow)
            pickedAction = app.nativeMessageMenu.action_of(result.activated);
    } else {
        result = hanabi::surface::context_menu(
            ctx, uiRoot, 8892, metrics, app.messageMenuX, app.messageMenuY, "",
            "message_menu", items, app.menuCursor, take_menu_keys(app),
            hanabi::surface::kContextMenuLayer, std::string_view());
        if (result.activated != hanabi::surface::kNoMenuRow)
            pickedAction = items[result.activated].action_id;
    }
    if (!pickedAction.empty()) {
        std::string payload;
        const hanabi::media_exit::Target media = app.menuMedia;
        if (pickedAction == "open_link") {
            if (!app.messageMenuLinkUrl.empty()) hanabi::links::open(app.messageMenuLinkUrl);
        } else if (pickedAction == "copy_link") {
            payload = app.messageMenuLinkUrl;
        } else if (pickedAction == "download_link" || pickedAction == "save_link") {
            hanabi::media_exit::Target linked;
            linked.url = app.messageMenuLinkUrl;
            linked.name = hanabi::media_exit::url_file_name(linked.url);
            download_media(app, linked, pickedAction == "save_link");
        } else if (pickedAction == "media_open") {
            using Open = hanabi::media_exit::Open;
            if (media.open == Open::Viewer && !media.bytes_path.empty()) {
                app.viewerImagePath = media.bytes_path;
                app.viewerImageName = media.name;
                app.viewerPreviewKind = "document";
                app.viewerPreviewBytes = 0;
                app.viewerArtifact = api::ArtifactRef{};
                app.viewerSessionId.clear();
                app.viewerWebUrl.clear();
                app.viewerTruncated = false;
                app.viewerFindOpen = false;
            } else if (media.open == Open::Artifact) {
                app.artifactWanted.insert(hanabi::artifact_policy::key_of(media.artifact));
                companion_open::open(
                    app, media.session,
                    companion_container::artifact_payload(media.artifact, media.name),
                    companion_container::Posture::Overlay,
                    companion_container::kDockedWidth);
            } else if (media.open == Open::Path) {
                (void)hand_media_path(media.reveal_path, false);
            } else if (media.open == Open::Url) {
                hanabi::links::open(media.url);
            }
        } else if (pickedAction == "media_copy_image" ||
                   pickedAction == "media_copy_file") {
            const bool copied =
                copy_media_to_pasteboard(media, pickedAction == "media_copy_image");
            app.raise_toast(copied ? "Copied " + hanabi::media_exit::file_name(media)
                                   : "That file couldn't be copied.",
                            std::string(), AppComponent::ToastUndo::None);
        } else if (pickedAction == "media_download" || pickedAction == "media_save") {
            download_media(app, media, pickedAction == "media_save");
        } else if (pickedAction == "media_copy_path") {
            payload = media.reveal_path;
        } else if (pickedAction == "media_copy_url") {
            payload = media.url;
        } else if (pickedAction == "media_reveal") {
            (void)hand_media_path(media.reveal_path, true);
        } else if (pickedAction == "copy_message")
            payload = hanabi::transcript_copy::copy_message_payload(session->messages,
                                                                    app.messageMenuMessageId);
        else if (pickedAction == "copy_turn")
            payload = hanabi::transcript_copy::copy_turn_payload(session->messages,
                                                                 app.messageMenuMessageId);
        else if (pickedAction == "copy_table_md")
            payload = hanabi::md_table_ops::to_markdown(app.menuTableRows);
        else if (pickedAction == "copy_table_tsv")
            payload = hanabi::md_table_ops::to_tsv(app.menuTableRows);
        else if (pickedAction == "share_turn") {
            const auto shared = hanabi::share::turn(
                hanabi::transcript_copy::copy_turn_payload(session->messages,
                                                           app.messageMenuMessageId),
                model::web_url_for(app.webBaseUrl, app.messageMenuSessionId),
                model::deep_link_for(app.messageMenuSessionId));
            payload = shared.text;
            app.raise_toast(shared.notice, std::string(), AppComponent::ToastUndo::None);
        } else if (pickedAction == "star_turn" || pickedAction == "unstar_turn") {
            Settings::get().set_turn_starred(app.messageMenuSessionId, turn_star_key(turnId),
                                             pickedAction == "star_turn");
            model::transcript_ledgers().mark_all_dirty();
        }
        if (!payload.empty()) {
            hanabi::clipboard::set_text(payload);
            hanabi::test_hooks::record_clipboard_text(payload);
        }
        app.close_message_menu();
        return;
    }
    if (result.dismissed || result.cancelled) app.close_message_menu();
}

void MainPaneSystem::render_bubble(UIContext<InputAction>& ctx, Entity& parent, int index,
                   const api::Message& m, float paneWidth,
                   bool isLive,
                   AppComponent::StreamPhase streamPhase,
                   float winTop, float winBot,
                   float itemTopY, bool showAuthor) {
    if (m.role == api::Role::System) {
        render_meta_line(ctx, parent, index, m, paneWidth);
        return;
    }
    if (m.role == api::Role::Tool) {
        render_tool_block(ctx, parent, index, m, paneWidth);
        return;
    }
    if (!isLive && draws_no_bubble(m)) return;

    const bool isUser = (m.role == api::Role::User);

    // ---- USER: compact right-aligned muted-grey bubble ----------------
    if (isUser) {
        const UserBox box = user_box(m, paneWidth, isLive, index,
                                     streamPhase);
        const float bubbleW = box.bubbleW;
        const auto& mr = measured(m, box.textW, isLive, index,
                                  streamPhase, /*rich=*/false);
        float bodyH = mr.height;
        // Local-first sync suffix (messaging-style), appended to the body on
        // its own trailing line — a nested 2nd child of the user bubble does
        // NOT render in this afterhours build (verified), and the body-text
        // path is the reliable one. LocalOnly ✓ / Persisting ⋯ / Synced ✓✓ /
        // Failed ⚠. Server-loaded messages (sync==None) get no suffix.
        // Local-first sync suffix (font-safe, inline): a nested 2nd child
        // of the user bubble does NOT render in this afterhours build
        // (verified) and '\n' in a label renders as a space, so we append a
        // short faint status word to the body. This is the local-vs-synced
        // signal the owner asked for (messaging-style, adapted to what renders):
        //   LocalOnly  "· saved locally"  — on this device only
        //   Persisting "· sending…"       — in flight to the server
        //   Synced     "· sent"           — confirmed on the server
        //   Failed     "· not sent"       — held locally, will retry
        std::string userBody = mr.body;
        // The sync state is shown as a real ✓/✓✓ glyph in the bubble's
        // corner (a nested on_draw_fg child, now that gap #28 is fixed) —
        // NOT appended to the body text. See the sync_check child below.
        auto uturn = div(ctx, mk(parent, 200 + index * 10),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_margin(Margin{.top = pixels(kTurnGapTop),
                                    .right = pixels(0),
                                    .bottom = pixels(kTurnGapBot),
                                    .left = pixels(0)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(hanabi::mprobe::on()
                                     ? ("user_turn#" +
                                        std::to_string(index))
                                     : std::string("user_turn")));
        // A turn is only hit-tested (and so only reports hover) once it
        // carries a listener — see ResolveHitTarget::is_candidate. The
        // listener does nothing; it exists to make the turn hoverable.
        uturn.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        uturn.ent().get<afterhours::HasColor>().skip_hover_override = true;
        offer_message_menu(ctx, uturn.ent(), m);
        if (!m.author_name.empty() || !m.author_id.empty())
            div(ctx, mk(uturn.ent(), 6), haloed(ComponentConfig{}
                .with_label(m.author_name.empty() ? m.author_id : m.author_name)
                .with_size(ComponentSize{percent(1.0f), pixels(kAuthorH)})
                .with_margin(Margin{.bottom = pixels(kAuthorGap)})
                .with_transparent_bg().with_custom_text_color(stamp_ink())
                .with_font_size(caption_px()).with_alignment(TextAlignment::Right)
                .with_roundness(0.0f).with_debug_name("user_author")));
        auto row = div(ctx, mk(uturn.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), children()})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_justify_content(JustifyContent::FlexEnd)
                // Top, not centre: on a tall message the avatar belongs
                // beside the FIRST line, not floating halfway down.
                .with_align_items(AlignItems::FlexStart)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("user_row"));
        // Circular avatar to the LEFT of the bubble. A circle is drawn,
        // not approximated with a fully-rounded box: afterhours' roundness
        // is a fraction of the shorter side, and a 22px square at 0.5 still
        // renders as a squircle at this size.
        div(ctx, mk(row.ent(), 0),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(avatar_d()), pixels(avatar_d())})
                .with_margin(Margin{.top = pixels(kAvatarTop),
                                    .right = pixels(avatar_gap())})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([name = hanabi::reader::choose(
                                     m.author_name,
                                     app_singleton() ? app_singleton()->settings.display_name
                                                     : std::string_view{},
                                     hanabi::reader::local_name()),
                                 factor = static_cast<float>(text_zoom())](RectangleType rc) {
                    draw_user_avatar(rc, name, factor);
                })
                .with_debug_name("user_avatar"));
        const bool queued = m.sync == api::SyncState::LocalOnly ||
                            m.sync == api::SyncState::Failed;
        const bool other = !m.author_name.empty() || !m.author_id.empty();
        auto bubCfg = hanabi::ui::built_config(ComponentConfig{}
                .with_size(ComponentSize{pixels(bubbleW), children()})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_custom_background(queued ? theme::queued_bubble_fill()
                                               : theme::bubble_user_bg())
                .with_padding(Padding{.top = pixels(kBubblePadTop - kBodyPad),
                                      .right = pixels(kBubbleCfgPadX),
                                      .bottom = pixels(kBubblePadBot - kBodyPad),
                                      .left = pixels(kBubbleCfgPadX)})
                .with_corner_radius(kBubbleCorner)
                .with_debug_name("user_bubble"));
        if (other && !queued) bubCfg.with_border(theme::hairline_on(theme::bubble_user_bg()), pixels(1.0f));
        if (queued) bubCfg.with_on_draw_fg([](RectangleType r){
            // A dashed rounded edge, sampled here because a border
            // style can't say dash [3,3] on a radius.
            const theme::Color ink = stamp_ink(true);
            const float rad = 10.0f;
            std::vector<afterhours::vec2> pts;
            auto arc=[&](float cx,float cy,float a0,float a1){
                for(int i=0;i<=12;++i){float a=a0+(a1-a0)*i/12.0f;
                    pts.push_back({cx+std::cos(a)*rad,cy+std::sin(a)*rad});}};
            const float pi=3.14159265f;
            pts.push_back({r.x+rad,r.y}); pts.push_back({r.x+r.width-rad,r.y});
            arc(r.x+r.width-rad,r.y+rad,-pi/2,0);
            pts.push_back({r.x+r.width,r.y+r.height-rad});
            arc(r.x+r.width-rad,r.y+r.height-rad,0,pi/2);
            pts.push_back({r.x+rad,r.y+r.height});
            arc(r.x+rad,r.y+r.height-rad,pi/2,pi);
            pts.push_back({r.x,r.y+rad});
            arc(r.x+rad,r.y+rad,pi,pi*1.5f);
            float carry=0;
            for(std::size_t i=1;i<pts.size();++i){
                float dx=pts[i].x-pts[i-1].x, dy=pts[i].y-pts[i-1].y;
                float len=std::sqrt(dx*dx+dy*dy); if(len<=0) continue;
                float at=0;
                while(at<len){
                    float phase=std::fmod(carry+at,6.0f);
                    float take=std::min(len-at, phase<3?3-phase:6-phase);
                    // A queued turn can stand thousands of lines
                    // tall, and its dashed edge runs the whole way:
                    // only the dashes the window can show get drawn.
                    const float dy0=pts[i-1].y+dy*at/len, dy1=pts[i-1].y+dy*(at+take)/len;
                    if(phase<3 && std::max(dy0,dy1)>=-8.0f && std::min(dy0,dy1)<=hanabi::find_highlight::window_h()+8.0f) afterhours::draw_line_ex(
                        {pts[i-1].x+dx*at/len,pts[i-1].y+dy*at/len},
                        {pts[i-1].x+dx*(at+take)/len,pts[i-1].y+dy*(at+take)/len},1.0f,ink);
                    at+=take;
                }
                carry+=len;
            }
        });
        auto bub = div(ctx, mk(row.ent(), 1), bubCfg);
        const std::string uq = paint_query_for(index);
        // Thread references in what the reader wrote (an @ mention) are
        // drawn by their current titles and read as links that open their
        // thread; the drawn names are in the measurement key, so a rename
        // re-measures.
        std::vector<hanabi::links::Link> ulinks = links_in(userBody);
        add_title_links(userBody, titled_refs_of(m), ulinks);
        // What the reader wrote gets the same inline treatment as a
        // reply: bold is bold, code is mono, emphasis leans, and the
        // quote marker stays literal because the reference keeps it.
        InlineParse uip;
        {
            const hanabi::mention::Titled urefs = titled_refs_of(m);
            uip = parse_flat_body(strip_inline_md(
                urefs.labels.empty() && urefs.text.empty()
                    ? display_source(m)
                    : urefs.text));
            if (uip.visible != userBody) {
                uip = InlineParse{};
                uip.visible = userBody;
                uip.spans.push_back(
                    afterhours::ui::TextSpan{userBody, theme::text_primary()});
                uip.styles.push_back({});
            } else {
                add_inline_links(uip, ulinks);
            }
            colour_links(uip, ulinks);
        }
        const auto uruns = resolved_runs(uip);
        // Line spacing over 100%, a tall message, or code and emphasis
        // in it: the line host (see the assistant path).
        const bool spacedUser =
            line_host_block(count_styled_lines(uip, box.textW)) ||
            uip.needs_line_host();
        const std::string uface = side_face(true);
        auto ucfg = spacedUser
                ? spaced_host_cfg(bodyH, "user_text")
                : hanabi::ui::built_config(ComponentConfig{}
                .with_label(userBody)
                .with_size(ComponentSize{percent(1.0f), pixels(bodyH)})
                .with_line_height(pixels(line_pitch()))
                .with_text_inset(prose_inset_x(), 0.0f)
                .with_transparent_bg()
                .with_custom_text_color(theme::color::to_color(theme::roles().user_ink))
                .with_font_size(theme::type::BODY)
                .with_text_overflow(TextOverflow::Wrap)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("user_text"));
        if (!spacedUser && !uface.empty())
            ucfg.with_font(uface, theme::type::BODY);
        const auto uep = mk(bub.ent(), spacedUser ? 4 : 2);
        Entity& userEnt = uep.first.get();
        hanabi::control::mark_text_surface(userEnt);
        auto& uld = userEnt.addComponentIfMissing<ecs::LineDrawState>();
        uld.text = userBody;
        uld.query = uq;
        if (const auto* hits = paint_offsets_for(index, 0))
            uld.findOffsets = *hits;
        else
            uld.findOffsets.clear();
        uld.id = userEnt.id;
        uld.lead = spacedUser ? spaced_leading(kBodyPad)
                              : hanabi::find_highlight::Leading{};
        ecs::LineDrawState* uldp = &uld;
        ucfg.with_on_draw_bg([uldp](RectangleType r) {
            hanabi::text_select::draw(uldp->id, r, uldp->text,
                                      uldp->font_px, uldp->lead,
                                      uldp->runs, uldp->line_h);
            if (!uldp->query.empty())
                hanabi::find_highlight::draw(
                    r, uldp->text, uldp->query, uldp->font_px,
                    &uldp->findOffsets, uldp->lead, uldp->runs,
                    uldp->line_h);
        });
        uld.spans.assign(uip.spans.begin(), uip.spans.end());
        uld.runs.assign(uruns.begin(), uruns.end());
        uld.face = uface;
        uld.line_h = line_pitch();
        uld.font_px = theme::type::BODY;
        if (!spacedUser) ucfg.with_styled_label(uip.styled());
        if (!ulinks.empty()) {
            uld.links = ulinks;
            ucfg.with_on_draw_fg([uldp](RectangleType r) {
                hanabi::links::draw_underlines(
                    r, uldp->text, uldp->links, uldp->font_px,
                    uldp->lead, uldp->spans, uldp->face, uldp->line_h,
                    uldp->runs);
            });
        } else if (!uld.links.empty()) {
            uld.links.clear();
        }
        auto uEl = div(ctx, uep, ucfg);
        if (spacedUser)
            render_spaced_lines(ctx, uEl.ent(), userBody,
                                uip.spans.empty() ? nullptr : &uip,
                                box.textW, theme::text_primary(), uface,
                                kBodyPad, uruns);
        selectable_text(ctx, uEl.ent(), userBody, theme::type::BODY,
                        uld.lead, uruns, line_pitch());
        link_hotspot(ctx, uEl.ent(), userBody, ulinks, theme::type::BODY,
                     uld.lead, &uld);
        render_attachment_chips(ctx, bub.ent(), m.attachments, box.textW, true);
        if (!isLive) {
            const std::string pending = m.sync == api::SyncState::Persisting ? "Sending\xe2\x80\xa6"
                : m.sync == api::SyncState::Failed ? "Not sent"
                : m.sync == api::SyncState::LocalOnly ? "Queued" : "";
            auto below = div(ctx, mk(uturn.ent(), 7), ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f), children()})
                .with_flex_direction(FlexDirection::Column).with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::FlexEnd)
                .with_transparent_bg().with_roundness(0.0f).with_debug_name("user_below"));
            message_actions(ctx, below.ent(), uturn.ent(), true, index,
                            m.id.empty() ? ("msg" + std::to_string(index)) : m.id,
                            m.text, m.created_at,
                            m.sync != api::SyncState::Persisting &&
                                std::all_of(m.attachments.begin(), m.attachments.end(),
                                    [](const api::Attachment& a){ return !a.path.empty(); }),
                            m.local_id, m.attachments, pending, false,
                            paneWidth);
            if (AppComponent* app = app_singleton())
                render_link_strip(ctx, below.ent(), *app, m,
                                  m.id.empty() ? ("msg" + std::to_string(index)) : m.id,
                                  bubbleW);
        }
        return;
    }

    // ---- ASSISTANT: left-aligned bubble -------------------------------
    float textW = asst_text_w(paneWidth);
    const auto& mr = measured(m, textW, isLive, index, streamPhase,
                              /*rich=*/true);
    const int lineCount = mr.line_count;
    AppComponent* app = app_singleton();
    const std::string mkey =
        m.id.empty() ? ("msg" + std::to_string(index)) : m.id;
    const bool expanded = app && app->expandedMsgs.count(mkey) != 0;
    // The SAME predicate the measure pass used (bubble_height ->
    // is_folded), not a second copy of the rule: the two expressions had
    // already drifted apart — is_folded unfolds a message find has a match
    // in, and this copy did not, so a search made the drawn turn shorter
    // than the height every spacer below it was placed from.
    const bool folded = is_folded(m, index, lineCount, isLive);
    // The measured body itself, unless the fold cuts it. Copying every
    // visible reply to draw it was a heap string per message per frame.
    std::string foldedShown;
    if (folded) foldedShown = first_n_lines(mr.body, textW, kFoldLines);
    const std::string& shown = folded ? foldedShown : mr.body;
    const float laneTextW = textW;
    // Words held back whole -- a table header without its separator --
    // leave the bubble with nothing to draw, so the thinking row stands
    // in for them too.
    const bool liveThinking =
        isLive && (streamPhase == AppComponent::StreamPhase::Thinking ||
                   shown.empty());
    const std::string activity = isLive ? live_activity(m) : std::string();
    if (!bare_replies() && m.image_path.empty() && m.attachments.empty()) {
        if (liveThinking) {
            // The row the bubble will actually draw, priced from its own
            // parts (thinking_parts).
            textW = std::min(laneTextW,
                             thinking_parts(app, activity).textW);
        } else {
            // The reader's bubble has memoized its hug for a long time; a
            // reply re-parsed every line of itself every frame to learn
            // the same width. Shown text is the source, so a renamed
            // thread reference or a fold can't be served the old answer.
            const std::string hugKey =
                (m.id.empty() ? ("i" + std::to_string(index)) : m.id) +
                (isLive ? "|ahuglive" : folded ? "|ahugf" : "|ahug") +
                zoom_key();
            if (const auto w = render_cache().hug(hugKey, laneTextW, 0.0f, shown))
                textW = w->text_w;
            else {
                textW = asst_hug_text_w(shown, laneTextW);
                render_cache().put_hug(hugKey, shown, laneTextW, textW, false,
                                       -1.0f, textW);
            }
        }
        if (!liveThinking) {
            if (isLive) {
                // Room for the caret after the last glyph, and for a tool
                // row under a short reply.
                textW = std::min(laneTextW, textW + 8.0f);
                if (!activity.empty())
                    textW = std::max(
                        textW,
                        std::min(laneTextW,
                                 thinking_parts(app, activity).textW));
            }
        }
    }

    auto turn = div(ctx, mk(parent, 200 + index * 10),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), children()})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_margin(Margin{.top = pixels(kTurnGapTop),
                                .right = pixels(0),
                                .bottom = pixels(kTurnGapBot),
                                .left = pixels(0)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name(hanabi::mprobe::on()
                                 ? ("asst_turn#" + std::to_string(index))
                                 : std::string("asst_turn")));
    // Hoverable only because of this listener (ResolveHitTarget skips
    // anything without one); it deliberately does nothing.
    turn.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    turn.ent().get<afterhours::HasColor>().skip_hover_override = true;
    offer_message_menu(ctx, turn.ent(), m);

    // Marker row above the body: STATE only, right-aligned, on the first
    // assistant message of a turn (V2 grouping) — continuation fragments
    // suppress it. It used to lead with a relative time; the reference app stamps no
    // turn, so the time is gone and the row exists only when the run has a
    // subtitle or is still arriving. When it has nothing to say it is not
    // emitted at all, and has_author_row is what both the measure and this
    // draw ask so the 18px cannot drift.
    const bool starred = turn_starred_at(index);
    const bool authorRow = has_author_row(m, isLive, showAuthor);
    (void)starred;
    if (authorRow) {
    const std::string ts = turn_meta_text(m, isLive);
    auto arow = div(ctx, mk(turn.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kAuthorH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::FlexStart)
            .with_margin(Margin{.bottom = pixels(kAuthorGap)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("asst_arow"));
    div(ctx, mk(arow.ent(), 2),
        haloed(ComponentConfig{}
            .with_label(ts)
            .with_size(ComponentSize{children(), pixels(kAuthorH)})
            .with_transparent_bg()
            .with_custom_text_color(stamp_ink())
            .with_font_size(caption_px())
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("asst_ts")));
    }  // authorRow
    // Body starts below the turn's top margin + meta row (when shown):
    // cull the body's off-screen line-segments (intra-message
    // virtualization). Must mirror bubble_height's author-row term exactly.
    const float bodyStartY =
        itemTopY + kTurnGapTop +
        (authorRow ? (kAuthorH + kAuthorGap) : 0.0f) + kBubblePadTop;
    // The body lives inside a left-aligned bubble now (the reference draws
    // the assistant's answer on its own dark surface, not as bare column
    // text). Its padding is the same two constants bubble_height adds.
    const bool bare = bare_replies();
    const bool raw = !isLive && raw_message(m, index);
    auto asstCfg = hanabi::ui::built_config(ComponentConfig{}
            .with_size(ComponentSize{pixels(bare_replies() ? asst_bubble_w(paneWidth) : textW + 2.0f * kBubbleCfgPadX), children()})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_debug_name("asst_bubble"));
    if (bare) asstCfg.with_transparent_bg().with_roundness(0.0f);
    else asstCfg.with_custom_background(theme::bubble_assistant_bg())
            .with_padding(Padding{.top = pixels(kBubblePadTop),
                                  .right = pixels(kBubbleCfgPadX),
                                  .bottom = pixels(kBubblePadBot),
                                  .left = pixels(kBubbleCfgPadX)})
            .with_corner_radius(kBubbleCorner);
    auto asstBubble = div(ctx, mk(turn.ent(), 5), asstCfg);
    // THINKING INDICATOR (the owner: "we are missing these 'in progress, I'm
    // thinking' UI"): while the live turn is still THINKING (no visible
    // tokens yet), show a pulsing accent dot + an italic "Thinking…" label
    // + an elapsed timer, instead of the plain "thinking…" body text. Once
    // real tokens stream in (phase Streaming), fall through to the normal
    // document render so the text takes over.
    if (liveThinking) {
        render_thinking_indicator(ctx, asstBubble.ent(), app, activity);
    } else if (raw) {
        const auto raw_cfg = [](const std::string& words, float h) {
            return hanabi::ui::built_config(ComponentConfig{}
                .with_label(words)
                .with_size(ComponentSize{percent(1.0f), pixels(h)})
                .with_line_height(pixels(line_pitch()))
                .with_transparent_bg()
                .with_custom_text_color(theme::color::to_color(theme::roles().bot_ink))
                .with_font("mono", code_font_px())
                .with_text_overflow(TextOverflow::Wrap)
                .with_alignment(TextAlignment::Left).with_roundness(0.0f)
                .with_debug_name("asst_raw"));
        };
        const float rawW = bare ? asst_bubble_w(paneWidth) : textW;
        const auto rawLines = afterhours::ui::wrap_text(
            mr.body, text_wrap_width(rawW), "mono", code_font_px());
        if (!line_host_block(rawLines.size())) {
            div(ctx, mk(asstBubble.ent(), 6), raw_cfg(mr.body, mr.height));
        } else {
            // The label dropped lines past its box rather than painting
            // over the footer; the host keeps that ceiling.
            const std::size_t fits = static_cast<std::size_t>(
                std::max(0.0f, mr.height) / line_pitch());
            const std::vector<std::string> shownLines(
                rawLines.begin(),
                rawLines.begin() + static_cast<std::ptrdiff_t>(
                    std::min(rawLines.size(), fits)));
            auto host = div(ctx, mk(asstBubble.ent(), 60),
                            spaced_host_cfg(mr.height, "asst_raw"));
            render_plain_lines(ctx, host.ent(), shownLines,
                               [&](const std::string& ln) {
                                   return raw_cfg(ln, line_pitch());
                               });
        }
    } else {
        // The drawn thread names in this reply, for its lines' links.
        richTitleLabels_ = titled_refs_of(m).labels;
        liveBody_ = isLive;
        render_rich_body(ctx, asstBubble.ent(), shown, textW, winTop,
                         winBot, bodyStartY, paint_query_for(index), index);
        liveBody_ = false;
        richTitleLabels_.clear();
        // Words, then a tool: the row goes under the words rather than
        // replacing them, at the height measured() promised.
        if (isLive && !activity.empty())
            render_thinking_indicator(ctx, asstBubble.ent(), app, activity,
                                      kStreamActivityGap);
    }

    // Inline image (agent surface): if the message carries a decodable
    // local image (e.g. a screenshot the agent produced), render it under
    // the text at column width. A dedicated transparent element (its
    // on_draw_fg fires — unlike a custom-bg div, gap #28) draws the cached
    // texture. Height mirrors bubble_height's image term exactly.
    if (!m.image_path.empty() &&
        hanabi::inline_image::available(m.image_path)) {
        const std::string ip = m.image_path;
        const float imgH =
            hanabi::inline_image::fitted_height(ip, textW);
        div(ctx, mk(asstBubble.ent(), 7),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(textW), pixels(imgH)})
                .with_margin(Margin{.top = pixels(4)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([ip, textW, imgH](RectangleType r) {
                    hanabi::inline_image::draw(ip, r.x, r.y, textW, imgH);
                })
                .with_debug_name("asst_image"));
    }

    render_attachment_chips(ctx, asstBubble.ent(), m.attachments, textW, false);
    if (app && !isLive && !raw &&
        (folded || (expanded && lineCount > kFoldLines))) {
        const int hidden = lineCount - kFoldLines;
        std::string flabel = expanded
                                 ? "Show less"
                                 : ("Show " + std::to_string(hidden) +
                                    " more lines");
        auto fbtn = div(ctx, mk(turn.ent(), 3),
            ComponentConfig{}
                .with_label(flabel)
                .with_size(ComponentSize{children(), pixels(22)})
                .with_margin(Margin{.top = pixels(4)})
                .with_padding(Padding{.top = pixels(2), .right = pixels(11),
                                      .bottom = pixels(2),
                                      .left = pixels(11)})
                .with_custom_background(theme::panel_bg_2())
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                .with_custom_text_color(theme::text_secondary())
                // A fold label is 10, in chrome rather than at the
                // message face's ratio.
                .with_font_size(caption_px(10.0f))
                .with_alignment(TextAlignment::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_roundness(0.35f)
                .with_debug_name("asst_fold_btn"));
        fbtn.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        if (fbtn.ent().get<afterhours::ui::HasClickListener>().down) {
            if (expanded) app->expandedMsgs.erase(mkey);
            else app->expandedMsgs.insert(mkey);
            ++app->findFoldVersion;
            invalidate_item_geometry(index);
        }
    }
    message_actions(ctx, turn.ent(), turn.ent(), false, index, mkey, m.text,
                    m.created_at, false, {}, {}, {}, isLive, paneWidth);
    if (app && !isLive) render_link_strip(ctx, turn.ent(), *app, m, mkey, asst_bubble_w(paneWidth));
    if (app && !isLive && !m.widgets_json.empty())
        render_chat_widgets(ctx, turn.ent(), *app, m, asst_bubble_w(paneWidth));
}


}  // namespace ecs
