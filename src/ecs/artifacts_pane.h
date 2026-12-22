#pragma once

// Artifacts, as a pane: every file a conversation showed, findable without
// scrolling back to its row.
//
// The scope is the part to read first. There's no cross-session read this
// client can vouch for -- the audit names a per-session reachable route
// without its answer's shape -- so the pane doesn't pretend to list the
// account. "Open and recent" folds the transcripts in memory, and "This
// Mac" adds the transcripts cached here, walked newest conversation first
// a bounded step at a time on a worker, with a button rather than an
// endless scroll. The footer says which conversations can't be in it.
// Sensitive conversations stay out of both scopes, the search index's rule:
// a library card is content, and a refusal remembered here shouldn't
// outlive the transcript it came from.
//
// A card opens its conversation with the artifact in that conversation's
// Companion, through the one door every artifact already takes, so the
// fetch, the renderer and the exits are the transcript row's own.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <future>
#include <set>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "../api/disk_cache.h"
#include "../settings.h"
#include "../ui/artifact_models.h"
#include "../ui/edged_field.h"
#include "../ui/icons.h"
#include "catalog_board_ui.h"
#include "companion_open.h"
#include "components.h"
#include "thread_model.h"
#include "ui_imports.h"

namespace ecs {

namespace artifacts_pane_detail {

namespace L = hanabi::artifact_library;

// Conversations a step of the cached walk reads. A cached transcript is a
// full JSON parse, and a library that read thousands of them because a pane
// opened would spend the launch budget on a tab nobody asked to go deep in.
inline constexpr std::size_t kWalkStep = 24;

// The loader's rule, restated because the loader isn't includable here: the
// mock never touches the disk cache except under its audit knob.
inline bool disk_cache_enabled(const AppComponent& app) {
    static const bool mockDisk = [] {
        const char* v = std::getenv("HANABI_MOCK_DISK_CACHE");
        return v != nullptr && *v == '1';
    }();
    return app.backend_label != "mock" || mockDisk;
}

inline std::unordered_set<std::string> refused_sessions(const AppComponent& app) {
    std::unordered_set<std::string> out = api::disk_cache::known_sensitive_ids();
    for (const auto* rows : {&app.sessions, &app.subagentSessions})
        for (const api::SessionSummary& s : *rows)
            if (api::session_modes_refuse_storage(s)) out.insert(s.id);
    return out;
}

// Open panes first, then the recent cache, one copy a conversation -- the
// search index's order, because the cache often holds an older copy of an
// open transcript.
inline std::pair<std::vector<L::Entry>, std::set<std::string>> held_entries(
    const AppComponent& app, const std::unordered_set<std::string>& refused) {
    std::vector<L::Entry> out;
    std::set<std::string> sessions;
    const auto take = [&](const api::Session* s) {
        if (s == nullptr || s->summary.id.empty() || refused.count(s->summary.id) ||
            api::session_modes_refuse_storage(s->summary) ||
            !sessions.insert(s->summary.id).second)
            return;
        auto got = L::collect(*s);
        out.insert(out.end(), std::make_move_iterator(got.begin()),
                   std::make_move_iterator(got.end()));
    };
    for (const Pane& pane : app.panes)
        if (pane.openSession) take(&*pane.openSession);
    for (const std::string& id : app.transcriptCache.order())
        take(app.transcriptCache.peek(id));
    return {std::move(out), std::move(sessions)};
}

inline std::vector<L::Entry> read_cached(const std::vector<std::string>& ids) {
    std::vector<L::Entry> out;
    for (const std::string& id : ids) {
        auto disk = api::disk_cache::load_transcript(id);
        if (!disk || api::session_modes_refuse_storage(disk->summary)) continue;
        auto got = L::collect(*disk);
        out.insert(out.end(), std::make_move_iterator(got.begin()),
                   std::make_move_iterator(got.end()));
    }
    return out;
}

inline void start_walk(AppComponent& app) {
    auto& st = app.artifactsPane;
    st.walkStarted = true;
    st.epoch = api::disk_cache::epoch();
    st.candidates.clear();
    st.cached.clear();
    st.next = 0;
    if (!disk_cache_enabled(app)) return;
    // The catalog as it stands, copied: the worker must not read rows the
    // frame is replacing. Refresh is how a newer catalog gets in.
    const auto refused = refused_sessions(app);
    std::vector<std::pair<std::int64_t, std::string>> rows;
    std::set<std::string> seen;
    for (const auto* list : {&app.sessions, &app.subagentSessions})
        for (const api::SessionSummary& s : *list)
            if (!s.id.empty() && !refused.count(s.id) && seen.insert(s.id).second)
                rows.emplace_back(s.updated_at, s.id);
    // An archived thread with a cached transcript still made artifacts.
    // The transcripts on disk name who's worth looking up.
    for (const auto& id : api::disk_cache::transcript_ids())
        if (!refused.count(id) && seen.count(id) == 0) {
            if (const auto row = app.coldSessions.find(id))
                rows.emplace_back(row->updated_at, id);
            else if (const auto kid = app.coldChildren.find(id))
                rows.emplace_back(kid->updated_at, id);
        }
    st.pendingFirst = true;
    st.pending = std::async(std::launch::async, [rows = std::move(rows)]() mutable {
        std::vector<std::string> ids;
        ids.reserve(rows.size());
        for (const auto& [at, id] : rows) ids.push_back(id);
        const auto present = api::disk_cache::transcripts_present(ids);
        std::erase_if(rows, [&](const auto& r) { return !present.count(r.second); });
        std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
            return a.first != b.first ? a.first > b.first : a.second < b.second;
        });
        std::vector<std::string> candidates;
        for (auto& [at, id] : rows) candidates.push_back(std::move(id));
        const std::size_t take = std::min(kWalkStep, candidates.size());
        auto entries = read_cached(std::vector<std::string>(
            candidates.begin(), candidates.begin() + static_cast<std::ptrdiff_t>(take)));
        return std::pair(std::move(candidates), std::move(entries));
    });
}

