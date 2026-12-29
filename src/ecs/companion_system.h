#pragma once

// The Companion (the reference's Companion window, the parts this build
// carries): a tracker diff or a task, read in-app from a D/T link.
//
//   A diff: its title, status, repo and version, its files with their line
//   counts; a file opens to EVERY comparison hunk in the reader's diff
//   layout -- interleaved, or the old side beside the new one.
//   A task: Overview (status, priority, owner, tags, description) and
//   Comments (the newest ten, author, when, text -- the reference's 0.8.9),
//   the comments in their own read so a miss fails that page, not the card;
//   and Related (linked diffs with their status, the tasks it depends on and
//   blocks, subtasks and parent -- the web's 9/21 task panel, iss-xxxx), also
//   its own read; a row opens that diff or task right here.
//
// Reads go over the client's GraphQL route off the frame (api/companion_wire
// .h); a read that lands for an entity the reader has left is dropped. Open
// in browser is one click away; Escape closes.

#include <chrono>
#include <future>
#include <string>
#include <variant>

#include "../api/companion_wire.h"
#include "../api/session_changes.h"
#include "../ui/link_detect.h"
#include "../ui/diff_view.h"
#include "../ui/text_select.h"
#include "line_draw_state.h"
#include "../ui/overlay_lifecycle.h"
#include "../ui/secondary_surface.h"
#include "../util/format.h"
#include "companion_open.h"
#include "components.h"
#include "ui_imports.h"
#include "../test_hooks.h"
#include "../util/clipboard.h"
#include "raw_patch_pager.h"

namespace ecs {

struct CompanionSystem : afterhours::System<UIContext<InputAction>> {
    static constexpr int kMaxLines = 22;

    static void service(AppComponent& app) {
        using namespace std::chrono_literals;
        CompanionState& c = app.companion;
        const auto ready = [](auto& f) {
            return f.valid() && f.wait_for(0s) == std::future_status::ready;
        };
        // A shortcode link's answer (main_pane_system link_hotspot): the
        // thread it names opens here when this Mac holds it; anything else
        // goes to the web page.
        if (ready(app.shortcodeFuture)) {
            const std::string sid = app.shortcodeFuture.get();
            if (!sid.empty()) app.shortcodeResolved[app.shortcodeCode] = sid;
            if (!sid.empty() && app.find_summary(sid) != nullptr) {
                app.requestOpenTab = sid;
            } else if (!app.shortcodeUrl.empty()) {
                hanabi::links::open(app.shortcodeUrl);
                app.raise_toast("Opened " + app.shortcodeCode + " in the web app", "",
                                AppComponent::ToastUndo::None);
            }
        }
        if (ready(c.docFuture)) {
            auto r = c.docFuture.get();
            if (c.docGen == c.generation) {
                if (!r.ok) {
                    c.error = "Couldn't read this right now. Try again, or open it in your browser.";
                } else if (c.kind == 'D') {
                    auto p = api::companion::parse_diff(r.value, c.number);
                    if (auto* d = std::get_if<api::companion::Diff>(&p)) c.diff = std::move(*d);
                    else c.error = std::get<std::string>(p);
                } else if (c.kind == 'P') {
                    auto p = api::companion::parse_project(r.value, c.number);
                    if (auto* d = std::get_if<api::companion::Project>(&p)) c.project = std::move(*d);
                    else c.error = std::get<std::string>(p);
                } else {
                    auto p = api::companion::parse_task(r.value, c.number);
                    if (auto* t = std::get_if<api::companion::Task>(&p)) c.task = std::move(*t);
                    else c.error = std::get<std::string>(p);
                }
            }
        }
        if (ready(c.fileFuture)) {
            auto r = c.fileFuture.get();
            if (c.fileGen == c.generation && c.diff && c.selectedFile >= 0 &&
                c.selectedFile < static_cast<int>(c.diff->files.size())) {
                if (!r.ok) {
                    c.fileError = "Couldn't read this file right now. Try again.";
                } else {
                    auto p = api::companion::parse_file(
                        r.value, c.diff->versionId,
                        c.diff->files[static_cast<std::size_t>(c.selectedFile)]);
                    if (auto* h = std::get_if<std::vector<api::companion::Hunk>>(&p))
                        c.hunks = std::move(*h);
                    else
                        c.fileError = std::get<std::string>(p);
                }
            }
        }
        if (ready(c.commentsFuture)) {
            auto r = c.commentsFuture.get();
            if (c.commentsGen == c.generation) {
                if (!r.ok) {
                    c.commentsError = "This task's comments are unavailable right now.";
                } else {
                    auto p = api::companion::parse_comments(r.value, c.number);
                    if (auto* v = std::get_if<std::vector<api::companion::Comment>>(&p))
                        c.comments = std::move(*v);
                    else
                        c.commentsError = std::get<std::string>(p);
                }
            }
        }
        if (ready(c.relatedFuture)) {
            auto r = c.relatedFuture.get();
            if (c.relatedGen == c.generation) {
                if (!r.ok) {
                    c.relatedError = "This task's related work is unavailable right now.";
                } else {
                    auto p = api::companion::parse_related(r.value, c.number);
                    if (auto* v = std::get_if<api::companion::Related>(&p)) c.related = std::move(*v);
                    else c.relatedError = std::get<std::string>(p);
                }
            }
        }
        if (!app.client) return;
        auto client = app.client;
        const std::int64_t n = std::atoll(c.number.c_str());
        if (c.requestRelated && !c.relatedAsked) {
            c.requestRelated = false;
            c.relatedAsked = true;
            c.relatedGen = c.generation;
            const std::string body = api::companion::related_body(n);
            c.relatedFuture = std::async(std::launch::async, [client, body] { return client->graphql(body); });
        }
        if (c.requestLoad) {
            c.requestLoad = false;
            c.docGen = c.generation;
            const std::string body = c.kind == 'D'   ? api::companion::diff_body(n)
                                     : c.kind == 'P' ? api::companion::project_body(c.number)
                                                     : api::companion::task_body(n);
            c.docFuture = std::async(std::launch::async, [client, body] { return client->graphql(body); });
        }
        if (c.requestFile >= 0 && c.diff && c.requestFile < static_cast<int>(c.diff->files.size())) {
            c.selectedFile = c.requestFile;
            c.requestFile = -1;
            c.hunks.reset();
            c.fileError.clear();
            c.showRaw = false;
            c.rawDecided = false;
            c.rawTooBig = false;
            c.rawOffset = 0;
            c.rawPatch.reset();
            c.fileGen = c.generation;
            const std::string body = api::companion::file_body(
                c.diff->versionId, c.diff->files[static_cast<std::size_t>(c.selectedFile)].path);
            c.fileFuture = std::async(std::launch::async, [client, body] { return client->graphql(body); });
        }
        if (c.requestComments && !c.commentsAsked) {
            c.requestComments = false;
            c.commentsAsked = true;
            c.commentsGen = c.generation;
            const std::string body = api::companion::comments_body(n);
            c.commentsFuture =
                std::async(std::launch::async, [client, body] { return client->graphql(body); });
        }
    }

