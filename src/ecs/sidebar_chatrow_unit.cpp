// The chat row itself.
//
// Split out of sidebar_rows_unit.cpp for build speed: the methods here
// are unchanged, and a one-line edit now recompiles this unit rather
// than every method the class draws with. docs/perf/BUILD_SPEED.md has
// the measurements.
#include "system_prelude.h"
#include "ui_imports.h"  // hanabi::ui::div, not the library's (check_div_routing.py)
#include "sidebar_system.h"

namespace ecs {

afterhours::EntityID SidebarSystem::render_chat_row(UIContext<InputAction>& ctx,
                                     Entity& parent, int id,
                                     const api::SessionSummary& s,
                                     AppComponent& app, bool archived,
                                     float panelW,
                                     const std::string& sectionKey, bool child) {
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
    // A range drag lights every row it would file, in the accent rather
    // than the selection wash: this is a gesture in flight, not where
    // the reader is.
    const bool inRange = app.lifecycle.range.holds(s.id);
    const theme::Color rangeFill = theme::wash(theme::accent(), 0.20);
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
            .with_custom_background(inRange  ? rangeFill
                                    : selected ? selectedFill
                                               : theme::Color{0, 0, 0, 0})
            .with_custom_hover_bg(inRange  ? rangeFill
                                  : selected ? selectedFill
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
        if (rowHot && !selected && !inRange) {
            if (row.ent().has<afterhours::HasColor>())
                row.ent()
                    .get<afterhours::HasColor>()
                    .set(theme::row_hover_wash());
        }
    }

    // The filing button a hovered row offers, and what it would do
    // here. The section says it: a snoozed row wakes, a settled row
    // un-settles, anything else settles. Asking the settlement rules
    // per row to learn what the carve already decided would be a second
    // answer priced into every frame. Children, search results and a
    // bulk selection don't get one -- none of them is a contiguous run
    // of parents in one section.
    namespace lc = hanabi::lifecycle;
    const std::optional<lc::Verb> filingVerb =
        child || archived || sectionKey.empty() || app.bulk.selecting ||
                !app.searchQuery.empty()
            ? std::nullopt
            : sectionKey == "snoozed"  ? std::optional{lc::Verb::Wake}
              : sectionKey == "settled" ? std::optional{lc::Verb::Unsettle}
                                        : std::optional{lc::Verb::Settle};
    const bool showFiling =
        filingVerb && (rowHot || app.lifecycle.range.anchor == s.id);
    bool filingPressed = false;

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
    if (!age.empty() && !showFiling)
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

    if (showFiling) {
        // Pressing it files this row; holding and dragging files the
        // contiguous run you drag across, and Escape calls it off. The
        // range itself is priced in render_group, where the section's
        // rows and their geometry are in hand.
        const lc::Verb verb = *filingVerb;
        auto file = button(ctx, mk(row.ent(), 99),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(26), pixels(21)})
                .with_absolute_position()
                .with_translate(panelW - 36.0f, 2.0f)
                .with_custom_background(inRange ? rangeFill
                                                : theme::row_hover_wash())
                .with_custom_hover_bg(theme::wash(theme::accent(), 0.28))
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f)
                .with_render_layer(6)
                .with_on_draw_fg([verb](RectangleType rc) {
                    if (verb == lc::Verb::Wake)
                        draw_sidebar_glyph("moon", rc, theme::accent(),
                                           theme::chrome::sidebar(), 13.0f);
                    else
                        hanabi::icons::draw_at(
                            "check_circle", rc.x + rc.width * 0.5f,
                            rc.y + rc.height * 0.5f, 14.0f, theme::accent());
                })
                .with_debug_name("row_file_" + s.id));
        hanabi::a11y::set_name(
            file.ent(),
            std::string(lc::verb_word(verb)) +
                " this thread; drag to file a range");
        if (file && !app.lifecycle.range.active()) {
            app.lifecycle.range = lc::Range{};
            app.lifecycle.range.section = sectionKey;
            app.lifecycle.range.anchor = s.id;
            app.lifecycle.range.verb = verb;
            app.lifecycle.range.ids = {s.id};
            filingPressed = true;
        }
    }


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
    if (rowClicked && !bellClicked && !foldClicked && !filingPressed &&
        !app.lifecycle.range.active()) {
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
    if ((rowClicked || ctx.mouse.just_released) && std::getenv("HANABI_DUMP") &&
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