inline void continue_walk(AppComponent& app) {
    auto& st = app.artifactsPane;
    if (st.pending.valid() || st.next >= st.candidates.size()) return;
    const std::size_t take = std::min(kWalkStep, st.candidates.size() - st.next);
    std::vector<std::string> ids(
        st.candidates.begin() + static_cast<std::ptrdiff_t>(st.next),
        st.candidates.begin() + static_cast<std::ptrdiff_t>(st.next + take));
    st.next += take;
    st.pendingFirst = false;
    st.pending = std::async(std::launch::async, [ids = std::move(ids)] {
        return std::pair(std::vector<std::string>{}, read_cached(ids));
    });
}

inline void poll_walk(AppComponent& app) {
    auto& st = app.artifactsPane;
    if (!st.pending.valid() ||
        st.pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
        return;
    auto [candidates, entries] = st.pending.get();
    if (st.epoch != api::disk_cache::epoch()) {
        st.walkStarted = false;  // another backend's rows don't land here
        st.candidates.clear();
        st.cached.clear();
        st.next = 0;
        return;
    }
    if (st.pendingFirst) {
        st.candidates = std::move(candidates);
        st.next = std::min(kWalkStep, st.candidates.size());
    }
    st.cached.insert(st.cached.end(), std::make_move_iterator(entries.begin()),
                     std::make_move_iterator(entries.end()));
}

}  // namespace artifacts_pane_detail