    // A Companion diff line made selectable (iss-xxxx, the reference's
    // quote-code-into-chat): the same
    // drag-select wiring MainPaneSystem::selectable_text gives a
    // transcript line, so the composer's Add-to-chat chip can quote a
    // diff line from this panel too. The selection lives in the shared
    // text_select state, so the main composer's chip picks it up and
    // it survives this panel closing.
    static void selectable_line(UIContext<InputAction>& ctx, Entity& el,
                                const std::string& text, float fontPx,
                                AppComponent* app, bool mono = false) {
        el.addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        el.addComponentIfMissing<afterhours::ui::SkipWhenTabbing>();
        if (el.has<afterhours::HasColor>())
            el.get<afterhours::HasColor>().skip_hover_override = true;
        el.addComponentIfMissing<afterhours::ui::HasCursor>(
            afterhours::ui::CursorType::Text);
        if (!el.has<afterhours::ui::UIComponent>()) return;
        const RectangleType r = el.get<afterhours::ui::UIComponent>().rect();
        hanabi::text_select::update(el.id, r, text, fontPx, ctx.mouse.pos.x,
                                    ctx.mouse.pos.y, ctx.mouse.left_down,
                                    ctx.mouse.just_pressed, {}, {}, 0.0f,
                                    mono ? "mono" : "");
        // Test/screenshot only: adopt a pre-selected run, as
        // MainPaneSystem::selectable_text does for transcript lines.
        if (app && !app->selectDemo.empty()) {
            const size_t at = text.find(app->selectDemo);
            if (at != std::string::npos) {
                auto& st = hanabi::text_select::state();
                st.owner = el.id;
                st.text = text;
                st.fontPx = fontPx;
                st.anchor = at;
                st.cursor = at + app->selectDemo.size();
                st.dragging = false;
                app->selectDemo.clear();
            }
        }
    }

