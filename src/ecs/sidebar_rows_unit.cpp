// The sidebar's rows: saved views, folders, groups, search results
// and the chat row itself.
//
// Part of SidebarSystem, whose declarations and small helpers stay in
// sidebar_system.h. The class defined whole in that header was the
// second-slowest unit in the build; its large render methods are in three
// units now, grouped by what they draw.
#include "system_prelude.h"
#include "ui_imports.h"  // hanabi::ui::div, not the library's (check_div_routing.py)

#include "sidebar_system.h"

namespace ecs {

void SidebarSystem::render_saved_views_row(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, float panelW) {
    const int filters = filter_count(app);
    const float filterW = filters == 0 ? 32.0f : filters < 10 ? 52.0f : 60.0f;
    auto row = div(ctx, mk(parent, 220),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kSbSavedH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.top = pixels(5), .right = pixels(8),
                                  .bottom = pixels(5), .left = pixels(8)})
            .with_transparent_bg()
            .with_debug_name("sb_saved_row"));
    const theme::Color plate =
        theme::wash(theme::resolved().text_secondary, 0.10);
    const float dropW = std::max(64.0f, panelW - 16.0f - 6.0f - filterW);
    const auto* lit = app.savedViewId.empty()
                          ? nullptr
                          : Settings::get().saved_views().find(app.savedViewId);
    auto drop = div(ctx, mk(row.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(dropW), pixels(28)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.left = pixels(8), .right = pixels(6)})
            .with_custom_background(plate)
            .with_custom_hover_bg(theme::wash(theme::roles().tab_ink, 0.18))
            .with_border(theme::hairline_on(theme::chrome::sidebar()), pixels(1.0f))
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_corner_radius(8.0f)
            .with_debug_name("sb_saved_views"));
    hanabi::a11y::set_name(drop.ent(), "Saved views");
    drop.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    if (pointer_click(ctx, drop.ent())) {
        const auto rc = drop.ent().get<afterhours::ui::UIComponent>().rect();
        app.open_view_menu(kSavedMenuId, rc.x, rc.y + rc.height + 2.0f);
    }
    div(ctx, mk(drop.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(16), pixels(18)})
            .with_transparent_bg()
            .with_on_draw_fg([plate](RectangleType rect) {
                draw_sidebar_glyph("bookmark", rect, theme::attention_badge(), plate, 13.0f);
            })
            .with_debug_name("sb_saved_icon"));
    {
        ComponentConfig cfg = hanabi::ui::built_config(ComponentConfig{}
            .with_label(lit != nullptr ? lit->name : "Saved views")
            .with_size(ComponentSize{pixels(dropW - 16.0f - 18.0f - 14.0f), pixels(18)})
            .with_margin(Margin{.left = pixels(4)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::CHROME_BODY)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_debug_name("sb_saved_label"));
        if (lit != nullptr) cfg.with_font_weight(theme::type::EMPHASIS);
        div(ctx, mk(drop.ent(), 2), cfg);
    }
    div(ctx, mk(drop.ent(), 3),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(14), pixels(18)})
            .with_transparent_bg()
            .with_on_draw_fg([plate](RectangleType rect) {
                draw_sidebar_glyph("chevrons_updown", rect, theme::text_secondary(), plate, 12.0f);
            })
            .with_debug_name("sb_saved_chevrons"));
    spacer_x(ctx, row.ent(), 7, 6.0f);
    auto filt = div(ctx, mk(row.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(filterW), pixels(28)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::Center)
            .with_custom_background(plate)
            .with_custom_hover_bg(theme::wash(theme::roles().tab_ink, 0.18))
            .with_border(theme::hairline_on(theme::chrome::sidebar()), pixels(1.0f))
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_corner_radius(8.0f)
            .with_debug_name("sb_search_filter"));
    hanabi::a11y::set_name(filt.ent(), "Filter");
    filt.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    if (pointer_click(ctx, filt.ent())) {
        const auto rc = filt.ent().get<afterhours::ui::UIComponent>().rect();
        app.open_view_menu(kListMenuId, rc.x, rc.y + rc.height + 2.0f);
    }
    div(ctx, mk(filt.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(20), pixels(28)})
            .with_transparent_bg()
            .with_on_draw_fg([](RectangleType rc) {
                hanabi::icons::draw_at("sliders", rc.x + rc.width * 0.5f,
                                       rc.y + rc.height * 0.5f, 14.0f,
                                       theme::text_secondary());
            })
            .with_debug_name("sb_filter_icon"));
    if (filters > 0) {
        const std::string text = std::to_string(filters);
        // The pill prices its own digits. The sheet doesn't state this
        // count's size, so it stays at the caption it drew at; only the
        // face changes, and a mono pair is wider than the fixed 22 the
        // pill used to assume. The button around it keeps the widths
        // the sheet does state (32/52/60).
        const float pillW =
            std::max(16.0f, std::ceil(theme::text_px_mono(
                                text,
                                theme::type::mono_chrome_points(
                                    theme::type::CAPTION_PT),
                                theme::type::EMPHASIS)) +
                                8.0f);
        div(ctx, mk(filt.ent(), 2),
            ComponentConfig{}
                .with_label(text)
                .with_size(ComponentSize{pixels(pillW), pixels(16)})
                .with_custom_background(theme::accent_fill())
                .with_custom_text_color(theme::on_fill(theme::accent_fill()))
                .with_font("mono", theme::type::mono_chrome_points(
                                       theme::type::CAPTION_PT))
                .with_font_weight(theme::type::EMPHASIS)
                .with_alignment(TextAlignment::Center)
                .with_roundness(1.0f)
                .with_debug_name("sb_filter_count"));
    }
}

