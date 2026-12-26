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
    hanabi::a11y::set_name(
        titleRow.ent(),
        title + " (" + total + (before.empty() ? "" : " of " + before) + ")",
        hanabi::a11y::Role::Heading);
    render_section_title(
        ctx, titleRow.ent(), title,
        " (" + total + (before.empty() ? "" : " of " + before) + ")",
        titleW, 18.0f, headColor);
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

void SidebarSystem::render_search_notes(UIContext<InputAction>& ctx, Entity& parent,
                         AppComponent& app, float panelW) {
    const auto& parsed = buckets_.parsed_query();
    int at = 910;
    const auto line = [&](const std::string& text, theme::Color ink,
                          const char* dbg) {
        if (text.empty()) return;
        div(ctx, mk(parent, at++),
            ComponentConfig{}
                .with_label(text)
                .with_size(ComponentSize{pixels(panelW - 16.0f), pixels(28)})
                .with_margin(Margin{.left = pixels(8)})
                .with_transparent_bg()
                .with_custom_text_color(ink)
                .with_font_size(theme::type::CAPTION)
                .with_alignment(TextAlignment::Left)
                // The coverage note exists to admit what wasn't read;
                // ellipsizing it to "...conversations - othe..." threw
                // away exactly that admission (differential step 05).
                .with_text_overflow(TextOverflow::Wrap)
                .with_roundness(0.0f)
                .with_debug_name(dbg));
        listContentY_ += 28.0f;
    };
    line(parsed.ignored_line(), theme::attention_badge(), "sb_search_ignored");
    line(!app.searchIndexingLine.empty()
             ? app.searchIndexingLine
             : app.searchIndex.coverage_line(app.catalog_size()),
         theme::text_faint(), "sb_search_coverage");
    if (!buckets_.sections().empty() || !app.searchDrawnIds.empty()) {
        // The match count is a tally, so its digits take the code face.
        // The coverage and ignored lines above stay as they are: they're
        // sentences that wrap, built somewhere else, and splitting a
        // number out of one would stop it wrapping.
        const std::string count = std::to_string(app.searchDrawnIds.size());
        std::string words = app.searchDrawnIds.size() == 1 ? " match" : " matches";
        if (!parsed.filters.empty()) words += " \xc2\xb7 Clear filters";
        auto summary = div(ctx, mk(parent, at++),
            count_row(std::max(16.0f, panelW - 16.0f), 28.0f)
                .with_margin(Margin{.left = pixels(8)})
                .with_debug_name("sb_search_summary"));
        hanabi::a11y::set_name(summary.ent(), count + words,
                               hanabi::a11y::Role::None);
        numeric_text::render(ctx, summary.ent(), count + words, 28.0f,
                             theme::text_faint(), theme::type::CAPTION_PT);
        listContentY_ += 28.0f;
    }
}

int SidebarSystem::render_settings_matches(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, float panelW) {
    if (!Settings::get().get_search_include_settings()) return 0;
    const auto& parsed = buckets_.parsed_query();
    if (parsed.text.empty()) return 0;
    namespace cat = hanabi::settings_catalog;
    int shown = 0;
    for (const cat::Hit& hit : cat::search(parsed.text)) {
        if (hit.row == nullptr || shown >= 5) continue;
        const std::string label = std::string(hit.title()) + "  \xc2\xb7  Settings \xe2\x80\xba " +
                                  cat::pane_info(hit.pane()).label;
        auto row = button(
            ctx, mk(parent, 920 + shown),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(panelW - 16.0f), pixels(28)})
                .with_margin(Margin{.left = pixels(8)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::row_hover_wash())
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Left)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f)
                .with_debug_name("sb_settings_match_" + std::to_string(shown)));
        listContentY_ += 28.0f;
        if (row) {
            app.settingsPane = cat::pane_info(hit.pane()).slug;
            Settings::get().set_settings_pane(app.settingsPane);
            app.settingsRevealRow = hit.id();
            app.settingsRevealFrames = 90;
            app.requestOpenTab =
                model::surface_tab_id(model::Surface::Settings);
            app.requestOpenTabKeep = true;
        }
        ++shown;
    }
    return shown;
}