inline void render_artifacts_pane(UIContext<InputAction>& ctx, Entity& parent,
                                  AppComponent& app, float paneW, float paneH) {
    using namespace board_ui;
    namespace L = hanabi::artifact_library;
    namespace D = artifacts_pane_detail;
    auto& st = app.artifactsPane;
    D::poll_walk(app);
    const bool mac = Settings::get().get_artifacts_scope() == "mac";
    if (mac && !st.walkStarted) D::start_walk(app);
    const bool reading = st.pending.valid();

    const auto refused = D::refused_sessions(app);
    auto [held, heldSessions] = D::held_entries(app, refused);
    // A conversation a later catalog refused leaves the cached rows too.
    std::vector<L::Entry> cached;
    if (mac)
        for (const L::Entry& e : st.cached)
            if (!refused.count(e.session)) cached.push_back(e);
    const std::vector<L::Entry> all =
        mac ? L::merge(std::move(cached), held, heldSessions) : held;
    L::Filter filter;
    filter.query = st.query;
    filter.kinds = L::kinds_from(Settings::get().get_artifacts_kinds());
    filter.sort = L::sort_from(Settings::get().get_artifacts_sort());
    const std::vector<L::Entry> entries = L::apply(all, filter);
    const bool filtered = !filter.query.empty() || !filter.kinds.empty();

    Entity& wrap = pane(
        ctx, parent, 90, paneW, paneH, "Artifacts",
        entries.empty() ? ""
                        : std::to_string(entries.size()) +
                              (entries.size() == 1 ? " artifact" : " artifacts") +
                              (filtered && entries.size() != all.size()
                                   ? " of " + std::to_string(all.size())
                                   : ""),
        "artifacts_pane");
    const float bodyW = std::max(40.0f, paneW - 2.0f * kPad);

    // The field, then the controls that answer to it.
    auto search = div(ctx, mk(wrap, 2),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(paneW), pixels(38)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.left = pixels(kPad), .right = pixels(kPad)})
            .with_transparent_bg()
            .with_debug_name("artifacts_search_row"));
    div(ctx, mk(search.ent(), 1),
        ComponentConfig{}
            .with_label(" ")
            .with_size(ComponentSize{pixels(20), pixels(32)})
            .with_transparent_bg()
            .with_on_draw_fg([](RectangleType rc) {
                hanabi::icons::draw_at("search", rc.x + rc.width * 0.5f,
                                       rc.y + rc.height * 0.5f, 13.0f,
                                       theme::text_secondary());
            })
            .with_debug_name("artifacts_search_icon"));
    const float refreshW = bodyW >= 360.0f ? 84.0f : 0.0f;
    hanabi::ui::edged_text_input(
        ctx, mk(search.ent(), 2), st.query,
        hanabi::surface::field(std::max(40.0f, bodyW - 20.0f - refreshW -
                                                   (refreshW > 0.0f ? 8.0f : 0.0f)),
                               3),
        "artifacts_search", theme::type::INPUT,
        "Search titles, files, types and conversations");
    if (refreshW > 0.0f) {
        div(ctx, mk(search.ent(), 7),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(8), pixels(1)})
                .with_transparent_bg()
                .with_debug_name("artifacts_search_gap"));
        if (text_button(ctx, search.ent(), 3, "Refresh", refreshW,
                        "artifacts_refresh", false, !reading) &&
            mac)
            D::start_walk(app);
    }

    // Scope, kind chips and the sort door. They wrap under each other on a
    // narrow pane rather than running off it, and the height follows the
    // rows the wrap will make.
    struct Control {
        std::string label;
        float w;
        bool on;
        std::string dbg;
        int act;  // 0 open, 1 mac, 2..5 chips, 6 sort door
    };
    std::vector<Control> controls = {
        {"Open and recent", 126.0f, !mac, "artifacts_scope_open", 0},
        {"This Mac", 76.0f, mac, "artifacts_scope_mac", 1},
    };
    int chip = 2;
    for (L::Kind k : L::kChipKinds)
        controls.push_back({std::string(L::kind_name(k)),
                            k == L::Kind::Images ? 68.0f : 56.0f,
                            filter.kinds.count(k) > 0,
                            "artifacts_chip_" + std::string(L::kind_name(k)),
                            chip++});
    controls.push_back({"Sort: " + std::string(L::sort_name(filter.sort)), 118.0f,
                        st.sortOpen, "artifacts_sort", 6});
    float used = 0.0f;
    int controlRows = 1;
    for (const Control& c : controls) {
        if (used > 0.0f && used + 6.0f + c.w > bodyW) {
            ++controlRows;
            used = c.w;
        } else {
            used += (used > 0.0f ? 6.0f : 0.0f) + c.w;
        }
    }
    const float controlsH = 32.0f * static_cast<float>(controlRows);
    auto bar = div(ctx, mk(wrap, 3),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(paneW), pixels(controlsH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::Wrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.left = pixels(kPad), .right = pixels(kPad)})
            .with_transparent_bg()
            .with_debug_name("artifacts_controls"));
    int slot = 1;
    for (const Control& c : controls) {
        auto b = button(ctx, mk(bar.ent(), slot++),
            ComponentConfig{}
                .with_label(c.label)
                .with_size(ComponentSize{pixels(c.w), pixels(26)})
                .with_margin(Margin{.right = pixels(6), .bottom = pixels(4)})
                .with_custom_background(c.on ? theme::hover_over(theme::panel_bg())
                                             : theme::Color{0, 0, 0, 0})
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                .with_border(theme::hairline_on(theme::panel_bg()), pixels(1.0f))
                .with_custom_text_color(c.on ? theme::text_primary()
                                             : theme::text_secondary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_font_weight(c.on ? theme::type::EMPHASIS
                                       : theme::type::REGULAR)
                .with_alignment(TextAlignment::Center)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f)
                .with_debug_name(c.dbg));
        hanabi::a11y::set_name(b.ent(), c.label + (c.on ? ", selected" : ""));
        if (!b) continue;
        if (c.act == 0) Settings::get().set_artifacts_scope("open");
        else if (c.act == 1) Settings::get().set_artifacts_scope("mac");
        else if (c.act == 6) st.sortOpen = !st.sortOpen;
        else {
            std::set<L::Kind> kinds = filter.kinds;
            const L::Kind k = L::kChipKinds[static_cast<std::size_t>(c.act - 2)];
            if (!kinds.erase(k)) kinds.insert(k);
            Settings::get().set_artifacts_kinds(L::kinds_key(kinds));
        }
    }
    float sortH = 0.0f;
    if (st.sortOpen) {
        sortH = 32.0f;
        auto sorts = div(ctx, mk(wrap, 4),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(paneW), pixels(sortH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::Wrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.left = pixels(kPad), .right = pixels(kPad)})
                .with_transparent_bg()
                .with_debug_name("artifacts_sorts"));
        int at = 1;
        for (L::Sort s : {L::Sort::Newest, L::Sort::Oldest, L::Sort::Name,
                          L::Sort::Type, L::Sort::Session}) {
            const bool on = filter.sort == s;
            auto b = button(ctx, mk(sorts.ent(), at++),
                ComponentConfig{}
                    .with_label(std::string(L::sort_name(s)))
                    .with_size(ComponentSize{pixels(76), pixels(26)})
                    .with_margin(Margin{.right = pixels(6)})
                    .with_custom_background(on ? theme::hover_over(theme::panel_bg())
                                               : theme::Color{0, 0, 0, 0})
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                    .with_custom_text_color(on ? theme::text_primary()
                                               : theme::text_secondary())
                    .with_font_size(theme::type::CHROME_BODY)
                    .with_alignment(TextAlignment::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(6.0f)
                    .with_debug_name("artifacts_sort_" +
                                     std::string(L::sort_key(s))));
            if (b) {
                Settings::get().set_artifacts_sort(std::string(L::sort_key(s)));
                st.sortOpen = false;
            }
        }
    }

    constexpr float kFootH = 46.0f;
    const float bodyH =
        std::max(40.0f, paneH - kHeaderH - 38.0f - controlsH - sortH - kFootH);
    const std::size_t remaining =
        mac && st.candidates.size() > st.next ? st.candidates.size() - st.next : 0;
    if (entries.empty()) {
        if (reading && all.empty())
            note(ctx, wrap, 5, "Reading conversations on this Mac\xe2\x80\xa6",
                 paneW, "artifacts_reading");
        else if (filtered) {
            if (empty_state(ctx, wrap, 5, paneW, bodyH, "search", "Nothing matches",
                            "No artifact here matches that search and those "
                            "kinds. Clearing them brings the whole library back.",
                            "artifacts_no_matches", "Clear filters")) {
                st.query.clear();
                Settings::get().set_artifacts_kinds("");
            }
        } else if (!mac) {
            if (empty_state(ctx, wrap, 5, paneW, bodyH, "layers",
                            "No artifacts in open conversations",
                            "Files an agent shows you collect here. This Mac "
                            "also looks through the conversations it has cached.",
                            "artifacts_empty", "Look on this Mac"))
                Settings::get().set_artifacts_scope("mac");
        } else {
            empty_state(ctx, wrap, 5, paneW, bodyH, "layers",
                        "No artifacts on this Mac yet",
                        "Open a conversation where an agent showed a file, "
                        "and it will collect here with the rest.",
                        "artifacts_empty");
        }
    } else {
        Entity& scroll = scroller(ctx, wrap, 5, bodyW, bodyH, "artifacts_scroll",
                                  &st.scroll, 1);
        const int cols = std::clamp(static_cast<int>(bodyW / 248.0f), 1, 4);
        const float gap = 12.0f;
        const float cardW =
            (bodyW - gap * static_cast<float>(cols - 1)) / static_cast<float>(cols);
        constexpr float kCardH = 112.0f;
        const std::size_t rows =
            (entries.size() + static_cast<std::size_t>(cols) - 1) /
            static_cast<std::size_t>(cols);
        const Window w = window_for(scroll, rows, kCardH + gap, bodyH);
        spacer(ctx, scroll, 1, w.first, kCardH + gap, "artifacts_spacer_above");
        for (std::size_t row = w.first; row < w.last; ++row) {
            auto strip = div(ctx, mk(scroll, 100 + static_cast<int>(row - w.first)),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(bodyW), pixels(kCardH + gap)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_transparent_bg()
                    .with_debug_name("artifacts_row"));
            for (int col = 0; col < cols; ++col) {
                const std::size_t i =
                    row * static_cast<std::size_t>(cols) + static_cast<std::size_t>(col);
                if (i >= entries.size()) break;
                const L::Entry& e = entries[i];
                const std::string dbg = "artifact_card_" + e.session + "_" + e.ref.id;
                auto box = div(ctx, mk(strip.ent(), col + 1),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(cardW), pixels(kCardH)})
                        .with_margin(Margin{.right = pixels(col + 1 == cols ? 0.0f : gap)})
                        .with_flex_direction(FlexDirection::Column)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_padding(Padding{.top = pixels(10), .left = pixels(12),
                                              .bottom = pixels(10), .right = pixels(12)})
                        .with_custom_background(theme::surface())
                        .with_custom_hover_bg(theme::hover_over(theme::surface()))
                        .with_border(theme::hairline_on(theme::surface()),
                                     pixels(theme::stroke::kHairline))
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_corner_radius(theme::radius::kCard)
                        .with_debug_name(dbg));
                box.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
                    [](Entity&) {});
                // The tile is words, not a thumbnail: this client hasn't
                // read most of these bytes, and a card that fetched every
                // file to look busy would cost more than it says.
                auto head = div(ctx, mk(box.ent(), 1),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(cardW - 24.0f), pixels(30)})
                        .with_flex_direction(FlexDirection::Row)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_align_items(AlignItems::Center)
                        .with_transparent_bg()
                        .with_debug_name(dbg + "_head"));
                const std::string type = L::type_label(e.ref);
                div(ctx, mk(head.ent(), 1),
                    ComponentConfig{}
                        .with_label(type.empty() ? "FILE" : type)
                        .with_size(ComponentSize{pixels(52), pixels(28)})
                        .with_custom_background(theme::chrome::raised())
                        .with_custom_text_color(theme::text_secondary())
                        .with_font_size(theme::type::CAPTION)
                        .with_font_weight(theme::type::EMPHASIS)
                        .with_alignment(TextAlignment::Center)
                        .with_justify_content(JustifyContent::Center)
                        .with_align_items(AlignItems::Center)
                        .with_text_overflow(TextOverflow::Ellipsis)
                        .with_corner_radius(6.0f)
                        .with_debug_name(dbg + "_type"));
                const std::string age =
                    model::sidebar_age(e.at, capture_clock::inbox_now());
                if (!age.empty())
                    label(ctx, head.ent(), 2, age, cardW - 24.0f - 52.0f, 16.0f,
                          theme::text_faint(), theme::type::CAPTION, dbg + "_age",
                          TextAlignment::Right);
                label(ctx, box.ent(), 2, e.title, cardW - 24.0f, 22.0f,
                      theme::text_primary(), theme::type::HEADING, dbg + "_title",
                      TextAlignment::Left, true);
                label(ctx, box.ent(), 3,
                      e.conversation.empty() ? e.session : e.conversation,
                      cardW - 24.0f, 18.0f, theme::text_secondary(),
                      theme::type::CHROME_BODY, dbg + "_conversation");
                std::string detail = e.ref.file;
                if (e.ref.size_bytes > 0)
                    detail += (detail.empty() ? "" : "  \xc2\xb7  ") +
                              hanabi::artifact_models::byte_label(e.ref.size_bytes);
                if (e.ref.file_count > 1)
                    detail += "  \xc2\xb7  " + std::to_string(e.ref.file_count) + " files";
                if (!detail.empty())
                    label(ctx, box.ent(), 4, detail, cardW - 24.0f, 16.0f,
                          theme::text_faint(), theme::type::CAPTION, dbg + "_detail");
                hanabi::a11y::set_name(
                    box.ent(), e.title + ", " + e.conversation, hanabi::a11y::Role::Row);
                if (box.ent().get<afterhours::ui::HasClickListener>().down) {
                    companion_open::open(
                        app, e.session,
                        companion_container::artifact_payload(e.ref, e.title),
                        companion_container::Posture::Split,
                        companion_container::kSplitWidth);
                    app.requestOpenTab = e.session;
                    app.requestOpenTabKeep = true;
                    app.view = SmartView::Chat;
                }
            }
        }
        spacer(ctx, scroll, 2, rows - w.last, kCardH + gap, "artifacts_spacer_below");
    }

    // The scope, said where the cards are rather than in a doc nobody opens.
    auto foot = div(ctx, mk(wrap, 6),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(paneW), pixels(kFootH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.left = pixels(kPad), .right = pixels(kPad)})
            .with_transparent_bg()
            .with_debug_name("artifacts_foot"));
    const float buttonW = remaining > 0 || reading ? 196.0f : 0.0f;
    std::string scope;
    if (!mac)
        scope = "From the conversations open or read recently here.";
    else if (reading && st.candidates.empty())
        scope = "Looking through the conversations cached on this Mac\xe2\x80\xa6";
    else if (remaining > 0)
        scope = "Read " + std::to_string(st.next) + " of " +
                std::to_string(st.candidates.size()) +
                " cached conversations, newest first.";
    else if (st.candidates.empty())
        scope = "No conversations are cached on this Mac yet.";
    else
        scope = "Every cached conversation on this Mac. One nobody has read "
                "here isn't in this library.";
    label(ctx, foot.ent(), 1, scope, std::max(40.0f, bodyW - buttonW - 8.0f),
          32.0f, theme::text_faint(), theme::type::CAPTION, "artifacts_scope_note");
    if (buttonW > 0.0f) {
        div(ctx, mk(foot.ent(), 7),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(8), pixels(1)})
                .with_transparent_bg()
                .with_debug_name("artifacts_foot_gap"));
        if (text_button(ctx, foot.ent(), 2,
                        reading ? "Reading\xe2\x80\xa6" : "Look in older conversations",
                        buttonW, "artifacts_older", false, !reading))
            D::continue_walk(app);
    }
}

}  // namespace ecs