void SidebarSystem::render_catalog_failure(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, float panelW) {
    if (app.listError.empty()) return;
    spacer(ctx, parent, 229, 12.0f);
    auto card = div(ctx, mk(parent, 230),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(panelW - 16.0f), pixels(52.0f)})
            .with_margin(Margin{.left = pixels(8), .right = pixels(8)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.left = pixels(10), .right = pixels(8)})
            .with_custom_background(theme::over_opacity(
                theme::declared().danger, theme::chrome::sidebar(), 0.16))
            .with_border(theme::over_opacity(theme::declared().danger,
                                             theme::chrome::sidebar(), 0.40),
                         pixels(1.0f))
            .with_corner_radius(12.0f)
            .with_debug_name("sb_catalog_failure"));
    div(ctx, mk(card.ent(), 1),
        ComponentConfig{}
            .with_label("Couldn't load your conversations")
            .with_size(ComponentSize{pixels(panelW - 16.0f - 70.0f), pixels(36)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::CHROME_BODY)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_debug_name("sb_catalog_failure_text"));
    auto retry = button(ctx, mk(card.ent(), 2),
        ComponentConfig{}
            .with_label("Retry")
            .with_size(ComponentSize{pixels(52), pixels(24)})
            .with_transparent_bg()
            .with_custom_hover_bg(theme::row_hover_wash())
            .with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::CHROME_BODY)
            // A banner action, not a design button: body semibold.
            .with_font_weight(theme::type::EMPHASIS)
            .with_alignment(TextAlignment::Center)
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_corner_radius(6.0f)
            .with_debug_name("sb_catalog_retry"));
    if (retry) app.requestListRefresh = true;
}

void SidebarSystem::render_resize_handle(UIContext<InputAction>& ctx, Entity& uiRoot,
                          LayoutComponent& layout, AppComponent& app) {
    const auto& r = layout.sidebar;
    const float x = r.x + r.width - 5.0f;
    auto handle = button(ctx, mk(uiRoot, 995),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(5), pixels(r.height)})
            .with_absolute_position()
            .with_translate(x, r.y)
            .with_transparent_bg()
            .with_cursor(afterhours::ui::CursorType::ResizeH)
            .with_click_activation(ClickActivationMode::Press)
            .with_roundness(0.0f)
            .with_render_layer(9)
            .with_on_draw_fg([this](RectangleType rc) {
                if (!resizeArmed_) return;
                afterhours::draw_rectangle(
                    RectangleType{rc.x + 2.0f, rc.y, 1.0f, rc.height},
                    theme::accent());
            })
            .with_debug_name("sb_resize"));
    hanabi::a11y::set_name(handle.ent(), "Sidebar width");
    const bool on = ctx.mouse.pos.x >= x && ctx.mouse.pos.x <= x + 5.0f &&
                    ctx.mouse.pos.y >= r.y && ctx.mouse.pos.y <= r.y + r.height;
    if (ctx.mouse.just_pressed) resizeArmed_ = on;
    if (!ctx.mouse.left_down) resizeArmed_ = false;
    const auto set_width = [&](float wanted) {
        layout.sidebarWidth = std::clamp(wanted, 200.0f, 560.0f);
        const float target = LayoutSystem::expanded_sidebar_width(
            hanabi::viewport::width(), layout.sidebarWidth, app.groupCount);
        layout.sidebarAnimWidth = layout.sidebarAnimTarget = layout.sidebarAnimFrom = target;
        layout.sidebarAnimT = 1.0f;
        app.layoutDocument.sidebar.width = layout.sidebarWidth;
    };
    if (resizeArmed_ && ctx.mouse.left_down) set_width(ctx.mouse.pos.x - r.x);
    if (ctx.has_focus(handle.ent().id)) {
        const float step = hanabi::keys::shift_down() ? 64.0f : 16.0f;
        if (hanabi::keys::pressed(hanabi::keys::kLeft)) set_width(layout.sidebarWidth - step);
        if (hanabi::keys::pressed(hanabi::keys::kRight)) set_width(layout.sidebarWidth + step);
        if (hanabi::keys::pressed(hanabi::keys::kHome)) set_width(280.0f);
    }
}