void SidebarSystem::drive_search_keyboard(UIContext<InputAction>& ctx, AppComponent& app) {
    if (!app.searchFieldFocused) return;
    const bool closed = app.searchSuggestionsClosedFor == app.searchQuery;
    const auto list = closed ? hanabi::search::SuggestionList{}
                             : current_suggestions(app);
    if (app.escape == EscapeIntent::SidebarSearch) {
        if (!list.rows.empty()) {
            app.searchSuggestionsClosedFor = app.searchQuery;
            app.searchSuggestionIndex = -1;
        } else if (!app.searchQuery.empty()) {
            app.searchQuery.clear();
            app.searchCursorId.clear();
            // Or the empty query's suggestions reopen and eat the
            // press that was meant to blur.
            app.searchSuggestionsClosedFor = app.searchQuery;
        } else {
            // FAKE, not ROOT: ROOT lets try_to_grab hand the caret
            // straight back to this field.
            ctx.set_focus(ctx.FAKE);
            app.searchFieldFocused = false;
        }
        return;
    }
    if (app.arrow == ArrowIntent::SidebarSearch) {
        if (!list.rows.empty()) {
            const int n = static_cast<int>(list.rows.size());
            if (app.searchSuggestionIndex < 0)
                app.searchSuggestionIndex = app.arrowDelta > 0 ? 0 : n - 1;
            else
                app.searchSuggestionIndex = std::clamp(
                    app.searchSuggestionIndex + app.arrowDelta, 0, n - 1);
        } else if (!app.searchDrawnIds.empty()) {
            const auto it = std::find(app.searchDrawnIds.begin(),
                                      app.searchDrawnIds.end(),
                                      app.searchCursorId);
            if (it == app.searchDrawnIds.end())
                app.searchCursorId = app.arrowDelta > 0
                                         ? app.searchDrawnIds.front()
                                         : app.searchDrawnIds.back();
            else {
                const long at = std::clamp<long>(
                    static_cast<long>(it - app.searchDrawnIds.begin()) +
                        app.arrowDelta,
                    0, static_cast<long>(app.searchDrawnIds.size()) - 1);
                app.searchCursorId = app.searchDrawnIds[static_cast<std::size_t>(at)];
            }
        }
        return;
    }
    const bool tab = hanabi::keys::pressed(hanabi::keys::kTab);
    const bool enter = app.activate == ActivateIntent::SidebarSearch;
    if (!list.rows.empty() && (tab || (enter && (list.values || app.searchSuggestionIndex >= 0)))) {
        const int at = std::clamp(app.searchSuggestionIndex, 0,
                                  static_cast<int>(list.rows.size()) - 1);
        app.searchQuery = list.rows[static_cast<std::size_t>(at)].query;
        app.searchSuggestionIndex = -1;
        app.searchSuggestionsClosedFor.clear();
        return;
    }
    if (enter && !app.searchDrawnIds.empty()) {
        const std::string id =
            std::find(app.searchDrawnIds.begin(), app.searchDrawnIds.end(),
                      app.searchCursorId) != app.searchDrawnIds.end()
                ? app.searchCursorId
                : app.searchDrawnIds.front();
        open_search_hit(app, id, buckets_.parsed_query());
        ctx.set_focus(ctx.ROOT);
        app.searchFieldFocused = false;
    }
}

void SidebarSystem::render_search_suggestions(UIContext<InputAction>& ctx, Entity& uiRoot,
                               AppComponent& app,
                               const LayoutComponent::Rect& r) {
    // The keyboard runs even on an empty query: Escape's last step is
    // blurring the field it just cleared.
    drive_search_keyboard(ctx, app);
    if (app.searchQuery.empty()) return;
    if (!app.searchFieldFocused || app.bulk.selecting) return;
    if (app.searchSuggestionsClosedFor == app.searchQuery) return;
    const auto list = current_suggestions(app);
    if (list.rows.empty()) return;
    const float w = std::max(220.0f, r.width - 16.0f);
    const float h = static_cast<float>(list.rows.size()) * 30.0f + 8.0f;
    auto panel = div(
        ctx, mk(uiRoot, 8350),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(w), pixels(h)})
            .with_absolute_position()
            .with_translate(r.x + 8.0f, r.y + kSbTitlebarH + kSbSearchH + 2.0f)
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_padding(Padding{.top = pixels(4), .right = pixels(4),
                                  .bottom = pixels(4), .left = pixels(4)})
            .with_custom_background(theme::panel_bg())
            .with_border(theme::hairline_on(theme::panel_bg()), pixels(1.0f))
            .with_corner_radius(12.0f)
            .with_render_layer(12)
            .with_debug_name("sb_search_suggestions"));
    for (std::size_t i = 0; i < list.rows.size(); ++i) {
        const bool selected = static_cast<int>(i) == app.searchSuggestionIndex ||
                              (list.values && app.searchSuggestionIndex < 0 && i == 0);
        const std::string label = list.rows[i].detail.empty()
                                      ? list.rows[i].token
                                      : list.rows[i].token + "   " + list.rows[i].detail;
        auto row = button(
            ctx, mk(panel.ent(), 1 + static_cast<int>(i)),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(w - 8.0f), pixels(30)})
                .with_custom_background(selected ? theme::hover_over(theme::panel_bg())
                                                 : theme::Color{0, 0, 0, 0})
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg()))
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::CHROME_BODY)
                .with_alignment(TextAlignment::Left)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f)
                .with_render_layer(12)
                .with_debug_name("sb_search_suggestion_" + std::to_string(i)));
        if (row) {
            app.searchQuery = list.rows[i].query;
            app.searchSuggestionIndex = -1;
        }
    }
}