    template <class Line, class Chip>
    void render_project(UIContext<InputAction>& ctx, AppComponent& app, CompanionState& c, Entity& panel,
                        float w, Line&& line, Chip&& chip) {
        if (!c.project) {
            line(panel, 2, "Reading the project\xe2\x80\xa6", 22.0f, theme::text_secondary(), theme::type::SM,
                 "companion_loading");
            return;
        }
        const api::companion::Project& p = *c.project;
        line(panel, 2, p.title, 24.0f, theme::text_primary(), theme::type::HEADING, "companion_title");
        std::string meta = p.status;
        if (!p.priority.empty()) meta += (meta.empty() ? "" : "  \xc2\xb7  ") + ("priority " + p.priority);
        if (!p.owner.empty())
            meta += (meta.empty() ? "" : "  \xc2\xb7  ") + ("owner " + api::companion::person_label(p.owner, p.ownerHandle));
        if (!meta.empty()) line(panel, 3, meta, 20.0f, theme::text_secondary(), theme::type::SM, "companion_meta");
        std::string when;
        if (!p.start.empty()) when = "Starts " + p.start;
        if (!p.target.empty()) when += (when.empty() ? "" : "  \xc2\xb7  ") + ("Target " + p.target);
        if (!when.empty()) line(panel, 4, when, 20.0f, theme::text_faint(), theme::type::SM, "companion_when");
        std::string progress;
        if (p.closedTasks >= 0 && p.totalTasks >= 0)
            progress = std::to_string(p.closedTasks) + " of " + std::to_string(p.totalTasks) +
                       (p.totalTasks == 1 ? " task" : " tasks") + " closed";
        if (p.percentComplete >= 0)
            progress += (progress.empty() ? "" : "  \xc2\xb7  ") + std::to_string(p.percentComplete) + "% complete";
        if (!progress.empty()) {
            auto bar = div(ctx, mk(panel, 5),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(w), pixels(24.0f)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_render_layer(13)
                    .with_debug_name("companion_progress"));
            const float trackW = 120.0f;
            const float fill = p.percentComplete >= 0 ? trackW * static_cast<float>(p.percentComplete) / 100.0f : 0.0f;
            div(ctx, mk(bar.ent(), 1),
                ComponentConfig{}

                    .with_size(ComponentSize{pixels(trackW), pixels(8.0f)})
                    .with_margin(Margin{.right = pixels(10.0f)})
                    .with_custom_background(theme::panel_bg_2())
                    .with_roundness(0.5f)
                    .with_render_layer(13)
                    .with_on_draw_fg([fill](RectangleType r) {
                        if (fill <= 0.0f) return;
                        afterhours::draw_rectangle_rounded(RectangleType{r.x, r.y, fill, r.height}, 1.0f, 6,
                                                           theme::accent());
                    })
                    .with_debug_name("companion_progress_bar"));
            line(bar.ent(), 2, progress, 20.0f, theme::text_secondary(), theme::type::SM,
                 "companion_progress_text", w - trackW - 10.0f);
        }
        int id = 6;
        if (!p.teams.empty()) {
            std::string teams;
            for (const auto& t : p.teams) teams += (teams.empty() ? "" : ", ") + t;
            line(panel, id++, "Teams: " + teams, 20.0f, theme::text_secondary(), theme::type::SM, "companion_teams");
        }
        if (!p.documents.empty()) {
            auto docs = div(ctx, mk(panel, id++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(w), pixels(30.0f)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_render_layer(13)
                    .with_debug_name("companion_documents"));
            int k = 1;
            for (const auto& d : p.documents) {
                const float bw = std::clamp(theme::text_px(d.title.c_str(), theme::type::SM) + 24.0f, 60.0f, 220.0f);
                if (chip(docs.ent(), k, d.title, false, bw, "companion_document_" + std::to_string(k)))
                    hanabi::links::open(d.url);
                ++k;
            }
        }
        const auto paras = api::changes::split_lines(p.description);
        for (std::size_t i = 0; i < paras.size() && i < 14; ++i)
            line(panel, id++, paras[i], 18.0f, theme::text_primary(), theme::type::SM,
                 "companion_desc_" + std::to_string(i));
        if (paras.empty())
            line(panel, id++, "No description.", 18.0f, theme::text_faint(), theme::type::SM, "companion_desc_empty");
        else if (p.truncated || paras.size() > 14)
            line(panel, id++, "\xe2\x80\xa6 more in the browser", 18.0f, theme::text_faint(), theme::type::SM,
                 "companion_desc_more");
        (void)app;
    }

    void for_each_with(Entity&, UIContext<InputAction>& ctx, float) override {
        auto* app = find_singleton<AppComponent>();
        if (app == nullptr) return;
        service(*app);
        CompanionState& c = app->companion;
        if (!c.open || !app->companionContent.valid) return;
        ctx.theme.background = theme::panel_bg();
        Entity& uiRoot = ui_imm::getUIRootEntity();
        // The container carved this rect and drew the chrome above it. The
        // entity scrolls inside it, which the old fixed sheet never had to:
        // a stage at half height would otherwise cut a task in two.
        const auto host = app->companionContent;
        constexpr float kPad = 14.0f;
        const float w = std::max(120.0f, host.w - kPad * 2.0f);
        auto outer = div(ctx, mk(uiRoot, 8510),
                         preset::ScrollPanel()
                             .with_size(ComponentSize{pixels(host.w), pixels(host.h)})
                             .with_absolute_position()
                             .with_translate(host.x, host.y)
                             .with_flex_wrap(FlexWrap::NoWrap)
                             .with_transparent_bg()
                             .with_roundness(0.0f)
                             .with_render_layer(13)
                             .with_debug_name("companion_panel"));
        hanabi::apply_scroll_prefs(outer.ent());
        auto panel = div(ctx, mk(outer.ent(), 1),
                         ComponentConfig{}
                             .with_size(ComponentSize{pixels(w), children()})
                             .with_margin(Margin{.top = pixels(12.0f), .left = pixels(kPad)})
                             .with_flex_direction(FlexDirection::Column)
                             .with_flex_wrap(FlexWrap::NoWrap)
                             .with_transparent_bg()
                             .with_roundness(0.0f)
                             .with_render_layer(13)
                             .with_debug_name("companion_panel_body"));
        const auto line = [&](Entity& at, int id, const std::string& words, float h,
                              theme::Color ink, float size, const std::string& dbg,
                              float width = -1.0f, bool selectable = false,
                              bool mono = false) {
            // A title wraps in a 340pt pane. Ellipsizing it was fine on an
            // 860pt sheet and would cut most task titles in half here.
            const bool wraps = dbg == "companion_title" || dbg.rfind("companion_desc_", 0) == 0 ||
                               dbg == "companion_meta" || dbg == "companion_subscribers" ||
                               dbg == "companion_when" || dbg == "companion_tags";
            if (wraps)
                h = afterhours::ui::measure_text_wrapped(
                        words, std::max(24.0f, (width < 0 ? w : width) - 10.0f),
                        afterhours::ui::UIComponent::DEFAULT_FONT, size)
                        .height + 6.0f;
            // A fresh config per div: div moves the one it is handed.
            const auto make_cfg = [&]() {
                auto cfg = hanabi::ui::built_config(ComponentConfig{}
                               .with_label(words.empty() ? std::string(" ") : words)
                               .with_size(ComponentSize{pixels(width < 0 ? w : width), pixels(h)})
                               .with_transparent_bg()
                               .with_custom_text_color(ink)
                               .with_font_size(size)
                               .with_alignment(TextAlignment::Left)
                               .with_text_overflow(wraps ? TextOverflow::Wrap
                                                         : TextOverflow::Ellipsis)
                               .with_roundness(0.0f)
                               .with_render_layer(13)
                               .with_debug_name(dbg));
                if (mono) cfg.with_font("mono", size);
                return cfg;
            };
            if (!selectable) {
                div(ctx, mk(at, id), make_cfg());
                return;
            }
            auto cfg = make_cfg();
            // Selectable (iss-xxxx, diff lines only): the band paints in
            // on_draw_bg behind the glyphs, as on a transcript line --
            // this element's fill is transparent, so nothing covers it.
            const auto ep = mk(at, id);
            Entity& lineEnt = ep.first.get();
            auto& ld = lineEnt.addComponentIfMissing<ecs::LineDrawState>();
            ld.text = words;
            ld.query.clear();
            ld.findOffsets.clear();
            ld.links.clear();
            ld.id = lineEnt.id;
            ecs::LineDrawState* ldp = &ld;
            cfg.with_on_draw_bg([ldp, size, mono](RectangleType r) {
                hanabi::text_select::draw(ldp->id, r, ldp->text, size, {}, {},
                                          0.0f, mono ? "mono" : "");
            });
            auto el = div(ctx, ep, cfg);
            selectable_line(ctx, el.ent(), words, size, app, mono);
        };
        const auto chip = [&](Entity& at, int id, const std::string& label, bool on, float bw,
                              const std::string& dbg) {
            return button(ctx, mk(at, id),
                ComponentConfig{}
                    .with_label(label)
                    .with_size(ComponentSize{pixels(bw), pixels(26)})
                    .with_margin(Margin{.right = pixels(8)})
                    .with_custom_background(on ? theme::accent() : theme::panel_bg_2())
                    .with_custom_text_color(on ? theme::Color{255, 255, 255, 255}
                                               : theme::text_primary())
                    .with_border(theme::border_raised(), pixels(1.0f))
                    .with_font_size(theme::type::SM)
                    .with_corner_radius(6.0f)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_render_layer(13)
                    .with_debug_name(dbg));
        };
        const auto row = [&](int id, const std::string& dbg, float h = 32.0f) {
            return div(ctx, mk(panel.ent(), id),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(w), pixels(h)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_render_layer(13)
                    .with_debug_name(dbg));
        };

        // Header: the entity, and the way out to the browser.
        const std::string ref = (c.kind == 'P' ? std::string("PRJ") : std::string(1, c.kind)) + c.number;
        auto head = row(1, "companion_head", 34.0f);
        line(head.ent(), 1, ref, 30.0f, theme::text_primary(), theme::type::SM, "companion_ref",
             std::max(60.0f, w - 148.0f));
        if (chip(head.ent(), 2, "Open in browser", false, 140, "companion_open_web")) {
            const std::string url = hanabi::links::url_for(app->trackerBaseUrl, ref);
            if (!url.empty()) hanabi::links::open(url);
        }

        if (!c.error.empty()) {
            line(panel.ent(), 2, c.error, 22.0f, theme::destructive(), theme::type::SM,
                 "companion_error");
            return;
        }
        if (c.kind == 'D') {
            if (!c.diff) {
                line(panel.ent(), 2, "Reading the diff\xe2\x80\xa6", 22.0f, theme::text_secondary(),
                     theme::type::SM, "companion_loading");
                return;
            }
            const auto& d = *c.diff;
            line(panel.ent(), 2, d.title, 24.0f, theme::text_primary(), theme::type::HEADING,
                 "companion_title");
            std::string meta = d.status;
            if (!d.repo.empty()) meta += (meta.empty() ? "" : "  \xc2\xb7  ") + d.repo;
            if (!d.versionLabel.empty()) meta += "  \xc2\xb7  " + d.versionLabel;
            meta += "  \xc2\xb7  " + std::to_string(d.totalFiles) +
                    (d.totalFiles == 1 ? " file" : " files");
            line(panel.ent(), 3, meta, 20.0f, theme::text_secondary(), theme::type::SM,
                 "companion_meta");
            // The files: each a chip-row; the open one is drawn selected.
            for (std::size_t i = 0; i < d.files.size() && i < 8; ++i) {
                const auto& f = d.files[i];
                std::string label = f.path + "   " + api::changes::counts(f.added, f.deleted);
                if (f.change == "TYPE_ADD") label += "   new";
                if (f.change == "TYPE_DELETE") label += "   deleted";
                auto b = button(ctx, mk(panel.ent(), 10 + static_cast<int>(i)),
                    hanabi::surface::option_row(w, 24.0f,
                                                static_cast<int>(i) == c.selectedFile, 11)
                        .with_label(label)
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_render_layer(13)
                        .with_debug_name("companion_file_" + std::to_string(i)));
                if (b) c.requestFile = static_cast<int>(i);
            }
            if (d.files.size() > 8)
                line(panel.ent(), 19, std::to_string(d.files.size() - 8) + " more files", 18.0f,
                     theme::text_faint(), theme::type::SM, "companion_more_files");
            if (c.selectedFile < 0) {
                line(panel.ent(), 20, "Pick a file to read its changes.", 20.0f,
                     theme::text_faint(), theme::type::SM, "companion_pick");
                return;
            }
            if (!c.fileError.empty()) {
                line(panel.ent(), 20, c.fileError, 20.0f, theme::destructive(), theme::type::SM,
                     "companion_file_error");
                return;
            }
            if (!c.hunks) {
                line(panel.ent(), 20, "Reading the file\xe2\x80\xa6", 20.0f, theme::text_secondary(),
                     theme::type::SM, "companion_file_loading");
                return;
            }
            // The raw patch fallback (ui/raw_patch.h), decided once for
            // these hunks rather than scanned per frame. The drawn diff
            // below re-diffs every hunk each frame and caps what's drawn,
            // so a generated file both stalls the panel and ends at
            // "open it in your browser". Past the native budget the
            // patch itself pages here instead; a smaller file the cap
            // still clips offers it beside the diff.
            if (!c.rawDecided) {
                c.rawDecided = true;
                std::size_t bytes = 0;
                for (const auto& h : *c.hunks) bytes += h.oldText.size() + h.newText.size();
                if (bytes > hanabi::raw_patch::kNativeBytes) {
                    c.rawTooBig = true;
                } else {
                    hanabi::raw_patch::Shape shape;
                    for (const auto& h : *c.hunks) {
                        hanabi::raw_patch::add_shape(shape, h.oldText);
                        hanabi::raw_patch::add_shape(shape, h.newText);
                    }
                    c.rawTooBig = shape.too_big();
                }
                c.showRaw = c.rawTooBig;
            }
            const float raw_code_px =
                theme::type::code_chrome_points(theme::type::CODE_PT);
            if (c.showRaw) {
                if (!c.rawPatch) {
                    std::vector<hanabi::raw_patch::Section> sections;
                    for (const auto& h : *c.hunks)
                        sections.push_back(
                            {"@@ lines " + std::to_string(h.newOffset) + "\xe2\x80\x93" +
                                 std::to_string(h.newOffset + std::max(0, h.newLength - 1)) +
                                 " @@",
                             h.oldText, h.newText});
                    c.rawPatch = hanabi::raw_patch::prepare(hanabi::raw_patch::build(
                        d.files[static_cast<std::size_t>(c.selectedFile)].path, sections));
                }
                auto head = row(20, "companion_raw_head", 30.0f);
                line(head.ent(), 1,
                     c.rawTooBig ? "Too large for the diff view, so this is the patch itself."
                                 : "The whole patch, a window at a time.",
                     20.0f, theme::text_secondary(), theme::type::SM, "companion_raw_reason",
                     c.rawTooBig ? w : std::max(80.0f, w - 76.0f));
                if (!c.rawTooBig &&
                    chip(head.ent(), 2, "Diff", false, 68, "companion_raw_toggle")) {
                    c.showRaw = false;
                    c.rawOffset = 0;
                }
                const auto win = hanabi::raw_patch::window(
                    c.rawPatch->lines(), c.rawOffset,
                    static_cast<std::size_t>(kMaxLines));
                const bool blueOrange =
                    Settings::get().get_diff_colors() == "blue_orange";
                int id = 100;
                for (std::size_t i = win.first; i < win.past; ++i) {
                    const std::string text =
                        hanabi::raw_patch::display_line(c.rawPatch->line(i));
                    const bool header = text.rfind("@@", 0) == 0 ||
                                        text.rfind("--- ", 0) == 0 ||
                                        text.rfind("+++ ", 0) == 0;
                    line(panel.ent(), id++, text, 17.0f,
                         header ? theme::text_faint()
                         : !text.empty() && text[0] == '+' ? theme::diff_added(blueOrange)
                         : !text.empty() && text[0] == '-' ? theme::diff_removed(blueOrange)
                                                            : theme::text_primary(),
                         raw_code_px,
                         "companion_raw_line_" + std::to_string(i - win.first), -1.0f,
                         !header, true);
                }
                raw_patch_ui::pager(
                    ctx, panel.ent(), 500, w, win, "companion_raw", 13,
                    [app](std::size_t to) { app->companion.rawOffset = to; },
                    [app] {
                        if (!app->companion.rawPatch) return;
                        hanabi::clipboard::set_text(app->companion.rawPatch->text);
                        hanabi::test_hooks::record_clipboard_text(
                            app->companion.rawPatch->text);
                    });
                return;
            }
            // A clipped diff offers its patch where it used to send the
            // reader to a browser for lines this panel already holds.
            const auto raw_offer = [&](int id, std::size_t more, const char* noun) {
                auto foot = row(id, "companion_more_row", 30.0f);
                line(foot.ent(), 1,
                     hanabi::raw_patch::grouped(more) + " more " + noun, 18.0f,
                     theme::text_faint(), theme::type::SM, "companion_more_lines",
                     std::max(80.0f, w - 104.0f));
                if (chip(foot.ent(), 2, "Raw patch", false, 96, "companion_raw_toggle")) {
                    c.showRaw = true;
                    c.rawOffset = 0;
                }
            };
            // EVERY hunk, in the layout the reader picked for diffs: a
            // range header per hunk, then context, removals and additions
            // interleaved, or the old side beside the new one. The model
            // in ui/diff_view.h does the pairing and the whitespace
            // folding here exactly as it does for a card, so the two
            // viewers can't disagree about a patch. Code at 12 in the code
            // face's own metrics -- this drew proportionally, so columns
            // didn't line up down a hunk -- and chrome, because the
            // Companion sits outside the transcript column. The 17 pitch
            // still holds the code face's 16 line. The hunks name only the
            // new side's offsets, so split rows here carry no line numbers
            // rather than inventing the old ones.
            const float code_px =
                theme::type::code_chrome_points(theme::type::CODE_PT);
            using Kind = hanabi::unified_diff::Kind;
            std::vector<hanabi::unified_diff::Line> all;
            for (const auto& h : *c.hunks) {
                all.push_back({Kind::Hunk,
                               "@@ lines " + std::to_string(h.newOffset) + "\xe2\x80\x93" +
                                   std::to_string(h.newOffset + std::max(0, h.newLength - 1)) +
                                   " @@"});
                for (const auto& l : api::changes::diff_lines(h.oldText, h.newText))
                    all.push_back(l.side == api::changes::Side::Added
                                      ? hanabi::unified_diff::Line{Kind::Added, "+ " + l.text}
                                  : l.side == api::changes::Side::Removed
                                      ? hanabi::unified_diff::Line{Kind::Removed, "- " + l.text}
                                      : hanabi::unified_diff::Line{Kind::Context, "  " + l.text});
            }
            const auto shown = hanabi::diff_view::filter(
                all, Settings::get().get_diff_hide_whitespace());
            const bool blueOrange = Settings::get().get_diff_colors() == "blue_orange";
            const auto ink = [&](Kind kind) {
                return kind == Kind::Added    ? theme::diff_added(blueOrange)
                       : kind == Kind::Removed ? theme::diff_removed(blueOrange)
                       : kind == Kind::Hunk    ? theme::text_faint()
                                               : theme::text_primary();
            };
            const auto spelled = [](std::string text) {
                if (!text.empty() && text[0] == '-')
                    text.replace(0, 1, "\xe2\x88\x92");
                return text;
            };
            int drawn = 0, id = 100;
            if (Settings::get().get_diff_layout() != "split") {
                for (const auto& l : shown.lines) {
                    if (drawn >= kMaxLines) break;
                    line(panel.ent(), id++, spelled(l.text), 17.0f, ink(l.kind), code_px,
                         l.kind == Kind::Hunk
                             ? "companion_hunk_" + std::to_string(drawn)
                             : "companion_line_" + std::to_string(drawn),
                         -1.0f, l.kind != Kind::Hunk, true);
                    ++drawn;
                }
                if (static_cast<int>(shown.lines.size()) > drawn)
                    raw_offer(id++, shown.lines.size() - static_cast<std::size_t>(drawn),
                              "lines");
                return;
            }
            const float charW = std::max(1.0f, theme::text_px_mono("0", code_px));
            const float sideW = std::floor((w - 1.0f) / 2.0f);
            const auto cols = [&](float width) {
                return static_cast<std::size_t>(
                    std::max(8.0f, std::floor(width / charW)));
            };
            const auto rows = hanabi::diff_view::visual_split(shown.lines, cols(sideW),
                                                              cols(w), true);
            const auto band = [&](const hanabi::diff_view::Cell& cell) {
                if (!cell.present)
                    return theme::over_opacity(theme::text_secondary(), theme::panel_bg(), 0.05);
                if (cell.kind == Kind::Added || cell.kind == Kind::Removed) {
                    const theme::Color c = ink(cell.kind);
                    return theme::over(theme::Color{c.r, c.g, c.b, 34}, theme::panel_bg());
                }
                return theme::panel_bg();
            };
            const auto cell_div = [&](Entity& parent, int cellId,
                                      const hanabi::diff_view::Cell& cell, float width,
                                      const std::string& dbg) {
                auto box = div(ctx, mk(parent, cellId),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(width), pixels(17.0f)})
                        .with_flex_direction(FlexDirection::Row)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_custom_background(band(cell))
                        .with_roundness(0.0f)
                        .with_render_layer(13)
                        .with_debug_name(dbg + "_cell"));
                if (cell.present)
                    line(box.ent(), 1, spelled(cell.text), 17.0f, ink(cell.kind), code_px,
                         dbg, width, cell.kind != Kind::Hunk, true);
            };
            for (std::size_t i = 0; i < rows.size() && drawn < kMaxLines; ++i, ++drawn) {
                const auto& row = rows[i];
                if (row.full) {
                    cell_div(panel.ent(), id++, row.left, w,
                             "companion_split_full_" + std::to_string(i));
                    continue;
                }
                auto lineRow = div(ctx, mk(panel.ent(), id++),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(w), pixels(17.0f)})
                        .with_flex_direction(FlexDirection::Row)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_transparent_bg()
                        .with_roundness(0.0f)
                        .with_render_layer(13)
                        .with_debug_name("companion_split_row_" + std::to_string(i)));
                cell_div(lineRow.ent(), 1, row.left, sideW,
                         "companion_split_left_" + std::to_string(i));
                div(ctx, mk(lineRow.ent(), 2),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(1.0f), pixels(17.0f)})
                        .with_custom_background(theme::border())
                        .with_roundness(0.0f)
                        .with_render_layer(13)
                        .with_debug_name("companion_split_divider"));
                cell_div(lineRow.ent(), 3, row.right, w - sideW - 1.0f,
                         "companion_split_right_" + std::to_string(i));
            }
            if (static_cast<int>(rows.size()) > drawn)
                raw_offer(id++, rows.size() - static_cast<std::size_t>(drawn), "rows");
            return;
        }

        // A task.
        if (c.kind == 'P') {
            render_project(ctx, *app, c, panel.ent(), w, line, chip);
            return;
        }
        if (!c.task) {
            line(panel.ent(), 2, "Reading the task\xe2\x80\xa6", 22.0f, theme::text_secondary(),
                 theme::type::SM, "companion_loading");
            return;
        }
        const auto& t = *c.task;
        line(panel.ent(), 2, t.title, 24.0f, theme::text_primary(), theme::type::HEADING,
             "companion_title");
        auto tabs = row(3, "companion_pages");
        if (chip(tabs.ent(), 1, "Overview", c.page == 0, std::min(132.0f, (w - 16.0f) / 3.0f), "companion_page_overview"))
            c.page = 0;
        if (chip(tabs.ent(), 2, "Comments", c.page == 1, std::min(132.0f, (w - 16.0f) / 3.0f), "companion_page_comments")) {
            c.page = 1;
            c.requestComments = true;
        }
        if (chip(tabs.ent(), 3, "Related", c.page == 2, std::min(132.0f, (w - 16.0f) / 3.0f), "companion_page_related")) {
            c.page = 2;
            c.requestRelated = true;
        }
        if (c.page == 0) {
            std::string meta = t.status;
            if (!t.priority.empty()) meta += "  \xc2\xb7  priority " + t.priority;
            if (!t.owner.empty())
                meta += "  \xc2\xb7  owner " + api::companion::person_label(t.owner, t.ownerHandle);
            line(panel.ent(), 4, meta, 20.0f, theme::text_secondary(), theme::type::SM,
                 "companion_meta");
            std::string when;
            if (t.updated > 0) when = "Updated " + fmtutil::relative_time(t.updated) + " ago";
            if (!t.creator.empty())
                when += (when.empty() ? "" : "  \xc2\xb7  ") +
                        ("filed by " + api::companion::person_label(t.creator, t.creatorHandle));
            if (!when.empty())
                line(panel.ent(), 5, when, 20.0f, theme::text_faint(), theme::type::SM,
                     "companion_when");
            if (!t.tags.empty()) {
                std::string tags;
                for (const auto& g : t.tags) tags += (tags.empty() ? "" : ", ") + g;
                if (t.tagCount > static_cast<int>(t.tags.size()))
                    tags += " and " + std::to_string(t.tagCount - static_cast<int>(t.tags.size())) + " more";
                line(panel.ent(), 6, "Tags: " + tags, 20.0f, theme::text_secondary(),
                     theme::type::SM, "companion_tags");
            }
            // Subscribers: the count, then who (people only).
            if (t.subscriberCount >= 0) {
                std::string who = t.subscriberCount == 0
                                      ? std::string("No subscribers")
                                      : "Subscribers (" + std::to_string(t.subscriberCount) + ")";
                if (!t.subscribers.empty()) {
                    who += ": ";
                    for (std::size_t i = 0; i < t.subscribers.size(); ++i)
                        who += (i ? ", " : "") + t.subscribers[i];
                    if (t.subscriberCount > static_cast<int>(t.subscribers.size()))
                        who += " and " + std::to_string(t.subscriberCount - static_cast<int>(t.subscribers.size())) +
                               " more";
                }
                line(panel.ent(), 7, who, 20.0f, theme::text_secondary(), theme::type::SM,
                     "companion_subscribers");
            }
            int id = 20;
            const auto paras = api::changes::split_lines(t.description);
            for (std::size_t i = 0; i < paras.size() && i < 14; ++i)
                line(panel.ent(), id++, paras[i], 18.0f, theme::text_primary(), theme::type::SM,
                     "companion_desc_" + std::to_string(i));
            if (paras.empty())
                line(panel.ent(), id++, "No description.", 18.0f, theme::text_faint(),
                     theme::type::SM, "companion_desc_empty");
            return;
        }
        if (c.page == 2) {
            // Related: each section with its count, each row a button that
            // opens that diff or task in this panel.
            if (!c.relatedError.empty()) {
                line(panel.ent(), 4, c.relatedError, 20.0f, theme::destructive(), theme::type::SM,
                     "companion_related_error");
                return;
            }
            if (!c.related) {
                line(panel.ent(), 4, "Reading the related work\xe2\x80\xa6", 20.0f, theme::text_secondary(),
                     theme::type::SM, "companion_related_loading");
                return;
            }
            const auto& rel = *c.related;
            if (rel.empty()) {
                line(panel.ent(), 4, "Nothing is linked to this task.", 20.0f, theme::text_faint(),
                     theme::type::SM, "companion_related_empty");
                return;
            }
            int id = 40;
            std::optional<std::pair<char, std::string>> go;
            const auto section = [&](const char* name, const std::vector<api::companion::RelatedRow>& rows,
                                     int total) {
                if (rows.empty()) return;
                line(panel.ent(), id++, std::string(name) + " (" + std::to_string(total) + ")", 20.0f,
                     theme::text_secondary(), theme::type::SM, std::string("companion_related_head_") + name);
                for (const auto& r : rows) {
                    const std::string ref = std::string(1, r.kind) + r.number;
                    if (button(ctx, mk(panel.ent(), id++),
                               ComponentConfig{}
                                   .with_label(ref + "  " + r.title + "  \xc2\xb7  " + r.status)
                                   .with_size(ComponentSize{pixels(w), pixels(24)})
                                   .with_transparent_bg()
                                   .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                                   .with_custom_text_color(theme::text_primary())
                                   .with_font_size(theme::type::SM)
                                   .with_alignment(TextAlignment::Left)
                                   .with_text_overflow(TextOverflow::Ellipsis)
                                   .with_cursor(afterhours::ui::CursorType::Pointer)
                                   .with_render_layer(13)
                                   .with_debug_name("companion_related_" + ref)))
                        go = std::make_pair(r.kind, r.number);
                }
                if (total > static_cast<int>(rows.size()))
                    line(panel.ent(), id++,
                         std::to_string(total - static_cast<int>(rows.size())) + " more \xe2\x80\x94 open it in your browser",
                         18.0f, theme::text_faint(), theme::type::SM, std::string("companion_related_more_") + name);
            };
            if (rel.parent) section("Parent", {*rel.parent}, 1);
            section("Diffs", rel.diffs.rows, rel.diffs.total);
            section("Depends on", rel.dependsOn.rows, rel.dependsOn.total);
            section("Blocks", rel.blocks.rows, rel.blocks.total);
            section("Subtasks", rel.subtasks.rows, rel.subtasks.total);
            if (go) {
                // A related item follows the same rule as a link to it, so a
                // subtask leaves for the browser when tasks aren't allowed
                // in here rather than sneaking in through its parent.
                const auto where = companion_container::route(
                    go->first, Settings::get().get_open_items_in(),
                    Settings::get().get_native_diffs_choice(),
                    Settings::get().get_tasks_in_companion(), false);
                if (where == companion_container::Destination::Browser) {
                    const std::string url = hanabi::links::url_for(
                        app->trackerBaseUrl, std::string(1, go->first) + go->second);
                    if (!url.empty()) hanabi::links::open(url);
                } else {
                    // A related item is another tab, not a replacement.
                    companion_open::open(*app, companion_open::focused_session(*app),
                                         companion_container::entity_payload(go->first,
                                                                             go->second));
                }
            }
            return;
        }
        // Comments: newest first.
        if (!c.commentsError.empty()) {
            line(panel.ent(), 4, c.commentsError, 20.0f, theme::destructive(), theme::type::SM,
                 "companion_comments_error");
            return;
        }
        if (!c.comments) {
            line(panel.ent(), 4, "Reading the comments\xe2\x80\xa6", 20.0f, theme::text_secondary(),
                 theme::type::SM, "companion_comments_loading");
            return;
        }
        if (c.comments->empty()) {
            line(panel.ent(), 4, "No comments yet.", 20.0f, theme::text_faint(), theme::type::SM,
                 "companion_comments_empty");
            return;
        }
        int id = 30;
        for (std::size_t i = 0; i < c.comments->size(); ++i) {
            const auto& m = (*c.comments)[i];
            std::string who = m.author;
            if (m.created > 0) who += "  \xc2\xb7  " + fmtutil::relative_time(m.created) + " ago";
            line(panel.ent(), id++, who, 18.0f, theme::text_secondary(), theme::type::SM,
                 "companion_comment_author_" + std::to_string(i));
            line(panel.ent(), id++, m.text, 20.0f, theme::text_primary(), theme::type::SM,
                 "companion_comment_text_" + std::to_string(i));
        }
    }
};

}  // namespace ecs