bool SidebarSystem::render_draft_pill(
    UIContext<InputAction>& ctx, Entity& parent, int id,
    const model::sidebar_drafts::Entry& entry, AppComponent& app,
    const std::string& debugName) {
    auto pill = button(ctx, mk(parent, id),
        ComponentConfig{}
            .with_label("Draft")
            .with_size(ComponentSize{pixels(kDraftPillW - 6.0f), pixels(19)})
            .with_margin(Margin{.left = pixels(6)})
            .with_custom_background(theme::wash(theme::accent(), 0.18))
            .with_custom_hover_bg(theme::wash(theme::accent(), 0.30))
            .with_custom_text_color(theme::accent())
            .with_font_size(theme::type::LABEL)
            .with_alignment(TextAlignment::Center)
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Release)
            .with_corner_radius(9.5f)
            .with_debug_name(debugName));
    hanabi::a11y::set_name(pill.ent(), "Draft: " + entry.snippet);
    if (!pill) return false;
    float x = ctx.mouse.pos.x;
    float y = ctx.mouse.pos.y;
    if (pill.ent().has<afterhours::ui::UIComponent>()) {
        const RectangleType rc =
            afterhours::ui::detail::apply_ancestor_transform(
                pill.ent(),
                pill.ent().get<afterhours::ui::UIComponent>().rect());
        if (rc.width > 0.0f) {
            x = rc.x;
            y = rc.y + rc.height + 2.0f;
        }
    }
    open_draft_menu(app, entry, x, y);
    return true;
}

void SidebarSystem::render_draft_section(UIContext<InputAction>& ctx,
                                         Entity& parent, AppComponent& app,
                                         const std::string& shelf,
                                         const std::string& q, float panelW) {
    // Home only, and not under a query. A shelf like Blocked is an
    // answer about blocked work, and search semantics for unsent words
    // are a decision of their own; the pills and tallies still ride the
    // rows those lists do show.
    if (!q.empty() || (shelf != "home" && shelf != "spaces") ||
        drafts_.empty())
        return;
    const int base = folder_base("drafts");
    model::FolderState state;
    state.total = static_cast<int>(drafts_.size());
    const bool collapsed = render_group_header(
        ctx, parent, base, "Drafts", "drafts", state,
        theme::text_secondary(), app, q, panelW);
    listContentY_ += kSbSectionH;
    if (collapsed) {
        spacer(ctx, parent, base + 196, 4.0f);
        listContentY_ += 4.0f;
        return;
    }
    const int total = static_cast<int>(drafts_.size());
    const RowWindow win = row_window(parent, total, true, listContentY_);
    listContentY_ += static_cast<float>(total) * kRowHeight;
    listRowIndex_ += total;
    render_row_spacer(ctx, parent, base + kSpacerAboveIdOffset, win.above);
    int slot = 0;
    for (int index = win.first; index < win.last; ++index) {
        const auto& entry = drafts_[static_cast<std::size_t>(index)];
        std::string title = "New Conversation";
        if (!entry.kickoff() && !model::is_new_panel(entry.id)) {
            const auto* summary = app.find_summary(entry.id);
            title = summary != nullptr
                        ? std::string(display_title_view(summary->title))
                        : "Thread no longer listed";
        }
        const std::string suffix =
            entry.kickoff() ? entry.id + "_" + std::to_string(entry.pane)
                            : entry.id;
        auto row = div(ctx, mk(parent, base + 1 + (++slot)),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(panelW - 4.0f),
                                         pixels(kRowHeight)})
                .with_margin(Margin{.right = pixels(4)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.right = pixels(4),
                                      .left = pixels(12)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::row_hover_wash())
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Release)
                .with_corner_radius(6.0f)
                .with_debug_name("draft_row_" + suffix));
        hanabi::a11y::set_name(row.ent(), title + ", draft: " + entry.snippet,
                               hanabi::a11y::Role::Row);
        row.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        const bool rowClicked = pointer_click(ctx, row.ent());
        const float inner = panelW - 20.0f;
        // The words come first here, because they're what the reader
        // is looking for; the thread they belong to follows in muted
        // ink. A new conversation has no title worth the room.
        const bool unnamed = entry.kickoff() || model::is_new_panel(entry.id);
        const std::string primary = entry.snippet;
        const std::string secondary = unnamed ? std::string() : title;
        const float titleW =
            unnamed ? inner - kDraftPillW - kGlyphW - 1.0f
                    : std::clamp(inner * 0.56f, 84.0f, 152.0f);
        const float snippetW =
            std::max(0.0f, inner - titleW - kDraftPillW - kGlyphW - 1.0f);
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(kGlyphW), pixels(20)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([](RectangleType rc) {
                    afterhours::draw_ring_segment(
                        rc.x + rc.width * 0.5f, rc.y + rc.height * 0.5f,
                        hanabi::viewport::px(3.0f),
                        hanabi::viewport::px(5.0f), 0.0f, 360.0f, 28,
                        theme::accent());
                })
                .with_debug_name("draft_row_mark"));
        div(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label(fit_to_width(primary, theme::type::LIST_ROW,
                                         titleW - kAhTextInset))
                .with_size(ComponentSize{pixels(titleW), pixels(18)})
                .with_margin(Margin{.left = pixels(1)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::LIST_ROW)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("draft_row_title"));
        if (!secondary.empty()) div(ctx, mk(row.ent(), 3),
            ComponentConfig{}
                .with_label(fit_to_width(secondary, theme::type::LIST_ROW,
                                         snippetW - kAhTextInset))
                .with_size(ComponentSize{pixels(snippetW), pixels(18)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::LIST_ROW)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("draft_row_snippet"));
        const bool pillClicked = render_draft_pill(
            ctx, row.ent(), 4, entry, app, "draft_row_pill_" + suffix);
        if (right_pressed_in(ctx, app, row.ent()))
            open_draft_menu(app, entry, ctx.mouse.pos.x, ctx.mouse.pos.y);
        else if (rowClicked && !pillClicked)
            open_draft(app, entry);
    }
    render_row_spacer(ctx, parent, base + kSpacerBelowIdOffset, win.below);
    spacer(ctx, parent, base + 196, 4.0f);
    listContentY_ += 4.0f;
}