void SidebarSystem::render_view_sections(UIContext<InputAction>& ctx, Entity& parent,
                          AppComponent& app, float panelW) {
    hanabi::prof::Scope _p("sidebar.view_sections");
    if (!app.searchQuery.empty() || app.sidebarPanel != "home" ||
        !app.savedViewId.empty())
        return;
    const auto hooks = search_hooks(app);
    const auto& shelves = Settings::get().saved_views().shelves();
    if (!savedSectionKey_.matches(app.sessionCatalogRevision,
                                  hooks.revision, shelves)) {
        savedSections_.clear();
        savedCold_.clear();
        std::vector<const hanabi::views::SavedView*> views;
        for (const auto& v : shelves)
            if (!v.builtIn && !v.hidden &&
                (v.placement == "section" || v.placement == "both")) {
                views.push_back(&v);
                savedSections_.push_back({v.id, {}, 0});
            }
        const auto now = static_cast<std::int64_t>(std::time(nullptr));
        if (!views.empty()) {
            const auto take = [&](const api::SessionSummary* row) {
                auto facts = model::search_facts(*row);
                if (hooks.enrich) hooks.enrich(*row, facts);
                for (std::size_t i = 0; i < views.size(); ++i) {
                    if (!hanabi::views::keeps(*views[i], *row, facts, now))
                        continue;
                    if (facts.unread) ++savedSections_[i].unread;
                    savedSections_[i].rows.push_back(row);
                }
            };
            for (const auto& row : app.sessions) take(&row);
            if (std::any_of(views.begin(), views.end(), [](const auto* v) {
                    return v->scope == hanabi::views::Scope::Archived ||
                           v->scope == hanabi::views::Scope::Spaces;
                })) {
                // Judged on the probe, hydrated only where a section
                // actually took it.
                const auto cold = cold_rows(app, 0);
                cold.scanProbes([&](const api::catalog_packed::Probe& row) {
                    auto facts = model::search_facts(row);
                    if (hooks.enrichProbe) hooks.enrichProbe(row, facts);
                    std::vector<std::size_t> kept;
                    for (std::size_t i = 0; i < views.size(); ++i)
                        if (hanabi::views::keeps(*views[i], row, facts, now))
                            kept.push_back(i);
                    if (kept.empty()) return;
                    auto held = cold.hydrate(row.id, false);
                    if (!held) return;
                    savedCold_.push_back(std::move(*held));
                    for (const std::size_t i : kept) {
                        if (facts.unread) ++savedSections_[i].unread;
                        savedSections_[i].rows.push_back(&savedCold_.back());
                    }
                });
            }
        }
        for (auto& answer : savedSections_)
            std::sort(answer.rows.begin(), answer.rows.end(),
                      [](const api::SessionSummary* a,
                         const api::SessionSummary* b) {
                          return a->updated_at > b->updated_at;
                      });
        savedSectionKey_.store(app.sessionCatalogRevision, hooks.revision,
                               shelves);
    }
    int base = 950;
    for (const auto& v : shelves) {
        const auto answer = std::find_if(
            savedSections_.begin(), savedSections_.end(),
            [&](const SavedSectionAnswer& a) { return a.id == v.id; });
        if (answer == savedSections_.end()) continue;
        const auto& rows = answer->rows;
        const int unread = answer->unread;
        const int tally = v.badge == "unread" ? unread
                          : v.badge == "total" ? static_cast<int>(rows.size()) : 0;
        {
            const std::string title = fmtutil::to_upper(v.name);
            const std::string count = tally > 0 ? std::to_string(tally) : "";
            auto titleRow = div(ctx, mk(parent, base++),
                count_row(std::max(16.0f, panelW - 16.0f), 26.0f)
                    .with_margin(Margin{.left = pixels(8), .top = pixels(6)})
                    .with_debug_name("sb_view_section_" + v.id));
            hanabi::a11y::set_name(
                titleRow.ent(),
                title + (count.empty() ? "" : " (" + count + ")"),
                hanabi::a11y::Role::Heading);
            render_section_title(
                ctx, titleRow.ent(), title,
                count.empty() ? "" : " (" + count + ")",
                std::max(16.0f, panelW - 16.0f), 26.0f,
                theme::text_secondary());
        }
        listContentY_ += 32.0f;
        if (rows.empty()) {
            div(ctx, mk(parent, base++),
                ComponentConfig{}
                    .with_label("Nothing matches this view yet.")
                    .with_size(ComponentSize{pixels(panelW - 16.0f), pixels(28)})
                    .with_margin(Margin{.left = pixels(8)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::CHROME_BODY)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Wrap)
                    .with_debug_name("sb_view_section_empty_" + v.id));
            listContentY_ += 28.0f;
        }
        const std::string key = "view:" + v.id;
        const bool all = sectionPages_[key] > 1;
        const std::size_t cap = all ? rows.size() : std::min<std::size_t>(rows.size(), 8);
        for (std::size_t i = 0; i < cap; ++i) {
            ComponentConfig rowCfg = hanabi::ui::built_config(ComponentConfig{}
                    .with_label(rows[i]->title)
                    .with_size(ComponentSize{pixels(panelW - 16.0f), pixels(25)})
                    .with_margin(Margin{.left = pixels(8)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(theme::row_hover_wash())
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::LIST_ROW)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(6.0f)
                    .with_debug_name("sb_view_section_row_" + rows[i]->id));
            hanabi::title_emoji::apply(rowCfg, rows[i]->title,
                                       theme::text_primary());
            auto b = button(ctx, mk(parent, base++), rowCfg);
            listContentY_ += 25.0f;
            if (b) app.requestOpenTab = rows[i]->id;
        }
        if (rows.size() > 8) {
            const std::string count = std::to_string(rows.size() - 8);
            auto b = button(ctx, mk(parent, base++),
                count_row(150.0f, 24.0f)
                    .with_margin(Margin{.left = pixels(8)})
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_debug_name("sb_view_section_more_" + v.id));
            hanabi::a11y::set_name(b.ent(),
                                   all ? "Show less"
                                       : "Show " + count + " more");
            // A control label, where the section expander above is a
            // list row and keeps the row's size.
            numeric_text::render(
                ctx, b.ent(), all ? "Show less" : "Show " + count + " more",
                24.0f, theme::text_secondary(), theme::type::DESIGN_BUTTON_PT,
                false, afterhours::colors::FontWeight::Medium);
            listContentY_ += 24.0f;
            if (b) sectionPages_[key] = all ? 1 : 2;
        }
        base += 40;
    }
}

void SidebarSystem::render_snippet(UIContext<InputAction>& ctx, Entity& parent,
                    const std::string& text, const std::string&,
                    float panelW) {
    const float indent = 17.0f;
    const std::string chip =
        snippet_ ? std::string(hanabi::search::line_chip(snippet_->kind)) : "";
    const std::string more = snippet_ ? snippet_->more_line() : "";
    std::string shown = text;
    if (!more.empty()) shown += "  \xc2\xb7  " + more;
    float x = indent;
    auto line = div(ctx, mk(parent, 4),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(kSnippetH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("sb_snippet_line"));
    if (!chip.empty()) {
        div(ctx, mk(line.ent(), 3),
            ComponentConfig{}
                .with_label(chip)
                .with_size(ComponentSize{pixels(46), pixels(14)})
                .with_margin(Margin{.left = pixels(indent)})
                .with_custom_background(theme::row_hover_wash())
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::CAPTION)
                .with_alignment(TextAlignment::Center)
                .with_corner_radius(4.0f)
                .with_debug_name("sb_snippet_chip"));
        x += 50.0f;
    }
    float w = panelW - x - 12.0f;
    if (w < 40.0f) w = 40.0f;
    const auto ep = mk(line.ent(), 2);
    auto& sd = ep.first.get().addComponentIfMissing<ecs::LineDrawState>();
    sd.text = shown;
    sd.query.clear();
    for (const std::string& term : buckets_.parsed_query().terms) {
        if (!sd.query.empty()) sd.query += '\x1f';
        sd.query += term;
    }
    ecs::LineDrawState* sdp = &sd;
    div(ctx, ep,
        ComponentConfig{}
            .with_label(shown)
            .with_size(ComponentSize{pixels(w), pixels(kSnippetH)})
            .with_margin(Margin{.left = pixels(chip.empty() ? indent : 4.0f)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_faint())
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_on_draw_bg([sdp](RectangleType r) {
                std::size_t at = 0;
                while (at < sdp->query.size()) {
                    const std::size_t cut = sdp->query.find('\x1f', at);
                    hanabi::snippet_highlight::draw(
                        r, sdp->text,
                        sdp->query.substr(at, cut == std::string::npos
                                                  ? cut
                                                  : cut - at),
                        theme::type::SM);
                    if (cut == std::string::npos) break;
                    at = cut + 1;
                }
            })
            .with_debug_name("sb_snippet"));
}

afterhours::EntityID SidebarSystem::render_chat_row(UIContext<InputAction>& ctx,
                                     Entity& parent, int id,
                                     const api::SessionSummary& s,
                                     AppComponent& app, bool archived,
                                     float panelW,
                                     const std::string& sectionKey) {
    hanabi::prof::tick("sidebar.rows_built");
    const SidebarGlyph mark = sidebar_glyph(s);

    // ---- STABLE row hover (fixes the "star hover flashes the whole row")
    // The trailing star is a real clickable child of the row, and hot is a
    // single entity: the moment the pointer crosses from the row body onto
    // the star, hot flips to the star, is_hot(row) goes false, and the row
    // drops its hover wash for exactly those frames — the whole row flashes.
    // The wash is therefore baked into the row's BASE fill, asking about the
    // whole subtree rather than the row entity alone, so the fill is
    // identical no matter which of {row, star} currently owns hot.
    // An unhovered row stays plain.

    // The wash fills the padded row and pads its content 4, and the
    // row's own leading inset is 8, so the mark slot stands 12 in from
    // the card and title ink 34 in. The preview crop says the same:
    // titles at x=38 with the card at 4, section headings at 35
    // because a header spends only its 8. Only the trailing 4 comes
    // off the row itself. A selected row draws stripe at 25% and hover
    // never stacks on it.
    bool selected = false;
    for (const auto& pane : app.panes)
        if (pane.selectedId == s.id) selected = true;
    if (!app.searchQuery.empty() && app.searchCursorId == s.id) selected = true;
    const theme::Color selectedFill =
        theme::selected_wash();
    auto row = div(ctx, mk(parent, id),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(panelW - 4.0f), pixels(kRowHeight)})
            .with_margin(Margin{.right = pixels(4)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.top = pixels(0),
                                  .right = pixels(4),
                                  .bottom = pixels(0),
                                  .left = pixels(12)})
            .with_custom_background(selected ? selectedFill
                                             : theme::Color{0, 0, 0, 0})
            .with_custom_hover_bg(selected ? selectedFill
                                           : theme::row_hover_wash())
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Release)
            .with_corner_radius(6.0f)
            .with_debug_name("chat_row"));
    // The row's SESSION identity for a script, as a 2px marker at
    // the row's centre: `click_ui chat_row_id_t2` lands on the row it
    // means whatever the title is drawn as (the title ellipsises by
    // measured width, and a display string is not an identity). A marker
    // rather than a per-session row name, so every exact reader of
    // `chat_row` -- expect_no_ui, hover_ui, the soak ledger's per-name
    // widget counts -- keeps one name for one kind of row. It carries a
    // real (transparent, pointer-blind) size because e2e lookups now
    // click the visible centre of a clipped rect, and a zero-size rect
    // has none.
    div(ctx, mk(row.ent(), 97),
        ComponentConfig{}
            .with_absolute_position()
            .with_translate(panelW * 0.5f, kRowHeight * 0.5f)
            .with_size(ComponentSize{pixels(2), pixels(2)})
            .with_ignore_pointer_events()
            .with_transparent_bg()
            .with_debug_name("chat_row_id_" + s.id));
    bool rowHot = false;
    // Bake the hover wash into the row's BASE fill whenever the pointer is
    // anywhere in the row's subtree, so the fill never flickers as hot moves
    // between the row and its star (see note above). Last frame's hot is
    // only half the question, though: on its own it left the row the
    // pointer had just left lit for one more frame, so a hand moving down
    // the list dragged a second highlight behind it. The pointer still
    // standing in the rect is what keeps the wash honest. Entering a row
    // needs none of this -- the renderer paints the hover colour from this
    // frame's hot, which is why the highlight itself lands on the frame the
    // mouse moved.
    {
        rowHot = (ctx.mouse_was_in_subtree(row.ent().id) &&
                  pointer_in(ctx, row.ent())) ||
                 hanabi::test_hooks::force_hover("row:" + s.id);
        if (rowHot && !selected) {
            if (row.ent().has<afterhours::HasColor>())
                row.ent()
                    .get<afterhours::HasColor>()
                    .set(theme::row_hover_wash());
        }
    }

    row.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](Entity&) {});
    // Defer the open-thread decision: a click on the STAR (a child button)
    // also registers as a click on the row, so opening here would both star
    // AND open the thread (the star appeared "not working" because the
    // thread opened over it). Capture the row-click now, but only actually
    // open below IF the star wasn't the thing clicked this frame.
    bool rowClicked = pointer_click(ctx, row.ent());
    // The row announces its children too, for a reader who never
    // reaches the small chevron: "<title>, 3 sub-agents, collapsed".
    const std::size_t kids = childIndex_.count_for(s.id);
    {
        const std::string_view title = display_title_view(s.title);
        if (kids == 0) {
            hanabi::a11y::set_name(row.ent(), title, hanabi::a11y::Role::Row);
        } else {
            std::string spoken;
            spoken.reserve(title.size() + 32);
            spoken = title;
            spoken += ", ";
            spoken += std::to_string(kids);
            spoken += kids == 1 ? " sub-agent, " : " sub-agents, ";
            spoken += model::children_shown(app.expandedParents, s.id)
                          ? "expanded"
                          : "collapsed";
            hanabi::a11y::set_name(row.ent(), spoken, hanabi::a11y::Role::Row);
        }
    }

    // The glyph slot is the FOLD when the row has children: a chevron
    // that turns to show them beneath, keeping its mark when the thread
    // wants something (the reference's SessionRowView.leadingGlyph:
    // `.fold` for quiet parents, `.foldMark(state)` for the rest). A
    // click on the slot folds; a click anywhere else on the row opens
    // the thread, as ever -- the two are different targets.
    const bool hasChildren = kids > 0;
    // One decision for the row (thread_model.h): everything below draws
    // from `marks` and the title's width is priced from it as well.
    const model::RowMarks marks = model::row_marks(
        s, row_mark_choices(), archived, sectionKey == "pinned", hasChildren);
    // A parent whose status mark is off folds with a plain chevron. The
    // marked fold carries the mark's colour, so keeping it would give
    // back in ink what the switch took away in shape.
    const bool wantsAttention =
        marks.status && mark != SidebarGlyph::Idle && mark != SidebarGlyph::Done;
    const model::RowGlyphRole glyphRole =
        model::row_glyph_role(hasChildren, wantsAttention);
    const bool childrenOpen =
        hasChildren && model::children_shown(app.expandedParents, s.id);
    bool foldClicked = false;
    app.bulkVisibleOrder.push_back(s.id);
    if (app.bulk.selecting) {
        const bool picked = app.bulk.selected.count(s.id) > 0;
        const hanabi::bulk::Outcome* outcome = nullptr;
        if (const auto it = app.bulk.outcomes.find(s.id); it != app.bulk.outcomes.end()) outcome = &it->second;
        const bool troubled = outcome != nullptr && !outcome->leaves_selection();
        const theme::Color ink = troubled ? theme::status_blocked() : picked ? theme::accent() : theme::text_faint();
        auto box = div(ctx, mk(row.ent(), 1),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(kGlyphW), pixels(20)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([picked, ink](RectangleType rect) {
                    hanabi::glyph::radio(rect, picked, ink, 6.0f);
                })
                .with_debug_name((picked ? "row_selected_" : "row_select_") + s.id));
        if (troubled) hanabi::a11y::set_name(box.ent(), hanabi::bulk::row_note(outcome));
    } else if (glyphRole == model::RowGlyphRole::Status) {
        // Off, the slot stands empty rather than going away. A parent's
        // chevron and a bulk radio live in the same slot and the headings
        // align to it, so a row that dropped it would start its title
        // somewhere its neighbours don't.
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(kGlyphW), pixels(20)})
                .with_transparent_bg()
                .with_font_size(FontSize::Small)
                .with_roundness(0.0f)
                .with_on_draw_fg([mark, show = marks.status,
                                  failed = s.tag == api::ThreadTag::Failed,
                                  moment = row_moment(s, mark, s.tag == api::ThreadTag::Failed)](RectangleType rect) {
                    if (show)
                        draw_mark(rect, mark, theme::chrome::sidebar(), failed, moment);
                })
                .with_debug_name(marks.status ? "row_glyph" : "row_glyph_slot"));
    } else {
        const bool marked = glyphRole == model::RowGlyphRole::MarkedFold;
        const theme::Color ink = marked ? mark_color(mark)
                                        : theme::text_secondary();
        // The chevron is PAINT in the glyph slot (10 wide, the
        // reference's measure); the fold's HIT TARGET is the row's
        // leading 28 px, full row height -- a real 28-pt target, not a
        // 13x20 sliver, and the same press-on-the-glyph gesture. A
        // press there folds; a press anywhere else on the row opens.
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(kGlyphW), pixels(20)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_fg([childrenOpen, ink](RectangleType rect) {
                    draw_chevron(rect, /*collapsed=*/!childrenOpen, ink);
                })
                // Per parent, like the tab close glyphs: every folded
                // parent sharing one name made "click the fold" hit
                // whichever row came first.
                .with_debug_name((childrenOpen ? "row_fold_open_"
                                               : "row_fold_") + s.id));
        if (rowClicked && !app.bulk.selecting && row.ent().has<afterhours::ui::UIComponent>()) {
            const RectangleType rr =
                row.ent().get<afterhours::ui::UIComponent>().rect();
            if (ctx.mouse.pos.x < rr.x + hanabi::viewport::px(kFoldHitW)) {
                model::toggle_children(app.expandedParents, s.id);
                ++app.expandedRevision;
                Settings::get().set_expanded_parents(app.expandedParents);
                foldClicked = true;
            }
        }
    }

    // One ink for every live title; unread goes bold and archived mutes.
    // There's no face, star or "N new" on an ordinary row:
    // unread is a trailing stripe dot, counts stay fixed while the
    // title truncates, and the age reads now/Nm/Nh/Nd forever.
    const int unread = s.muted ? 0
                               : hanabi::read_cursor::unread_count(
                                     s.last_seq, Settings::get().get_read_seq(s.id));
    theme::Color titleColor = theme::text_primary();
    if (archived) titleColor = theme::text_secondary();
    if (app.rowDrag.live && app.rowDrag.sessionId == s.id)
        titleColor = theme::text_secondary();

    // The age has its own choice now. It rode the transcript's
    // timestamps, which meant the only way to quieten this list was to
    // lose the times in the conversation as well.
    const std::string age =
        marks.last_updated
            ? (s.updated_at > 0
                   ? ecs::model::sidebar_age(s.updated_at, capture_clock::inbox_now())
                   : std::string("\xe2\x80\x93"))
            : std::string();
    // The whole age takes the code face, unit and all -- "now" and
    // "412d" are one column, and splitting the letter off would put
    // two faces in a four-character reading.
    const float ageW = age.empty()
                           ? 0.0f
                           : std::ceil(theme::text_px_mono(age, count_font_px())) +
                                 kAhTextInset;
    const std::string& countLabel = marks.subagent_label;
    const float countW = model::row_marks_count_width(marks);
    // The thread's own theme mark, when the reader keeps thread
    // colours on and this thread carries an accent.
    const hanabi::session_theme::Choice threadTheme =
        Settings::get().get_thread_colours()
            ? hanabi::session_theme::parse(Settings::get().get_session_theme(s.id))
            : hanabi::session_theme::Choice{};
    float trailing = model::row_marks_trailing_width(
        marks, ageW, !threadTheme.accent.empty(), unread > 0);
    // Title wins at narrow widths: trailing marks drop before the
    // title falls under a readable floor.
    const float contentW = panelW - 8.0f - 4.0f - 8.0f;
    // The renderer insets a label 5, so a 1pt margin is the 6pt glyph
    // spacing the reader sees, and the title box takes those 5 back.
    const bool marksFit = contentW - kGlyphW - 1.0f - trailing >= 40.0f;
    if (!marksFit) trailing = ageW;
    const float rowTitleW =
        std::max(16.0f, contentW - kGlyphW - 1.0f - trailing);
    const std::string_view rawTitle =
        app.generatedTitleWait.is_pending(
            s.id, s.title,
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::system_clock::now().time_since_epoch())
                .count())
            ? std::string_view(api::generated_title_wait::kPendingLabel)
            : display_title_view(s.title);
    const std::string_view rowTitle =
        model::display_title_without_hide_prefix(rawTitle);
    {
        const std::string& fitted = fit_to_width(
            rowTitle, theme::type::LIST_ROW, rowTitleW - kAhTextInset);
        auto titleEp = mk(row.ent(), 2);
        auto& td = titleEp.first.get().addComponentIfMissing<ecs::LineDrawState>();
        td.text = fitted;
        td.query.clear();
        if (!app.searchQuery.empty())
            for (const std::string& term : buckets_.parsed_query().terms) {
                if (!td.query.empty()) td.query += '\x1f';
                td.query += term;
            }
        ecs::LineDrawState* tdp = &td;
        ComponentConfig cfg = hanabi::ui::built_config(ComponentConfig{}
            .with_label(fitted)
            .with_on_draw_bg([tdp](RectangleType r) {
                std::size_t at = 0;
                while (at < tdp->query.size()) {
                    const std::size_t cut = tdp->query.find('\x1f', at);
                    hanabi::snippet_highlight::draw(
                        r, tdp->text,
                        tdp->query.substr(at, cut == std::string::npos
                                                  ? cut
                                                  : cut - at),
                        theme::type::LIST_ROW, true);
                    if (cut == std::string::npos) break;
                    at = cut + 1;
                }
            })
            .with_size(ComponentSize{pixels(rowTitleW), pixels(18)})
            .with_margin(Margin{.left = pixels(1)})
            .with_transparent_bg()
            .with_custom_text_color(titleColor)
            .with_font_size(theme::type::LIST_ROW)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("row_title"));
        if (unread > 0)
            cfg.with_font_weight(afterhours::colors::FontWeight::Bold);
        // The robot in a chat's name draws as the platform's picture,
        // in the box fit_to_width already priced for it. The search
        // bands above still read the fitted words, so a query can't
        // light a placeholder nobody typed.
        hanabi::title_emoji::apply(
            cfg, fitted, titleColor,
            unread > 0 ? afterhours::colors::FontWeight::Bold
                       : afterhours::colors::FontWeight::Regular);
        div(ctx, titleEp, cfg);
    }
    bool bellClicked = false;
    if (marksFit && !threadTheme.accent.empty()) {
        const theme::Color mark = theme::accent_color(threadTheme.accent, theme::mode());
        div(ctx, mk(row.ent(), 98),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(model::kRowTrailingMarkW), pixels(18)})
                .with_transparent_bg()
                .with_on_draw_fg([mark](RectangleType rc) {
                    afterhours::draw_ring_segment(
                        rc.x + rc.width * 0.5f, rc.y + rc.height * 0.5f, 0.0f,
                        hanabi::viewport::px(5.0f), 0.0f, 360.0f, 28, mark);
                })
                .with_debug_name("thread_colour_" + s.id));
    }
    if (marksFit && unread > 0)
        div(ctx, mk(row.ent(), 4),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(model::kRowUnreadDotW), pixels(18)})
                .with_transparent_bg()
                .with_on_draw_fg([](RectangleType rc) {
                    afterhours::draw_ring_segment(
                        rc.x + rc.width * 0.5f, rc.y + rc.height * 0.5f, 0.0f,
                        hanabi::viewport::px(6.0f), 0.0f, 360.0f, 28, theme::accent());
                })
                .with_debug_name("row_unread_dot"));
    const auto trailing_mark = [&](int mid, const char* icon, const char* dbg) {
        div(ctx, mk(row.ent(), mid),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(model::kRowTrailingMarkW), pixels(18)})
                .with_transparent_bg()
                .with_on_draw_fg([icon](RectangleType rc) {
                    hanabi::icons::draw_at(icon, rc.x + rc.width * 0.5f,
                                           rc.y + rc.height * 0.5f, 11.0f,
                                           theme::text_secondary());
                })
                .with_debug_name(dbg));
    };
    if (marksFit && marks.pin) trailing_mark(3, "pin", "row_pin");
    if (marksFit && marks.muted_bell) {
        const std::string mid = s.id;
        auto bell = button(ctx, mk(row.ent(), 5),
            ComponentConfig{}

                .with_size(ComponentSize{pixels(model::kRowTrailingMarkW), pixels(18)})
                .with_transparent_bg()
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.0f)
                .with_on_draw_fg([](RectangleType rc) {
                    draw_mute_mark(rc, theme::text_secondary());
                })
                .with_debug_name("row_muted"));
        hanabi::a11y::set_name(
            bell.ent(), "Muted \xe2\x80\x94 this thread updates here but posts no notifications");
        if (bell.ent().has<afterhours::HasColor>())
            bell.ent().get<afterhours::HasColor>().skip_hover_override = true;
        if (bell) {
            app.requestToggleMute = mid;
            bellClicked = true;
        }
    }
    if (marksFit && marks.archive) trailing_mark(6, "archive", "row_archived_mark");
    if (marksFit && !countLabel.empty()) {
        const bool live = marks.subagent_live;
        // Measured in mono, which is wider: "12/34" is about 36 points
        // and still fits the 52 column with its trailing ten, while a
        // five-character count in the thousands gives up the spacer
        // rather than the age beside it.
        const float textW =
            std::ceil(theme::text_px_mono(countLabel, count_font_px())) + kAhTextInset;
        spacer_x(ctx, row.ent(), 7, std::max(0.0f, countW - textW - 10.0f));
        div(ctx, mk(row.ent(), 8),
            ComponentConfig{}
                .with_label(countLabel)
                .with_size(ComponentSize{pixels(std::min(textW + 10.0f, countW)),
                                         pixels(18)})
                .with_transparent_bg()
                .with_custom_text_color(live && !archived ? theme::accent()
                                                          : theme::text_secondary())
                .with_font("mono", count_font_px())
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("row_subagent_count"));
    } else if (countW > 0.0f && marksFit) {
        spacer_x(ctx, row.ent(), 7, countW);
    }
    if (!age.empty())
        div(ctx, mk(row.ent(), 10),
            ComponentConfig{}
                .with_label(age)
                .with_size(ComponentSize{pixels(ageW), pixels(18)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font("mono", count_font_px())
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("row_age"));

    // Right-click opens the row's context menu at the cursor. Always
    // offered now: Archive is machine-local, so the menu has an item to
    // show even against a backend with no rename verb.
    // offered now: Mute is machine-local, so the menu has an item to show
    // even against a backend with no rename verb.
    if (right_pressed_in(ctx, app, row.ent())) {
        app.rowMenuOpen = true;
        app.rowMenuSessionId = s.id;
        app.rowMenuX = ctx.mouse.pos.x;
        app.rowMenuY = ctx.mouse.pos.y;
    }

    // Apply the deferred row-open: open the thread on a row click UNLESS the
    // star was what got clicked (starring must not also open the thread).
    if (rowClicked && !bellClicked && !foldClicked) {
        const bool modified = hanabi::keys::cmd_or_ctrl_down() || hanabi::keys::shift_down();
        if (app.bulk.selecting || modified) {
            auto& b = app.bulk;
            const bool starting = !b.selecting;
            if (starting) b.selecting = true;
            const auto g = hanabi::bulk::gesture(hanabi::keys::shift_down());
            const hanabi::bulk::Applied next = hanabi::bulk::apply(
                g, s.id, starting ? hanabi::bulk::Selected{} : b.selected,
                starting ? b.lastOpened : b.anchor,
                g == hanabi::bulk::Gesture::Extend ? app.bulkVisibleOrderShown : std::vector<std::string>{});
            b.selected = next.selected;
            b.anchor = next.anchor;
        } else if (hanabi::keys::option_down()) {
            // Option-click opens the chat beside the focused pane, the
            // way it already opens a configured page. A chat that's
            // already a tab moves beside the focused pane instead,
            // which is what the split door does with an open thread.
            app.bulk.lastOpened = s.id;
            app.requestSplitOpen = s.id;
        } else if (!app.searchQuery.empty()) {
            app.bulk.lastOpened = s.id;
            open_search_hit(app, s.id, buckets_.parsed_query());
        } else {
            app.bulk.lastOpened = s.id;
            app.requestOpenTab = s.id;
        }
    }
    if (std::getenv("HANABI_DUMP") && (rowClicked || ctx.mouse.just_released) &&
        ctx.mouse_was_in_subtree(row.ent().id))
        std::fprintf(stderr,
                     "row click: %s rowClicked=%d bell=%d fold=%d down=%d hot=%d "
                     "active=%d focus=%lld\n",
                     s.id.c_str(), rowClicked ? 1 : 0, bellClicked ? 1 : 0,
                     foldClicked ? 1 : 0,
                     row.ent().get<afterhours::ui::HasClickListener>().down ? 1 : 0,
                     ctx.is_hot(row.ent().id) ? 1 : 0, ctx.is_active(row.ent().id) ? 1 : 0,
                     static_cast<long long>(ctx.focus_id));
    return row.ent().id;
}

}  // namespace ecs