int SidebarSystem::render_chat_sections(UIContext<InputAction>& ctx,
                                        Entity& parent, AppComponent& app,
                                        const std::string& q, float panelW) {
    if (!listCarved_) return 0;
    int shown = 0;
    for (const auto& section : buckets_.sections()) {
        if (!model::is_chat_section(section.key)) continue;
        const std::string name = section.title.empty()
                                     ? section_display_name(app, section.key)
                                     : section.title;
        shown += render_folder(ctx, parent, folder_base(section.key), name,
                               section.key, section.members, app, q, panelW,
                               section.archived, true, section.headerless,
                               section.page > 0 ? section.page : kBucketCap,
                               &section, SectionPlacement::Band);
    }
    return shown;
}

int SidebarSystem::render_folder(UIContext<InputAction>& ctx, Entity& parent, int base,
                  const std::string& name, const std::string& key,
                  const std::vector<const api::SessionSummary*>& collected,
                  AppComponent& app, const std::string& q, float panelW,
                  bool archivedStyle, bool catchAll,
                  bool headerless, int cap,
                  const model::ListSection* section,
                  SectionPlacement placement) {
    (void)catchAll;
    const bool band = placement == SectionPlacement::Band;
    std::vector<const api::SessionSummary*>& members = members_;
    members.assign(collected.begin(), collected.end());
    sectionTotalBefore_ = section != nullptr ? section->totalBeforeQuery : -1;
    model::FolderState folderState = model::folder_state(
        members, 0, model::catalog_read(app.liveListSeen, app.listError));
    const int total =
        section != nullptr ? section->size() : static_cast<int>(members.size());
    folderState.total = total;
    rowsMatched_ += total;
    if (members.empty()) {
        {
            bool collapsed = false;
            if (!headerless) {
                collapsed = render_group_header(
                    ctx, parent, base, name, key, folderState,
                    theme::text_secondary(), app, q, panelW);
                if (!band) listContentY_ += kSbSectionH;
            }
            if (!collapsed && section != nullptr && !section->emptyNote.empty()) {
                div(ctx, mk(parent, base + 195),
                    ComponentConfig{}
                        .with_label(section->emptyNote)
                        .with_size(ComponentSize{pixels(panelW - 16.0f), pixels(36)})
                        .with_margin(Margin{.left = pixels(8), .top = pixels(0)})
                                                    .with_transparent_bg()
                        .with_custom_text_color(theme::text_secondary())
                        .with_font_size(theme::type::CHROME_BODY)
                        .with_alignment(TextAlignment::Left)
                        // Wrap, don't ellipsize: the box already reserves
                        // two lines, and "Archive a thread from i..."
                        // was the differential harness's step 03.
                        .with_text_overflow(TextOverflow::Wrap)
                        .with_debug_name("sb_empty_note"));
                if (!band) listContentY_ += 36.0f;
            }
        }
        if (band) spacer(ctx, parent, base + 194, 4.0f);
        return 0;
    }
    // Archived pages fifty at a time; ordinary sections are whole.
    int limit = static_cast<int>(members.size());
    if (cap < total) {
        const int pages = std::max(1, sectionPages_[key]);
        limit =
            std::min({total, cap * pages, static_cast<int>(members.size())});
    }
    // The carve already ordered the section. A hand-arranged prefix
    // still wins inside it, and nothing re-sorts (or holds rows
    // against activity) here. A provider's main chat is the one
    // exception: a drag can order everything under it, but the band
    // always opens with the main chat (sidebar_buckets.h).
    if (q.empty())
        if (auto it = app.rowOrder.find(key); it != app.rowOrder.end()) {
            model::apply_row_order(members, it->second);
            if (model::is_chat_section(key)) model::lift_main_chat(members);
        }
    const VisibleKey vk{key, buckets_.rebuilds(), app.subagentCatalogRevision,
                        app.expandedRevision, app.rowOrderRevision, limit,
                        total, q, 0, Settings::get().get_sort_order(),
                        app.createdAtRevision};
    VisibleCache& vc = visibleByFolder_[key];
    if (!(vk == vc.key)) {
        // A child already drawn as a hit is not repeated under its
        // parent, and unfiltered children never ride a search.
        model::flatten_visible(members, limit, childIndex_,
                               q.empty() ? app.expandedParents
                                         : std::vector<std::string>{},
                               vc.rows);
        vc.key = vk;
    }
    visible_ = &vc.rows;
    if (band) {
        // The header stays put and the rows scroll under it, so it can't
        // live inside their scroller. Widget ids keep the section's own
        // block: the header at base, the scroller at base+196 (the list's
        // separator slot, unused here) and the band's trailing space at
        // base+194, with the rows inside the scroller as usual.
        const bool collapsed = render_group_header(
            ctx, parent, base, name, key, folderState,
            theme::text_secondary(), app, q, panelW);
        if (collapsed) {
            spacer(ctx, parent, base + 194, 4.0f);
            return total;
        }
        const auto provider = api::chat_provider::provider_of_section(key);
        auto scroll = div(ctx, mk(parent, base + 196),
            preset::ScrollPanel()
                .with_size(ComponentSize{percent(1.0f),
                                         pixels(band_rows_h(members.size()))})
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_debug_name("sb_chat_scroll_" +
                                 (provider ? *provider : key)));
        hanabi::apply_scroll_prefs(scroll.ent());
        // The band keeps its bar up while it scrolls, unlike the main
        // list below, which only draws one under the pointer. That
        // standing bar has to own its strip: its thickness is pinned
        // instead of growing with the window, and the rows narrow by
        // the same amount, so the age column never sits under the
        // thumb. A section that fits keeps the full width.
        const bool scrolling = vc.rows.size() > 8;
        if (scroll.ent().has<afterhours::ui::HasScrollView>()) {
            auto& view = scroll.ent().get<afterhours::ui::HasScrollView>();
            view.show_scrollbar = scrolling;
            view.scrollbar_thickness = pixels(kSbBandScrollbarW);
        }
        // Headerless here only means the header above already drew it.
        const int shown = render_group(
            ctx, scroll.ent(), base, name, key, members, app, q,
            scrolling ? panelW - kSbBandScrollbarGutter : panelW,
            archivedStyle, true, cap, limit,
            row_window(scroll.ent(), static_cast<int>(vc.rows.size()),
                       q.empty()),
            folderState, placement);
        spacer(ctx, parent, base + 194, 4.0f);
        return shown;
    }
    const float rowsTop = listContentY_ + (headerless ? 0.0f : kSbSectionH);
    return render_group(ctx, parent, base, name, key, members, app, q,
                        panelW, archivedStyle, headerless, cap, limit,
                        row_window(parent, static_cast<int>(vc.rows.size()),
                                   q.empty(), rowsTop),
                        folderState);
}

bool SidebarSystem::render_group_header(UIContext<InputAction>& ctx, Entity& parent,
                         int base, const std::string& name,
                         const std::string& key,
                         const model::FolderState& folderState,
                         theme::Color headColor, AppComponent& app,
                         const std::string& q, float panelW) {
    bool collapsed = app.collapsedFolders.count(key) > 0;
    // A live search draws sections unfolded without touching the
    // stored fold.
    if (!q.empty()) collapsed = false;
    // One row by the same template as a thread row, on a 5% band. The
    // count sits beside the name the way the reference spells it --
    // "NEEDS YOU (2)" -- rather than in a right-aligned column with a
    // second, competing claim about what needs you.
    const theme::Color band = theme::wash(theme::roles().tab_ink, 0.05);
    auto head = div(ctx, mk(parent, base),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kSbSectionH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.right = pixels(8), .left = pixels(8)})
            .with_custom_background(band)
            .with_custom_hover_bg(theme::wash(theme::roles().tab_ink, 0.13))
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_roundness(0.0f)
            .with_debug_name("folder_head_" + name));
    head.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    if (model::is_space_section(key) && right_pressed_in(ctx, app, head.ent()))
        app.open_view_menu(std::string(kSpaceMenuPrefix) + key.substr(6), ctx.mouse.pos.x,
                           ctx.mouse.pos.y);
    if (model::is_web_folder_section(key) && right_pressed_in(ctx, app, head.ent()))
        app.open_view_menu(std::string(kFolderMenuPrefix) + key.substr(7), ctx.mouse.pos.x,
                           ctx.mouse.pos.y);
    // A configured provider's header carries the + that starts a chat
    // with it. The press that lands on the + isn't a press on the fold,
    // so the fold asks where the pointer is before it believes the head.
    const auto chatProvider = api::chat_provider::provider_of_section(key);
    const bool canStartChat =
        chatProvider &&
        app.backendSettings.chat_provider(*chatProvider) != nullptr;
    bool overNewChat = false;
    if (canStartChat && head.ent().has<afterhours::ui::UIComponent>()) {
        const RectangleType rr =
            head.ent().get<afterhours::ui::UIComponent>().rect();
        overNewChat =
            ctx.mouse.pos.x > rr.x + rr.width - hanabi::viewport::px(38.0f);
    }
    if (q.empty() && !overNewChat &&
        head.ent().get<afterhours::ui::HasClickListener>().down) {
        if (app.collapsedFolders.count(key))
            app.collapsedFolders.erase(key);
        else
            app.collapsedFolders.insert(key);
        app.foldAllFolders = false;
        Settings::get().set_collapsed_sections(std::vector<std::string>(
            app.collapsedFolders.begin(), app.collapsedFolders.end()));
        collapsed = app.collapsedFolders.count(key) > 0;
    }
    div(ctx, mk(head.ent(), 1),
        ComponentConfig{}

            .with_size(ComponentSize{pixels(16), pixels(18)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_on_draw_fg([collapsed, headColor](RectangleType rect) {
                draw_chevron(rect, collapsed, headColor);
            })
            .with_debug_name("folder_chevron"));
    float used = 16.0f + 6.0f;
    if (model::is_web_folder_section(key)) {
        // One of eight colours by the folder id's FNV-1a hash, so a
        // folder keeps its colour without anyone choosing one.
        std::uint32_t hash = 2166136261u;
        for (unsigned char c : key.substr(7)) {
            hash ^= c;
            hash *= 16777619u;
        }
        static constexpr theme::Color kSwatches[8] = {
            {105, 184, 230, 255}, {185, 154, 235, 255}, {63, 191, 127, 255},
            {252, 108, 5, 255},   {241, 78, 83, 255},   {240, 201, 90, 255},
            {90, 200, 200, 255},  {230, 130, 180, 255}};
        const theme::Color swatch = kSwatches[hash % 8];
        div(ctx, mk(head.ent(), 3),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(8), pixels(8)})
                .with_margin(Margin{.left = pixels(6)})
                .with_custom_background(swatch)
                .with_corner_radius(2.0f)
                .with_debug_name("folder_swatch"));
        used += 14.0f;
    }
    const std::string title = fmtutil::to_upper(name);
    const std::string total = std::to_string(folderState.total);
    const std::string before = sectionTotalBefore_ >= 0
                                   ? std::to_string(sectionTotalBefore_)
                                   : std::string();
    const float titleW = std::max(
        16.0f, panelW - 16.0f - used - (canStartChat ? 26.0f : 0.0f));
    auto titleRow = div(ctx, mk(head.ent(), 4),
        count_row(titleW, 18.0f)
            .with_margin(Margin{.left = pixels(6)})
            .with_debug_name("folder_name"));
    // The drafts in this section, beside its own tally. A collapsed
    // section still says unsent work is inside it, which is the part a
    // row pill can't do. The Drafts section itself needs no second
    // count: its tally already is one.
    const auto draftIt = sectionDrafts_.find(key);
    const std::string draftWords =
        key == "drafts" || draftIt == sectionDrafts_.end()
            ? std::string()
            : model::sidebar_drafts::count_words(draftIt->second);
    const std::string tally =
        " (" + total + (before.empty() ? "" : " of " + before) + draftWords + ")";
    hanabi::a11y::set_name(titleRow.ent(), title + tally,
                           hanabi::a11y::Role::Heading);
    render_section_title(ctx, titleRow.ent(), title, tally, titleW, 18.0f,
                         headColor);
    if (canStartChat) {
        auto start = button(ctx, mk(head.ent(), 5),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(22), pixels(22)})
                .with_margin(Margin{.left = pixels(4)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::row_hover_wash())
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f)
                .with_on_draw_fg([headColor](RectangleType rect) {
                    hanabi::icons::draw_at(
                        "plus", rect.x + rect.width * 0.5f,
                        rect.y + rect.height * 0.5f, 13.0f, headColor);
                })
                .with_debug_name("sb_chat_new_" + *chatProvider));
        hanabi::a11y::set_name(start.ent(), "New chat with " + name);
        if (start) {
            app.requestNewChatProvider = *chatProvider;
            // A chat starting in a folded section unfolds it, or the row
            // the reader just asked for wouldn't be anywhere they can
            // see it.
            if (app.collapsedFolders.erase(key) != 0) {
                collapsed = false;
                Settings::get().set_collapsed_sections(std::vector<std::string>(
                    app.collapsedFolders.begin(), app.collapsedFolders.end()));
            }
        }
    }
    return collapsed;
}

int SidebarSystem::render_group(UIContext<InputAction>& ctx, Entity& parent, int base,
                 const std::string& name, const std::string& key,
                 const std::vector<const api::SessionSummary*>& members,
                 AppComponent& app, const std::string& q, float panelW,
                 bool archived, bool headerless, int, int limit,
                 const RowWindow& win, const model::FolderState& folderState,
                 SectionPlacement placement) {
    if (members.empty()) return 0;
    const bool band = placement == SectionPlacement::Band;
    // Headerless: unfoldered sessions render as a plain flat list with NO
    // folder header (per the owner: "only keep the real folders" — no invented
    // "Recent" folder). Still capped with a "show more" so it can't dump a
    // 200-row wall.
    if (!headerless) {
        theme::Color headColor =
            archived ? theme::text_faint() : theme::text_secondary();
        bool collapsed = render_group_header(
            ctx, parent, base, name, key, folderState, headColor, app, q,
            panelW);
        listContentY_ += kSbSectionH;
        if (collapsed) {
            listRowIndex_ += static_cast<int>(visible_->size());
            return folderState.total;
        }
    }

    const int total = folderState.total;
    rowsRendered_ += win.last - win.first;
    if (!band) {
        if (win.last > win.first && !auditFirstSet_) {
            rowsFirst_ = listRowIndex_ + win.first;
            auditFirstSet_ = true;
        }
        const int sectionRows = static_cast<int>(visible_->size());
        listContentY_ += static_cast<float>(sectionRows) * kRowHeight;
        listRowIndex_ += sectionRows;
    }

    int i = 0;
    // ---- drag-to-reorder over the RENDERED band ----------------------
    // The rows below are contiguous and all kRowHeight tall, so one y (the
    // first row's) plus the count is the whole geometry the gesture needs:
    // the drop slot is a subtraction, not a hit test per row. That is what
    // keeps a drag the same cost in a folder holding thousands of rows as
    // in one holding ten — nothing off-screen is consulted, because nothing
    // off-screen is rendered.
    auto& drag = app.rowDrag;
    const bool dragIsHere = drag.live && drag.folderKey == key;
    float bandY = 0.0f;
    bool haveBand = false;
    std::vector<std::string> renderedIds;
    renderedIds.reserve(static_cast<size_t>(win.last - win.first));

    render_row_spacer(ctx, parent, base + kSpacerAboveIdOffset, win.above);

    int lastVisual = win.first;
    for (int idx = win.first; idx < win.last; ++idx) {
        const model::VisibleRow& vr = (*visible_)[static_cast<size_t>(idx)];
        const auto* s = vr.s;
        lastVisual = idx + 1;
        // The DRAG slot is the row's place in the list; the widget ID is
        // its place in the WINDOW. They have to be different numbers. A
        // reorder records where a row sits among its peers, so it needs
        // the absolute index -- but an id derived from that index would
        // mint a fresh entity for every row scrolled past and never retire
        // one (the retirement gap upstream closed in 2393fe3), which is
        // the leak this change exists to avoid, dressed
        // up as a fix. Keying on the window slot means the same handful of
        // entities are re-used as the list moves under them, which is what
        // an immediate-mode row is.
        const int slot = idx;
        const int rowId = base + 1 + (++i);
        if (vr.child) {
            // A child is a full row, indented so its glyph sits under
            // the parent's title; never a folder member, never a drop
            // target, never a drag source.
            auto wrap = div(ctx, mk(parent, rowId),
                ComponentConfig{}
                    .with_size(ComponentSize{percent(1.0f), pixels(kRowHeight)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)

                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name("child_row_wrap"));
            const afterhours::EntityID childEnt = render_chat_row(
                ctx, wrap.ent(), 1, *s, app, archived, panelW, key);
            if (!haveBand) {
                auto opt = EntityHelper::getEntityForID(childEnt);
                if (opt.valid() && opt->has<afterhours::ui::UIComponent>()) {
                    bandY = opt->get<afterhours::ui::UIComponent>().rect().y;
                    haveBand = true;
                }
            }
            (void)slot;
            continue;
        }
        // While searching, a row carries the line it matched on, with the
        // matched words lit. Without it the list says WHICH threads
        // matched and never WHY, which for a content match is the whole
        // answer. The row and its snippet go inside one wrapper so the
        // snippet needs no id range of its own (the row ids are already
        // dense, and a second series would collide with a long result
        // list).
        snippet_for(*s, app, q, snippetScratch_);
        afterhours::EntityID rowEnt;
        if (snippetScratch_.empty()) {
            rowEnt = render_chat_row(ctx, parent, rowId, *s, app, archived,
                                     panelW, key);
        } else {
            auto wrap = div(ctx, mk(parent, rowId),
                ComponentConfig{}
                    .with_size(ComponentSize{percent(1.0f),
                                             pixels(kRowHeight + kSnippetH)})
                    .with_flex_direction(FlexDirection::Column)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name("sb_result"));
            rowEnt = render_chat_row(ctx, wrap.ent(), 1, *s, app, archived,
                                     panelW);
            render_snippet(ctx, wrap.ent(), snippetScratch_, q, panelW);
        }
        renderedIds.push_back(s->id);
        if (!haveBand) {
            auto opt = EntityHelper::getEntityForID(rowEnt);
            if (opt.valid() &&
                opt->has<afterhours::ui::UIComponent>()) {
                bandY = opt->get<afterhours::ui::UIComponent>().rect().y;
                haveBand = true;
            }
        }
        // A row is being HELD when it owns `active` with the button down —
        // afterhours keeps active on the pressed element once the cursor
        // leaves it, which is exactly what a drag needs. Rows past the
        // pinned-prefix cap are not draggable: their new place could not be
        // recorded, and a gesture that silently does nothing is worse than
        // one that never starts.
        if (ctx.mouse.left_down && ctx.is_active(rowEnt) &&
            static_cast<size_t>(slot) < model::kRowOrderMax) {
            if (drag.sessionId != s->id) {
                drag = AppComponent::RowDrag{};
                drag.sessionId = s->id;
                drag.folderKey = key;
                // PARENT space, not the visible sequence: a reorder
                // moves the row among its peers, and the children
                // above it on screen are not peers.
                drag.fromIndex = static_cast<size_t>(vr.parentIndex);
                (void)slot;
            }
            // afterhours has already decided this press moved far enough to
            // stop being a click (MousePointerState::press_moved), and it
            // withholds the row's click on the same test — so a drag never
            // also opens the thread and nothing here has to suppress it.
            if (ctx.mouse.press_moved) drag.live = true;
        }
    }

    render_row_spacer(ctx, parent, base + kSpacerBelowIdOffset, win.below);

    if (drag.folderKey == key && !drag.sessionId.empty() && haveBand &&
        !renderedIds.empty()) {
        // The gap under the pointer is a VISUAL gap (children are rows
        // on screen); the folder is reordered by PARENTS only, so the
        // visual gap maps to a parent index -- a gap inside a parent's
        // open children lands after that parent -- and the line is
        // drawn at the visual gap.
        drag.visibleIds = renderedIds;
        const int visualGap = static_cast<int>(model::compute_row_drop_index(
            ctx.mouse.pos.y, bandY, kRowHeight,
            static_cast<std::size_t>(lastVisual - win.first)));
        const std::vector<model::VisibleRow> window(
            visible_->begin() + win.first, visible_->begin() + lastVisual);
        drag.dropIndex = static_cast<decltype(drag.dropIndex)>(
            model::parent_drop_index(window, visualGap));
        // The line sits on the leading edge of the slot being dropped into,
        // which is where the row will actually come to rest.
        drag.lineY = bandY + kRowHeight * static_cast<float>(visualGap);
        if (band && parent.has<afterhours::ui::UIComponent>()) {
            const RectangleType clip =
                parent.get<afterhours::ui::UIComponent>().rect();
            dragClipTop_ = clip.y;
            dragClipH_ = clip.height;
        }
    }

    // Drop. The manual order is sidebar-owned state (not the shared
    // sessions vector), so it is applied right here rather than parked as a
    // request: the geometry that decided the slot is only in hand now.
    if (ctx.mouse.just_released && dragIsHere && !drag.visibleIds.empty()) {
        auto next = model::reorder_rows(drag.visibleIds, drag.sessionId,
                                        drag.dropIndex);
        app.rowOrder[key] = next;
        ++app.rowOrderRevision;
        if (key == "pinned") app.note_pin_arrangement(next);
        Settings::get().set_row_order(key, std::move(next));
        drag = AppComponent::RowDrag{};
    }

    // "Show N more…" expander (only when capped). Clicking adds the more-
    // key so the next frame renders every row. Placed at the TOP of the
    // slot's id range (base + kMoreRowIdOffset) so it never collides with a
    // body row id (base + 1 .. base + total).
    if (limit < total) {
        const int hidden = total - limit;
        if (!band) listContentY_ += kRowHeight;
        const std::string hiddenText = std::to_string(hidden);
        auto more = div(ctx, mk(parent, base + kMoreRowIdOffset),
            ComponentConfig{}
                .with_size(ComponentSize{
                    percent(1.0f),
                    pixels(kRowHeight)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                // Align the "Show N more" label with the thread-row
                // TITLE text above it, not the row's left edge. A thread
                // row's title begins after the row left inset (22px) PLUS
                // its leading status-glyph slot (kGlyphW = 12px), so its
                // text starts at 34px. The old 22px here left the label
                // flush under the glyph column instead of under the titles;
                // matching 22 + kGlyphW lands "Show N more…" directly under
                // the thread titles so it reads as part of the same list.
                // The label this replaces drew five points in from its
                // own box, whatever its padding said, so the runs keep
                // that inset on top of the alignment above.
                .with_padding(Padding{.top = pixels(2), .right = pixels(8),
                                      .bottom = pixels(2),
                                      .left = pixels(kRowLeftInset + kGlyphW +
                                                     kRowTitlePad +
                                                     kAhTextInset)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::row_hover_wash())
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_roundness(0.3f)
                .with_debug_name("sb_show_more"));
        hanabi::a11y::set_name(more.ent(), "Show " + hiddenText + " more");
        numeric_text::render(ctx, more.ent(),
                             "Show " + hiddenText + " more",
                             kRowHeight - 4.0f, theme::text_faint(),
                             theme::type::CHROME_BODY_PT);
        more.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
            [](Entity&) {});
        if (more.ent().get<afterhours::ui::HasClickListener>().down)
            sectionPages_[key] = std::max(1, sectionPages_[key]) + 1;
    }
    return total;
}


}  // namespace ecs
