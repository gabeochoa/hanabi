// The composer's popovers, the ask card and the queue above it.

// Part of MainPaneSystem, whose declarations and small helpers stay in
// main_pane_system.h. That header was 23,600 lines with every method defined
// inside the class, so the whole main pane was one translation unit: the
// clean build's critical path, and the price of touching anything in it.
// The large render methods live in a handful of units now, grouped by what
// they draw. Small helpers deliberately didn't move, because they're called
// per line and per row and the optimizer should still see through them.
#include "system_prelude.h"
#include "ui_imports.h"  // hanabi::ui::div, not the library's (check_div_routing.py)

#include "main_pane_system.h"

namespace ecs {

void MainPaneSystem::render_model_popover(UIContext<InputAction>& ctx, Entity& parent,
                          AppComponent& app, Entity& anchorEnt,
                          const Pane& ownPane) {
    if (app.modelMenuStayOpen) {
        app.modelPopoverOpen=true; app.modelMenuStayOpen=false;
        if (app.modelMenuPanelId>=0) ctx.set_focus(static_cast<afterhours::EntityID>(app.modelMenuPanelId));
    }
    if (!app.modelPopoverOpen && !modelPopoverWasOpen_) return;
    auto popRoot = mk(parent, 3200);
    RectangleType anchor =
        anchorEnt.get<afterhours::ui::UIComponent>().rect();
    anchor.y -= 48.0f;  // clear of the field, whose hit test wins over overlay rows
    if (!app.modelPopoverOpen) {
        afterhours::ui::imm::popover(
            ctx, popRoot, anchor, app.modelPopoverOpen,
            afterhours::ui::overlay::Placement::Above);
        modelPopoverWasOpen_ = false;
        app.modelMenuPage.clear();
        return;
    }
    // The panel's OPEN EDGE, whichever way it opened (the chip, /model,
    // /effort, the capture overlay, a keyboard opener): ask the
    // deployment for its menu when the snapshot is missing or old --
    // off the frame loop, at most once per open, not inside the failure
    // backoff. A compose surface asks too, because its choices have to
    // come from what this deployment actually offers.
    const bool providerPane =
        ownPane.openSession &&
        api::chat_provider::is_id(ownPane.openSession->summary.id);
    if (!providerPane && !modelPopoverWasOpen_ &&
        app.modelMenu.request_if_stale(app.client, std::chrono::steady_clock::now())) {
        std::shared_ptr<api::Client> c = app.client;
        app.modelMenu.launched(
            c, std::async(std::launch::async, [c] { return c->model_menu(); }));
    }
    modelPopoverWasOpen_ = true;

    const api::Session* session = ownPane.openSession ? &*ownPane.openSession : nullptr;
    const std::string sessionId = session ? session->summary.id : std::string();
    // A compose surface has no session, but it has exactly the choices
    // this panel edits. A local tuning record lets one drilled menu
    // serve both: picks here write the standing model/effort and the
    // staged harness, and the create carries them.
    api::Session::ServingModel kickoffTuning;
    if (!session) {
        kickoffTuning.harness = app.newThreadHarness;
        if (kickoffTuning.harness.empty()) {
            for (const auto& h : app.modelMenu.menu.harnesses)
                if (h.offered && h.harness == "native") kickoffTuning.harness = "native";
            if (kickoffTuning.harness.empty())
                for (const auto& h : app.modelMenu.menu.harnesses)
                    if (h.offered) { kickoffTuning.harness = h.harness; break; }
        }
        const std::string model = Settings::get().get_default_model();
        kickoffTuning.model_pinned = model != "default" && !model.empty();
        kickoffTuning.requested = kickoffTuning.model_pinned ? model : std::string();
        kickoffTuning.requested_effort = Settings::get().get_default_effort();
        kickoffTuning.selection = app.newThreadSelection;
        kickoffTuning.fast = app.newThreadFast;
    }
    const api::Session::ServingModel* tuning =
        session ? &session->model : &kickoffTuning;
    const bool providerChat = session != nullptr && api::chat_provider::is_id(sessionId);
    const api::Client* tuningOwner =
        session != nullptr ? app.client_for(sessionId) : app.client.get();
    const bool backendCan = tuningOwner && tuningOwner->supports_session_options();
    const bool inFlight = app.tuningInFlight.has_value() &&
                          app.tuningInFlight->sessionId == sessionId;
    const bool outcomeHere = app.tuningOutcomeSessionId == sessionId &&
                             app.tuningOutcome != AppComponent::TuningOutcome::None;
    const bool unconfirmed =
        outcomeHere && app.tuningOutcome == AppComponent::TuningOutcome::Unconfirmed;
    const bool refused =
        outcomeHere && app.tuningOutcome == AppComponent::TuningOutcome::Refused;
    const bool canChange = session == nullptr ||
                           (backendCan && !inFlight && !unconfirmed);
    std::string restriction;
    if (session != nullptr && !backendCan)
        restriction = "This backend does not support changing a session's options.";
    else if (unconfirmed)
        restriction = "Last change unconfirmed; reopen the thread to see what the server holds.";

    // The rows are what the DEPLOYMENT serves (the `models` command's
    // harness row for this session's harness): key, friendly name, the
    // default marker, and each model's own effort menu. Until the server
    // has answered -- or when it cannot -- the catalog hanabi knows is
    // shown WITH a line saying the server was not asked / did not answer,
    // never as an authoritative list.
    struct ModelRow {
        std::string id;
        std::string name;
        bool serverDefault = false;
    };
    std::vector<ModelRow> modelRows;
    std::vector<std::string> effortTokens;
    std::string effortDefaultFromMenu;
    std::string menuNote;
    const bool menuCan = app.client && app.client->supports_model_menu();
    std::vector<std::string> providerModels;
    std::size_t providerModelsTotal = 0;
    if (providerChat && app.client) {
        providerModels = app.client->provider_chat_models(sessionId);
        providerModelsTotal = providerModels.size();
        // A picker is a list a reader scans, not a catalog dump. The
        // chat's own model comes first when the list has to be cut, so
        // the lit row is never the one that fell off.
        constexpr std::size_t kShown = 14;
        if (providerModels.size() > kShown) {
            const std::string current = tuning ? tuning->requested : std::string();
            const auto at = std::find(providerModels.begin(), providerModels.end(), current);
            if (at != providerModels.end() &&
                static_cast<std::size_t>(at - providerModels.begin()) >= kShown) {
                providerModels.erase(at);
                providerModels.insert(providerModels.begin(), current);
            }
            providerModels.resize(kShown);
        }
        for (const std::string& m : providerModels)
            modelRows.push_back({m, m, false});
    }
    // The row for THIS session's harness only: a menu that carries no row
    // for it -- or a session whose harness the attach did not name --
    // gets no row, never another harness's models.
    const api::ModelMenuHarness* menuRow =
        tuning ? app.modelMenu.row_for(tuning->harness) : nullptr;
    if (providerChat) {
        // The provider's own models, discovered or configured. The
        // deployment catalog has nothing to say about this chat.
    } else if (menuRow != nullptr) {
        for (const auto& m : menuRow->models) {
            modelRows.push_back({m.key, m.name, m.is_default});
        }
        if (!app.modelMenu.error.empty()) menuNote = "Menu refresh failed; showing the last one.";
    } else {
        for (const auto& m : hanabi::models::all())
            if (m.id != "default") modelRows.push_back({std::string(m.id),
                                                        std::string(m.name), false});
        if (!menuCan)
            menuNote = "This backend serves no model menu; showing the catalog.";
        else if (app.modelMenu.loaded && tuning && tuning->harness.empty())
            menuNote = "The server named no harness for this conversation; showing the catalog.";
        else if (app.modelMenu.loaded)
            menuNote = "The server's menu has no row for this harness; showing the catalog.";
        else if (!app.modelMenu.error.empty())
            menuNote = "The server did not answer for its menu; showing the catalog.";
        else if (app.modelMenu.inFlight.valid() &&
                 model::ModelMenuCache::same(app.modelMenu.inFlightFor,
                                             std::weak_ptr<const api::Client>(app.client)))
            menuNote = "Asking the server for its menu\xe2\x80\xa6";
        else if (app.modelMenu.deferred_for_capacity())
            menuNote = "Waiting for room to ask the server for its menu; showing the catalog.";
        else
            menuNote = "The server has not been asked for its menu yet; showing the catalog.";
    }
    // Effort rows: the CURRENT model's own menu when the server gave one
    // (the reference's `models.first{key}.efforts`), else the flat ladder.
    {
        const std::string currentKey = tuning ? tuning->requested : std::string();
        if (menuRow != nullptr)
            for (const auto& m : menuRow->models)
                if (m.key == currentKey && !m.efforts.empty()) {
                    effortTokens = m.efforts;
                    effortDefaultFromMenu = m.effort_default;
                }
        if (effortTokens.empty())
            for (const auto& l : hanabi::effort::all()) effortTokens.emplace_back(l.id);
    }

    // Measured from the capture, in pt from the panel's top edge: header
    // text centre 18.5; hairlines at 36, 131, 283; model rows centred
    // 54/74/94/114 and effort rows 166..266 (pitch 20); "Effort" centre
    // 147.5; "Harness" 301.5; the Native row 321; the note's two lines
    // 339 and 349.5; panel 365 tall for 3 models. The stack below lands
    // every one of those.
    constexpr float kPopW = 320.0f;
    constexpr float kInset = 16.0f;
    constexpr float kPadTop = 8.0f;
    constexpr float kPadBottom = 10.0f;
    constexpr float kRowH = 23.0f;
    constexpr float kHeadH = 23.0f;     // "Model" line, capsule + info at right
    constexpr float kRuleH = 15.0f;     // hairline slot; the line at +7
    constexpr float kLineH = 16.0f;     // restriction / footnote line
    constexpr float kNoteGap = 3.0f;    // above the harness note
    constexpr float kNoteLineH = 11.0f; // nano line pitch 10.5, rounded up
    constexpr float kGlyphX = 12.5f;
    constexpr float kGlyphW = 8.0f;
    constexpr float kLabelX = 30.0f;
    const float innerW = kPopW - kInset * 2.0f;
    const bool hasFootnote = inFlight || refused || unconfirmed;
    // Three states, as the reference has them: a known kind by its
    // display name; a kind this build has no name for, shown as the wire
    // token itself (never guessed at); an attach that did not carry one
    // -- "Not yet known" (ModelPopover.swift :483). No default to Native.
    const std::string harnessName =
        !session && app.newThreadHarness.empty()
            ? std::string("Server default")
        : tuning && !tuning->harness.empty()
            ? hanabi::harness::display_name(tuning->harness)
            : std::string("Not yet known");
    const bool harnessKnown = tuning && !tuning->harness.empty();
    const std::vector<std::string> noteLines = {
        "The harness owns this session's runtime, so it can't change",
        "after the first message. Choose it when you start a session.",
    };
    std::vector<std::string> familyNames;
    for (const auto& fam : hanabi::models::families())
        for (const auto& m : modelRows)
            if (hanabi::models::family(m.id,m.name)==fam) { familyNames.push_back(fam); break; }
    const std::string page = app.modelMenuPage;
    const auto row_h = [](bool subtitle){ return subtitle ? 35.0f : 23.0f; };
    const std::string resolvedForHeight = tuning ? app.modelMenu.resolved_model(tuning->harness,tuning->requested) : "";
    const bool automaticOn = tuning && tuning->selection=="automatic";
    const bool automaticOffered = menuRow && menuRow->automatic;
    float contentH = 0;
    if (providerChat) {
        contentH = kHeadH + kRuleH +
                   row_h(false) * static_cast<float>(providerModels.size()) +
                   (providerModelsTotal > providerModels.size() ? kLineH : 0.0f);
    } else if (page.empty()) {
        if (automaticOffered) contentH += row_h(automaticOn && !resolvedForHeight.empty());
        for (const auto& fam: familyNames) {
            bool running=false; for(auto&m:modelRows) if(m.id==resolvedForHeight&&hanabi::models::family(m.id,m.name)==fam)running=true;
            contentH += row_h(running);
        }
        contentH += kRuleH + row_h(true)*2.0f;
        // Fast row only where running model offers it
        if (menuRow) for(auto&m:menuRow->models) if(m.key==resolvedForHeight&&m.fast) contentH+=row_h(false);
    } else if (page=="Effort") {
        contentH = kHeadH + kRuleH + row_h(false)*static_cast<float>(effortTokens.size()+1);
    } else if (page=="Harness") {
        int n=session?0:1; for(auto&h:app.modelMenu.menu.harnesses) if(h.offered)++n; if(n==0)n=1;
        contentH = kHeadH + kRuleH + row_h(false)*static_cast<float>(n) + kNoteGap + kNoteLineH*2.0f;
    } else {
        int n=0; bool def=false;
        for(auto&m:modelRows) if(hanabi::models::family(m.id,m.name)==page){++n; if(m.id==resolvedForHeight)def=true;}
        contentH = kHeadH + kRuleH + row_h(false)*static_cast<float>(n) + (def?kRuleH+row_h(false):0.0f);
    }
    const float popH = kPadTop + (restriction.empty()?0:kLineH) + (menuNote.empty()?0:kLineH) +
                       contentH + (hasFootnote?kLineH:0) + kPadBottom;

    // The panel's ground is the reference's `paneColors.header`
    // (headerBg, #171F2A; the capture reads #191f29) -- hanabi's
    // chrome::sidebar(), not the raised panel_bg_2 the other popovers use.
    const theme::Color ground = theme::chrome::sidebar();
    // The reference's `paneColors.hairline` on that ground reads #434952
    // in the capture -- brighter than hanabi's border token (#262F38,
    // the rail's hairline). Derived, not a new token: mutedText at 35 %
    // over the ground lands on #404A55 (the capture's #434952 within
    // the 1x read); theme.h is not this change's to extend.
    theme::Color hairInk = theme::text_secondary();
    hairInk.a = static_cast<unsigned char>(255 * 0.35f);
    const theme::Color hairline = theme::over(hairInk, ground);
    const auto previousSurface = ctx.theme.surface;
    ctx.theme.surface = ground;
    // imm::popover builds its panel with inherit_from(config), which
    // carries colours and fonts but NOT padding: the panel keeps
    // surface::menu's 4pt. The measured insets (8 top, 12 sides, 10
    // bottom) live on an inner column instead.
    auto pop = afterhours::ui::imm::popover(
        ctx, popRoot, anchor, app.modelPopoverOpen,
        afterhours::ui::overlay::Placement::Above,
        hanabi::surface::menu(kPopW, popH, 7)
            .with_custom_background(ground)
            .with_padding(Padding{})
            .with_debug_name("model_popover"));
    ctx.theme.surface = previousSurface;
    if (!pop) return;
    app.modelMenuPanelId = static_cast<long long>(pop.ent().id);
    publish_popover_occluder(pop.ent());
    auto column = div(ctx, mk(pop.ent(), 899),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(kPopW), pixels(popH)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_padding(Padding{.top = pixels(kPadTop), .right = pixels(kInset),
                                  .bottom = pixels(kPadBottom), .left = pixels(kInset)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_render_layer(1008)
            .with_debug_name("model_popover_column"));
    Entity& col = column.ent();

    int key = 900;
    const auto text_line = [&](const std::string& text, theme::Color color, float h,
                               float fontSize, const char* name, bool emphasis = false) {
        auto cfg = hanabi::ui::built_config(ComponentConfig{}
                       .with_label(text)
                       .with_size(ComponentSize{pixels(innerW), pixels(h)})
                       .with_transparent_bg()
                       .with_custom_text_color(color)
                       .with_font_size(fontSize)
                       .with_alignment(TextAlignment::Left)
                       .with_debug_name(name));
        if (emphasis) cfg.with_font_weight(theme::type::EMPHASIS);
        return div(ctx, mk(col, key++), cfg);
    };
    const auto rule = [&](const char* name) {
        div(ctx, mk(col, key++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(innerW), pixels(kRuleH)})
                .with_transparent_bg()
                .with_render_layer(1008)
                .with_on_draw_fg([hairline](RectangleType r) {
                    // The line sits at +7 of the 15pt slot (measured 36 of
                    // a slot that starts at 29), not centred.
                    afterhours::draw_rectangle(
                        RectangleType{r.x, std::round(r.y + 7.0f), r.width, 1.0f},
                        hairline);
                })
                .with_debug_name(name));
    };
    // A small stroked capsule with a word in it, drawn at the right edge of
    // the line it belongs to (the header's `default`, the harness's
    // `Locked`); optional glyph painted before the word.
    const auto capsule_at_right = [&](Entity& line, const std::string& word,
                                      bool lockGlyph, const char* name) {
        const float textW = std::ceil(theme::text_px(word.c_str(), theme::type::NANO));
        const float glyphRoom = lockGlyph ? 14.0f : 0.0f;
        const float w = textW + 12.0f + glyphRoom;
        auto cap = div(ctx, mk(line, 1),
            ComponentConfig{}
                .with_label(word)
                .with_size(ComponentSize{pixels(w), pixels(16.0f)})
                .with_absolute_position()
                .with_translate(innerW - w - (lockGlyph ? 0.0f : 18.0f), 4.0f)
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::NANO)
                .with_alignment(TextAlignment::Left)
                .with_render_layer(1009)
                .with_on_draw_fg([lockGlyph, hairline](RectangleType r) {
                    afterhours::draw_rectangle_rounded_lines(
                        RectangleType{r.x, r.y, r.width, r.height}, 0.5f, 8,
                        hairline, std::bitset<4>().set());
                    if (lockGlyph) {
                        // A lock: body + shackle, 6x7 at the left inset.
                        const float x = r.x + 5.0f, y = r.y + 4.0f;
                        afterhours::draw_rectangle(RectangleType{x, y + 3.0f, 6.0f, 4.0f},
                                                   theme::text_secondary());
                        afterhours::draw_ring(x + 3.0f, y + 2.5f, 1.5f, 2.5f, 32,
                                              theme::text_secondary());
                    }
                })
                .with_debug_name(name));
        // A label ignores padding (gap #75): the word is moved by its
        // inset so the lock has its room.
        if (cap.ent().has<afterhours::ui::HasLabel>()) {
            cap.ent().get<afterhours::ui::HasLabel>().set_text_inset(
                Vector2Type{6.0f + glyphRoom, 0.0f});
            cap.ent().get<afterhours::ui::HasLabel>().text_x_offset = 1.0f + glyphRoom;
        }
    };

    if (!restriction.empty())
        text_line(restriction, theme::text_faint(), kLineH, theme::type::NANO,
                  "model_popover_restriction");
    if (!menuNote.empty())
        text_line(menuNote, theme::text_faint(), kLineH, theme::type::NANO,
                  "model_popover_menu_note");
    // navigation row: mark, title over an optional subtitle, chevron.
    int navKey = 500;
    const auto nav = [&](const std::string& title, const std::string& subtitle,
                         const std::string& name, const std::string& target,
                         bool back=false) -> Entity& {
        const float h = subtitle.empty() ? 23.0f : 35.0f;
        auto row = button(ctx, mk(col, navKey++), ComponentConfig{}
            .with_size(ComponentSize{pixels(innerW),pixels(h)})
            .with_flex_direction(FlexDirection::Row).with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_padding(Padding{.top=pixels(4),.bottom=pixels(4)})
            .with_transparent_bg().with_custom_hover_bg(theme::hover_over(ground))
            .with_corner_radius(6.0f).with_click_activation(ClickActivationMode::Press)
            .with_render_layer(1008).with_debug_name(name));
        row.ent().addComponentIfMissing<afterhours::ui::InFocusCluster>();
        div(ctx,mk(row.ent(),1),ComponentConfig{}
            .with_size(ComponentSize{pixels(16),pixels(16)}).with_margin(Margin{.right=pixels(10)})
            .with_transparent_bg().with_on_draw_fg([back,title](RectangleType r){
                if(back){ float cx=r.x+r.width*.5f,cy=r.y+r.height*.5f; afterhours::draw_line_ex({cx+2,cy-4},{cx-2,cy},1.4f,theme::text_secondary()); afterhours::draw_line_ex({cx-2,cy},{cx+2,cy+4},1.4f,theme::text_secondary()); return; }
                const float cx=r.x+r.width*.5f, cy=r.y+r.height*.5f;
                if(title=="Automatic"){ hanabi::icons::draw_at("brand",cx,cy,13.0f,theme::accent()); return; }
                // A navigation row isn't a choice, so it doesn't wear a
                // radio. The reference gives each family and both settings
                // rows their own mark; empty circles made all five look
                // like unselected models.
                if(title=="Claude"){
                    const float w=theme::text_px("AI",theme::type::NANO,theme::type::EMPHASIS);
                    afterhours::draw_text("AI",cx-w*.5f,cy-theme::type::NANO*.5f,
                                          theme::type::NANO,theme::text_secondary());
                    return;
                }
                const char* icon = title=="GPT" ? "atom"
                                 : title=="Aurora" ? "brand"
                                 : title=="Gemini" ? "skills"
                                 : title=="Effort" ? "brain"
                                 : title=="Harness" ? "cpu" : "node";
                if(!hanabi::icons::draw_at(icon,cx,cy,16.0f,theme::text_secondary()))
                    afterhours::draw_ring(cx,cy,4.0f,5.0f,32,theme::text_faint());
            }).with_debug_name(name+"_mark"));
        auto words=div(ctx,mk(row.ent(),2),ComponentConfig{}
            .with_size(ComponentSize{pixels(innerW-42.0f),children()})
            .with_flex_direction(FlexDirection::Column).with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg().with_debug_name(name+"_words"));
        div(ctx,mk(words.ent(),1),ComponentConfig{}.with_label(title)
            .with_size(ComponentSize{percent(1.0f),pixels(15)}).with_transparent_bg()
            .with_custom_text_color(theme::text_primary()).with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Left).with_debug_name(name+"_title"));
        if(!subtitle.empty())
            div(ctx,mk(words.ent(),2),ComponentConfig{}.with_label(subtitle)
                .with_size(ComponentSize{percent(1.0f),pixels(12)}).with_margin(Margin{.top=pixels(1)})
                .with_transparent_bg().with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::NANO).with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis).with_debug_name(name+"_subtitle"));
        if(!back) div(ctx,mk(row.ent(),3),ComponentConfig{}
            .with_size(ComponentSize{pixels(16),pixels(16)}).with_transparent_bg()
            .with_on_draw_fg([](RectangleType r){
                float cx=r.x+r.width*.5f,cy=r.y+r.height*.5f;
                afterhours::draw_line_ex({cx-2,cy-4},{cx+2,cy},1.4f,theme::text_faint());
                afterhours::draw_line_ex({cx+2,cy},{cx-2,cy+4},1.4f,theme::text_faint());
            }).with_debug_name(name+"_chevron"));
        hanabi::a11y::describe(row.ent(),{.value=title+(subtitle.empty()?"":", "+subtitle),.role=hanabi::a11y::Role::Button});
        hanabi::ui::act_on_press(row,[&app,target]{ app.modelMenuPage=target; app.modelMenuStayOpen=true; });
        return row.ent();
    };
    // One choice row: radio, label, optional right-aligned detail; the
    // press captures the session id NOW so a pane switch between press
    // and echo cannot redirect the change. Rows that cannot act are drawn
    // muted and their press does nothing.
    int rowKey = 0;
    const auto choice = [&](const std::string& label, bool current,
                            const std::string& detail, const std::string& name,
                            api::SessionOptionsPatch patch) {
        const bool disabled = !canChange && !current;
        // No fill band: the reference's row is radio + ink only, and a
        // hover is the plain row hover. Lit = primary ink + accent radio.
        auto row = button(
            ctx, mk(col, rowKey++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(innerW), pixels(kRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_justify_content(JustifyContent::FlexEnd)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                .with_roundness(0.0f)
                .with_click_activation(ClickActivationMode::Press)
                .with_render_layer(1008)
                .with_label(label)
                .with_font_size(theme::type::SM)
                // Measured at 2x on the reference: the LIT row's stems
                // are 3px against 2px on a muted row -- the semibold face
                // (`the reference appTheme.Font.bodyEmphasis`); ours was regular.
                .with_font_weight(current ? theme::type::EMPHASIS
                                          : afterhours::colors::FontWeight::Regular)
                .with_alignment(TextAlignment::Left)
                .with_custom_text_color(current ? theme::text_primary()
                                                : (disabled ? theme::text_faint()
                                                            : theme::text_secondary()))
                .with_on_draw_fg([current, canChange](RectangleType r) {
                    // A true circle, 8pt: a 1pt ring and a 2pt dot when
                    // lit. 64 segments -- 24 at 4pt radius reads as a
                    // rounded square at 2x (the first pair showed it);
                    // sub-pixel centre kept (DrawCircle truncates to int).
                    const float cx = r.x + kGlyphX + kGlyphW * 0.5f;
                    const float cy = r.y + r.height * 0.5f;
                    const theme::Color c =
                        current ? theme::accent()
                                : (canChange ? theme::text_secondary()
                                             : theme::text_faint());
                    afterhours::draw_ring(cx, cy, 3.0f, 4.0f, 64, c);
                    if (current) afterhours::draw_circle_v(Vector2Type{cx, cy}, 2.0f, c);
                })
                .with_debug_name(name));
        row.ent().get<afterhours::ui::HasLabel>().set_text_inset(
            Vector2Type{kLabelX, 0.0f});
        row.ent().get<afterhours::ui::HasLabel>().text_x_offset = 7.0f;  // inset and offset add; 30+25 put labels 18pt right of nav rows
        // The keyboard reaches a row: it is a focusable button in the
        // panel's subtree (focus inside the panel keeps it open), Tab walks
        // it, Enter presses it; a row that cannot act loses its listener
        // below and with it its place in the walk.
        row.ent().addComponentIfMissing<afterhours::ui::InFocusCluster>();
        if (!detail.empty()) {
            // The resolved value, right-aligned on the SAME line: the row
            // is a right-justified flex row, so this one child sits at the
            // inset. Nano, muted (the capture's "Opus 5" / "high").
            const float w = std::ceil(theme::text_px(detail.c_str(), theme::type::NANO)) + 10.0f;
            // The pair read the value ~3pt low against the row's label:
            // the nano text is centred in a 20pt box while the reference
            // aligns it to the body's baseline. A 14pt box, top-aligned
            // in the row, lifts it onto the same line.
            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_label(detail)
                    .with_size(ComponentSize{pixels(w), pixels(kRowH - 6.0f)})
                    .with_margin(Margin{.bottom = pixels(6.0f)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::NANO)
                    .with_alignment(TextAlignment::Right)
                    .with_debug_name(name + "_detail"));
        }
        const std::string spoken = label + (detail.empty() ? "" : ", " + detail) +
                                   (current ? ", selected" : "") +
                                   (disabled ? ", unavailable" : "");
        hanabi::a11y::describe(row.ent(), {.value = spoken,
                                           .role = hanabi::a11y::Role::Button,
                                           .enabled = !disabled,
                                           .selected = current});
        // A row that cannot act has NO listener: a press on it is a press
        // on the panel (nothing happens, the panel stays), not a click
        // that goes nowhere. The current row keeps its listener -- the
        // keyboard walks it -- and its press is a no-op by design (asking
        // the server for the state it already holds is the reference's
        // no-op too).
        if (disabled) {
            row.ent().removeComponentIfExists<afterhours::ui::HasClickListener>();
            return;
        }
        const int paneAt = pane_index(app, ownPane);
        hanabi::ui::act_on_press(
            row, [&app, current, sessionId, paneAt, patch] {
                if (current) return;
                if (sessionId.empty()) {
                    if (patch.model.has_value())
                        Settings::get().set_default_model(
                            patch.model->has_value() ? **patch.model : "default");
                    if (patch.effort.has_value())
                        Settings::get().set_default_effort(
                            patch.effort->has_value() ? **patch.effort : "");
                    app.newThreadSelection = patch.selection;
                    if (patch.fast) app.newThreadFast = *patch.fast;
                    app.modelPopoverOpen = false;
                    return;
                }
                app.requestSessionOptions =
                    AppComponent::SessionOptionsAsk{sessionId, paneAt, patch};
                app.modelPopoverOpen = false;
            });
    };

    if (providerChat) {
        text_line("Model", theme::text_primary(), kHeadH, theme::type::SM,
                  "model_popover_title", true);
        rule("model_popover_rule_a");
        const std::string current = tuning ? tuning->requested : std::string();
        for (const std::string& m : providerModels)
            choice(m, m == current, "", "model_row_" + m,
                   api::SessionOptionsPatch::set_model(m));
        if (providerModelsTotal > providerModels.size())
            text_line(std::to_string(providerModelsTotal - providerModels.size()) +
                          " more models aren't shown. Narrow \"models\" in "
                          ".settings.json.",
                      theme::text_faint(), kLineH, theme::type::NANO,
                      "model_popover_more");
        if (refused)
            text_line("Refused: " + app.tuningOutcomeText,
                      theme::status_review(), kLineH, theme::type::NANO,
                      "model_popover_footnote");
        return;
    }
    const bool modelPinned = tuning && tuning->model_pinned;
    const std::string resolvedModel = resolvedForHeight;
    const std::string effortPin = tuning ? tuning->requested_effort : std::string();
    const std::string effortResolved = !effortPin.empty() ? effortPin
        : !effortDefaultFromMenu.empty() ? effortDefaultFromMenu
        : std::string(hanabi::effort::default_id());
    if (page.empty()) {
        // No title. Automatic, families, then Effort and Harness.
        if (automaticOffered) {
            if (automaticOn) {
                // Current Automatic is a row, not a drill target.
                nav("Automatic", resolvedModel.empty()?"":"Last routed to "+hanabi::models::display_name(resolvedModel),
                    "model_row_automatic", "");
            } else {
                choice("Automatic", false, "", "model_row_automatic", api::SessionOptionsPatch::automatic());
            }
        }
        for (const auto& fam : familyNames) {
            std::string sub;
            for (auto&m:modelRows) if(m.id==resolvedModel&&hanabi::models::family(m.id,m.name)==fam) sub=m.name;
            nav(fam, sub, "model_family_"+fam, fam);
        }
        rule("model_popover_rule_b");
        nav("Effort", effortPin.empty() ? "Default ("+effortResolved+")" : effortPin, "effort_section", "Effort");
        nav("Harness", harnessName, "harness_section", "Harness");
        if (menuRow) for(auto&m:menuRow->models) if(m.key==resolvedModel&&m.fast)
            choice("Fast mode (2x token price)", tuning&&tuning->fast, "", "model_fast",
                   api::SessionOptionsPatch::set_fast(!(tuning&&tuning->fast)));
    } else {
        // Back header replaces the menu in the same 320pt panel.
        Entity& back = nav(page, "", "model_back", "", true);
        (void)back;
        rule("model_popover_rule_a");
        if (page=="Effort") {
            int filled=0; for(std::size_t i=0;i<effortTokens.size();++i) if(effortTokens[i]==effortResolved) filled=int(i)+1;
            const int total=int(effortTokens.size());
            div(ctx,mk(back,9),ComponentConfig{}
                .with_size(ComponentSize{pixels(float(total)*6.0f-2.0f),pixels(8)})
                .with_absolute_position().with_translate(innerW-(float(total)*6.0f-2.0f),7.0f)
                .with_transparent_bg().with_on_draw_fg([filled,total](RectangleType r){
                    theme::Color dim=theme::text_secondary(); dim.a=static_cast<unsigned char>(dim.a*0.3f);
                    for(int i=0;i<total;++i) afterhours::draw_rectangle_rounded(
                        RectangleType{r.x+float(i)*6.0f,r.y,4.0f,8.0f},0.25f,4,i<filled?theme::accent():dim);
                }).with_debug_name("effort_meter"));
            for(auto&t:effortTokens) choice(t, effortPin==t, "", "effort_row_"+t, api::SessionOptionsPatch::set_effort(t));
            choice("Default", tuning&&effortPin.empty(), tuning?effortResolved:"", "effort_row_default", api::SessionOptionsPatch::unset_effort());
        } else if (page=="Harness") {
            bool any=false;
            if (!session) {
                any = true;
                const auto harness_choice = [&](const std::string& label,
                                                const std::string& token,
                                                const std::string& name) {
                    const bool cur = app.newThreadHarness == token;
                    auto row=button(ctx,mk(col,key++),ComponentConfig{}
                        .with_label(label)
                        .with_size(ComponentSize{pixels(innerW),pixels(23)})
                        .with_transparent_bg().with_custom_hover_bg(theme::hover_over(ground))
                        .with_custom_text_color(cur?theme::text_primary():theme::text_secondary())
                        .with_font_size(theme::type::SM).with_alignment(TextAlignment::Left)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_on_draw_fg([cur](RectangleType r){
                            if(!cur)return; float x=r.x+10,cy=r.y+r.height*.5f;
                            afterhours::draw_line_ex({x,cy},{x+3,cy+3},1.5f,theme::accent());
                            afterhours::draw_line_ex({x+3,cy+3},{x+8,cy-4},1.5f,theme::accent());
                        }).with_debug_name(name));
                    row.ent().get<afterhours::ui::HasLabel>().set_text_inset(Vector2Type{kLabelX,0});
                    row.ent().get<afterhours::ui::HasLabel>().text_x_offset=7.0f;
                    hanabi::ui::act_on_press(row,[&app,token]{
                        app.newThreadHarness=token;
                        app.modelMenuPage.clear();
                        app.modelMenuStayOpen=true;
                    });
                };
                harness_choice("Server default", "", "harness_row_default");
                for(auto&h:app.modelMenu.menu.harnesses) if(h.offered)
                    harness_choice(hanabi::harness::display_name(h.harness) +
                                       (h.harness.rfind("codex",0)==0 ? "  ·  Experimental" : ""),
                                   h.harness, "harness_row_"+h.harness);
            } else for(auto&h:app.modelMenu.menu.harnesses) if(h.offered){
                any=true;
                // The session's harness is locked; offered kinds are the
                // deployment's list, never a guessed pick list.
                auto row=div(ctx,mk(col,key++),ComponentConfig{}
                    .with_label(hanabi::harness::display_name(h.harness))
                    .with_size(ComponentSize{pixels(innerW),pixels(23)}).with_transparent_bg()
                    .with_custom_text_color(tuning&&tuning->harness==h.harness?theme::text_primary():theme::text_faint())
                    .with_font_size(theme::type::SM).with_alignment(TextAlignment::Left)
                    .with_on_draw_fg([cur=tuning&&tuning->harness==h.harness](RectangleType r){
                        if(!cur)return; float x=r.x+10,cy=r.y+r.height*.5f;
                        afterhours::draw_line_ex({x,cy},{x+3,cy+3},1.5f,theme::accent());
                        afterhours::draw_line_ex({x+3,cy+3},{x+8,cy-4},1.5f,theme::accent());
                    }).with_debug_name(tuning&&tuning->harness==h.harness?"harness_row":"harness_row_"+h.harness));
                row.ent().get<afterhours::ui::HasLabel>().set_text_inset(Vector2Type{kLabelX,0});
                row.ent().get<afterhours::ui::HasLabel>().text_x_offset=7.0f;
            }
            if(!any){
                auto row=div(ctx,mk(col,key++),ComponentConfig{}.with_label(harnessName)
                    .with_size(ComponentSize{pixels(innerW),pixels(23)}).with_transparent_bg()
                    .with_custom_text_color(theme::text_primary()).with_font_size(theme::type::SM)
                    .with_debug_name("harness_row"));
                row.ent().get<afterhours::ui::HasLabel>().set_text_inset(Vector2Type{kLabelX,0});
            }
            div(ctx,mk(col,key++),ComponentConfig{}.with_size(ComponentSize{pixels(innerW),pixels(kNoteGap)})
                .with_transparent_bg().with_debug_name("harness_note_gap"));
            for(std::size_t i=0;i<noteLines.size();++i)
                text_line(noteLines[i],theme::text_faint(),kNoteLineH,theme::type::NANO,i==0?"harness_note":"harness_note_2");
        } else {
            for(auto&m:modelRows) if(hanabi::models::family(m.id,m.name)==page)
                choice(m.name, tuning&&modelPinned&&resolvedModel==m.id, "", "model_row_"+m.id,
                       api::SessionOptionsPatch::set_model(m.id));
            bool def=false; for(auto&m:modelRows) if(m.id==resolvedModel&&hanabi::models::family(m.id,m.name)==page)def=true;
            if(def){
                rule("model_popover_rule_c");
                choice("Default", tuning&&!modelPinned&&!automaticOn,
                       resolvedModel.empty()?"":hanabi::models::display_name(resolvedModel),
                       "model_row_default", api::SessionOptionsPatch::unset_model());
            }
        }
    }
    if (inFlight) text_line("Waiting for the server to confirm.",theme::text_faint(),kLineH,theme::type::NANO,"model_popover_footnote");
    else if (refused) text_line("Refused: "+app.tuningOutcomeText,theme::status_review(),kLineH,theme::type::NANO,"model_popover_footnote");
    else if (unconfirmed) text_line("Sent, but not confirmed: "+app.tuningOutcomeText,theme::status_review(),kLineH,theme::type::NANO,"model_popover_footnote");
    (void)capsule_at_right; (void)harnessKnown;
}

void MainPaneSystem::drive_ask_keyboard(UIContext<InputAction>& ctx, AppComponent& app,
                        const api::PendingAsk& ask, Entity* body,
                        bool widgetOwnsEnter, bool keysLive) {
    if (!keysLive) return;
    if (hanabi::keys::cmd_down() || hanabi::keys::shift_down() ||
        hanabi::keys::ctrl_down() || hanabi::keys::option_down())
        return;
    if (!app.askState.busyId.empty()) return;
    auto& cursor = app.askState.cursor_for(ask.id());
    auto& answer = app.askState.answer_for(ask.id());
    const bool editing = ecs::any_text_field_focused();
    if (!editing) {
        if (app.arrow == ArrowIntent::Ask) {
            const bool moved =
                hanabi::keys::pressed(hanabi::keys::kDown) ||
                hanabi::keys::pressed(hanabi::keys::kUp);
            if (hanabi::keys::pressed(hanabi::keys::kDown))
                hanabi::ask::move_cursor(ask, &cursor, 1);
            if (hanabi::keys::pressed(hanabi::keys::kUp))
                hanabi::ask::move_cursor(ask, &cursor, -1);
            if (moved && cursor.set()) {
                if (body != nullptr)
                    scroll_ask_cursor_into_view(
                        *body, "ask_option_" + cursor.question + "_" +
                                   std::to_string(hanabi::ask::option_index(
                                       ask, cursor)));
                if (const afterhours::EntityID rowId =
                        ask_row_id(cursor.question, cursor.option))
                    ctx.set_focus(rowId);
            }
        }
        if (hanabi::keys::pressed(hanabi::keys::kSpace))
            hanabi::ask::toggle_at_cursor(ask, cursor, &answer);
    }
    if (app.activate == ActivateIntent::Ask && !widgetOwnsEnter) {
        askEnterRow_ = ask_row_id(cursor.question, cursor.option);
        // "Is anything still unanswered" is the whole form's question;
        // the cursor can only be on this page's rows either way.
        const api::PendingAsk* wholeAsk = open_ask_full(app);
        const api::PendingAsk& intentAsk =
            wholeAsk != nullptr && wholeAsk->id() == ask.id() ? *wholeAsk : ask;
        switch (hanabi::ask::return_intent(
            intentAsk, answer, editing ? hanabi::ask::Cursor{} : cursor)) {
            case hanabi::ask::ReturnIntent::Submit: {
                // On a paged form Return does what the primary button
                // says: Next turns the page, Submit sends the whole form.
                const api::PendingAsk* whole = open_ask_full(app);
                const api::PendingAsk& sendable =
                    whole != nullptr && whole->id() == ask.id() ? *whole : ask;
                const int at = ask_page(app, sendable);
                if (hanabi::ask::primary_action(sendable, at) ==
                    hanabi::ask::Primary::Next) {
                    app.askState.pages[ask.id()] = at + 1;
                    cursor.clear();
                    askFocusPrimary_ = true;
                } else {
                    submit_ask(app, sendable, api::AskAction::Accept);
                }
                break;
            }
            case hanabi::ask::ReturnIntent::PickAtCursor:
                if (!editing)
                    hanabi::ask::toggle_at_cursor(ask, cursor, &answer);
                break;
            case hanabi::ask::ReturnIntent::Ignore:
                break;
        }
    }
}

void MainPaneSystem::render_ask_card(UIContext<InputAction>& ctx,
                     afterhours::ui::imm::ElementResult& bar,
                     AppComponent& app, float gutter) {
    const api::PendingAsk* found = open_ask(app);
    // Every pane draws its card, but the global keyboard flags still
    // describe the focused pane: a waiting card next door shouldn't
    // stop bare typing from reaching this pane's composer.
    const bool focusedPane = ask_pane_cursor().focused;
    if (focusedPane) app.askOnScreen = found != nullptr;
    if (found == nullptr) {
        if (focusedPane) app.askFocused = false;
        return;
    }
    const api::PendingAsk& ask = *found;
    // `ask` is the PAGE (one question of a paged form); `full` is what
    // sends and what "anything left unanswered" reads.
    const api::PendingAsk& full = *open_ask_full(app);
    const bool pagedForm = hanabi::ask::paged(full);
    const int page = ask_page(app, full);
    const bool reviewPage = hanabi::ask::is_review(full, page);
    const std::string askId = ask.id();
    const bool busy = app.askState.busyId == askId;
    const bool approval = ask.kind == api::AskKind::Approval;
    auto& answer = app.askState.answer_for(askId);
    auto& cursor = app.askState.cursor_for(askId);
    const bool blocked = hanabi::ask::submit_blocked(full, answer);
    const bool answerable = ask_can_resolve(app);
    const bool showNote = ask_note_shown(app, ask);
    const float cardW = ask_card_w(app);
    const float textW = ask_text_w(app);
    const float bodyTextW = ask_body_text_w(app, ask);
    const int inputLines = ask_input_lines(ask, bodyTextW);
    const auto& metrics = ask_metrics(ask, bodyTextW);
    const AskLayout layout = ask_layout(app, ask);
    const int messageLines = layout.messageLines;
    askRowIds_.clear();
    const float chromeH = layout.chromeH;
    const float bodyNaturalH = layout.bodyNaturalH;
    const float bodyH = layout.bodyH;
    bool clicked = false;

    auto card = div(ctx, mk(bar.ent(), 7),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(cardW),
                                     pixels(chromeH + bodyH)})
            .with_margin(Margin{.top = pixels(8), .left = pixels(gutter)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_padding(Padding{.top = pixels(hanabi::ask::kPad),
                                  .right = pixels(hanabi::ask::kPad),
                                  .bottom = pixels(hanabi::ask::kPad),
                                  .left = pixels(hanabi::ask::kPad)})
            .with_custom_background(theme::panel_bg_2())
            .with_border(theme::accent(), pixels(1.0f))
            .with_corner_radius(hanabi::ask::kCorner)
            .with_debug_name("ask_card"));

    hanabi::prof::tick("ask.cards_drawn");
    if (bodyNaturalH > bodyH) hanabi::prof::tick("ask.cards_scrolling");

    const auto* asks = app.asks_for(ask_pane(app).openSession->summary.id);
    std::string head = hanabi::ask::head_text(ask);
    if (asks != nullptr && asks->size() > 1)
        head += "  ·  " + std::to_string(open_ask_index(app) + 1) +
                " of " + std::to_string(asks->size());
    if (!ask.tool.empty()) head += "  ·  " + ask.tool;
    div(ctx, mk(card.ent(), 1),
        ComponentConfig{}
            .with_label(head)
            .with_size(ComponentSize{percent(1.0f),
                                     pixels(hanabi::ask::kHeadH)})
            .with_transparent_bg()
            .with_custom_text_color(theme::accent())
            .with_font_size(ask_px())
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_debug_name("ask_head"));

    render_ask_wrapped(ctx, card.ent(), 2, ask.message, messageLines, textW,
                       hanabi::ask::message_h(ask_scale()), theme::text_primary(),
                       "ask_message");

    const bool tooShort = layout.tooShort;

    const auto* tabStrip = find_singleton<TabStripComponent>();
    const bool tabMenu = tabStrip != nullptr && tabStrip->menuOpen;
    const bool keysLive = focusedPane && ecs::ask_keys_live(app, tabMenu);
    const bool inputLive = ecs::ask_input_live(app, tabMenu);

    auto body = div(ctx, mk(card.ent(), 10),
        preset::ScrollPanel()
            .with_size(ComponentSize{percent(1.0f), pixels(bodyH)})
            .with_transparent_bg()
            .with_padding(Padding{.top = pixels(0),
                                  .right = pixels(textW - bodyTextW),
                                  .bottom = pixels(0),
                                  .left = pixels(0)})
            .with_debug_name("ask_body"));
    hanabi::apply_scroll_prefs(body.ent());

    auto content = div(ctx, mk(body.ent(), 11),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f),
                                     pixels(bodyNaturalH)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_debug_name("ask_body_content"));

    int key = 20;
    // The tab row of a paged form: one tab per question (a check when it
    // has an answer) and the Submit tab, which is the review page.
    if (pagedForm && !tooShort) {
        auto strip = div(ctx, mk(content.ent(), key++),
            ComponentConfig{}
                .with_size(ComponentSize{percent(1.0f),
                                         pixels(hanabi::ask::kTabsH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_debug_name("ask_tabs"));
        const int tabs = hanabi::ask::page_count(full);
        // Every tab stays inside the card: at a narrow width the row
        // shrinks to numbers (and R for the review page) rather than
        // pushing the last tabs -- the Submit one among them -- off the
        // card's edge.
        const float tabW = std::max(
            0.0f, (bodyTextW - 4.0f * static_cast<float>(tabs - 1)) /
                       static_cast<float>(tabs));
        const bool compactTabs = tabW < 64.0f;
        for (int t = 0; t < tabs; ++t) {
            const bool reviewTab = t == tabs - 1;
            std::string title;
            std::string dbg;
            if (reviewTab) {
                title = compactTabs ? "R" : "Submit";
                dbg = "ask_tab_submit";
            } else {
                const auto& q = full.questions[static_cast<std::size_t>(t)];
                title = std::to_string(t + 1);
                if (!compactTabs)
                    title += "  " + hanabi::ask::tab_title(q.prompt);
                if (hanabi::ask::answered(q, answer))
                    title += compactTabs ? "\xe2\x9c\x93" : "  \xe2\x9c\x93";
                dbg = "ask_tab_" + q.key;
            }
            const bool on = t == page;
            auto tab = button(ctx, mk(strip.ent(), t),
                ComponentConfig{}
                    .with_label(title)
                    .with_size(ComponentSize{pixels(tabW), pixels(24)})
                    .with_margin(Margin{.left = pixels(t == 0 ? 0.0f : 4.0f)})
                    .with_custom_background(on ? theme::accent_soft()
                                               : theme::Color{0, 0, 0, 0})
                    .with_border(on ? theme::accent() : theme::border_raised(),
                                 pixels(1.0f))
                    .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                    .with_custom_text_color(on ? theme::text_primary()
                                               : theme::text_secondary())
                    .with_font_size(ask_px())
                    .with_text_inset(compactTabs ? 0.0f : 6.0f,
                                     afterhours::ui::kTextInset)
                    .with_text_overflow(compactTabs ? TextOverflow::Clip
                                                    : TextOverflow::Ellipsis)
                    .with_corner_radius(6.0f)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_disabled(!inputLive)
                    .with_debug_name(dbg));
            if (tab && inputLive && t != page) {
                app.askState.pages[askId] = t;
                cursor.clear();
                clicked = true;
            }
        }
    }
    if (reviewPage && !tooShort) {
        // Every answer read back before anything is sent.
        for (std::size_t qi = 0; qi < full.questions.size(); ++qi) {
            const auto& q = full.questions[qi];
            const bool has = hanabi::ask::answered(q, answer);
            auto row = div(ctx, mk(content.ent(), key++),
                ComponentConfig{}
                    .with_size(ComponentSize{percent(1.0f),
                                             pixels(hanabi::ask::review_row_h(ask_scale()))})
                    .with_flex_direction(FlexDirection::Column)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_padding(Padding{.top = pixels(6)})
                    .with_transparent_bg()
                    .with_debug_name("ask_review_" + q.key));
            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_label(q.prompt)
                    .with_size(ComponentSize{percent(1.0f),
                                             pixels(hanabi::ask::note_h(ask_scale()))})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(ask_px())
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name("ask_review_prompt_" + q.key));
            div(ctx, mk(row.ent(), 2),
                ComponentConfig{}
                    .with_label(hanabi::ask::answer_summary(q, answer))
                    .with_size(ComponentSize{percent(1.0f),
                                             pixels(hanabi::ask::note_h(ask_scale()))})
                    .with_transparent_bg()
                    .with_custom_text_color(has ? theme::text_primary()
                                                : theme::text_secondary())
                    .with_font_size(ask_px())
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name("ask_review_answer_" + q.key));
        }
    }
    if (tooShort) {
        div(ctx, mk(content.ent(), key++),
            ComponentConfig{}
                .with_label("Too short to show the questions — make the "
                            "window taller.")
                .with_size(ComponentSize{percent(1.0f),
                                         pixels(hanabi::ask::note_h(ask_scale()))})
                .with_transparent_bg()
                .with_custom_text_color(theme::status_blocked())
                .with_font_size(ask_px())
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name("ask_too_short"));
    } else if (approval) {
        render_ask_wrapped(ctx, content.ent(), key, ask_input_text(ask),
                           inputLines, bodyTextW, hanabi::ask::note_h(ask_scale()),
                           theme::text_secondary(), "ask_approval_input",
                           /*selectable=*/true);
        key += inputLines;
    } else if (ask.schema_unreadable) {
        div(ctx, mk(content.ent(), key++),
            ComponentConfig{}
                .with_label("This build cannot draw the form this "
                            "question uses.")
                .with_size(ComponentSize{percent(1.0f),
                                         pixels(hanabi::ask::note_h(ask_scale()))})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(ask_px())
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name("ask_unreadable"));
    } else if (ask.questions.empty() && !reviewPage) {
        div(ctx, mk(content.ent(), key++),
            ComponentConfig{}
                .with_label("This one asks for nothing but an answer.")
                .with_size(ComponentSize{percent(1.0f),
                                         pixels(hanabi::ask::note_h(ask_scale()))})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(ask_px())
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name("ask_no_questions"));
    }

    for (std::size_t qi = 0;
         qi < ask.questions.size() && !approval && !tooShort; ++qi) {
        const api::AskQuestion& q = ask.questions[qi];
        const char* arity = q.control == api::AskControl::Single
                                ? "Pick one"
                                : (q.control == api::AskControl::Multi
                                       ? "Pick any"
                                       : "");
        const hanabi::ask::QuestionMetrics& qm =
            metrics[static_cast<std::size_t>(qi)];
        auto promptRow = div(ctx, mk(content.ent(), key++),
            ComponentConfig{}
                .with_size(ComponentSize{
                    percent(1.0f),
                    pixels(hanabi::ask::prompt_row_h(qm.prompt_lines, false, ask_scale()))})
                .with_margin(Margin{.top = pixels(hanabi::ask::kQuestionGap)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_debug_name("ask_prompt_row_" + q.key));
        auto promptCol = div(ctx, mk(promptRow.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{
                    pixels(bodyTextW - ask_arity_w(bodyTextW)),
                    pixels(hanabi::ask::prompt_row_h(qm.prompt_lines, false, ask_scale()))})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_debug_name("ask_prompt_" + q.key));
        render_ask_wrapped(ctx, promptCol.ent(), 1, q.prompt,
                           qm.prompt_lines,
                           bodyTextW - ask_arity_w(bodyTextW),
                           hanabi::ask::line_h(ask_scale()),
                           theme::text_secondary(),
                           "ask_prompt_line_" + q.key);
        if (*arity != '\0' && ask_arity_w(bodyTextW) > 0.0f)
            div(ctx, mk(promptRow.ent(), 2),
                ComponentConfig{}
                    .with_label(arity)
                    .with_size(ComponentSize{
                        pixels(ask_arity_w(bodyTextW)),
                        pixels(hanabi::ask::line_h(ask_scale()))})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(ask_px())
                    .with_alignment(TextAlignment::Right)
                    .with_debug_name("ask_arity_" + q.key));
        if (*arity != '\0' && ask_arity_w(bodyTextW) <= 0.0f)
            div(ctx, mk(content.ent(), key++),
                ComponentConfig{}
                    .with_label(arity)
                    .with_size(ComponentSize{
                        percent(1.0f),
                        pixels(hanabi::ask::line_h(ask_scale()))})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(ask_px())
                    .with_alignment(TextAlignment::Left)
                    .with_debug_name("ask_arity_" + q.key));

        if (q.control == api::AskControl::File && ask.file_answerable()) {
            // A file the reader picks rides the answer inline
            // (api/ask_file.h): Choose File..., then what was picked or
            // why it could not be.
            auto row = div(ctx, mk(content.ent(), key++),
                ComponentConfig{}
                    .with_size(ComponentSize{percent(1.0f), pixels(hanabi::ask::field_h(ask_scale()))})
                    .with_flex_direction(FlexDirection::Row)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_debug_name("ask_file_row_" + q.key));
            if (button(ctx, mk(row.ent(), 1),
                       ComponentConfig{}
                           .with_label("Choose File\xe2\x80\xa6")
                           .with_size(ComponentSize{pixels(110.0f), pixels(hanabi::ask::field_h(ask_scale()) - 4.0f)})
                           .with_custom_background(theme::panel_bg_2())
                           .with_border(theme::border_raised(), pixels(1.0f))
                           .with_corner_radius(6.0f)
                           .with_font_size(ask_px())
                           .with_disabled(!inputLive)
                           .with_debug_name("ask_file_pick_" + q.key))) {
                std::string path;
                if (const char* forced = std::getenv("HANABI_PICK_FILE_TEST");
                    forced != nullptr && *forced != '\0') {
                    path = forced;
                } else if (!hanabi::links::headless()) {
                    char buf[1024];
                    if (native_pick_file("Choose", buf, sizeof(buf))) path = buf;
                }
                if (!path.empty()) {
                    auto staged = api::ask_file::stage(ask, path);
                    if (staged.ok) {
                        answer.files[q.key] = std::move(staged.value);
                        answer.file_refusals.erase(q.key);
                    } else {
                        answer.files.erase(q.key);
                        answer.file_refusals[q.key] = staged.error;
                    }
                }
            }
            std::string shown = "No file chosen";
            bool refused = false;
            if (const auto f = answer.files.find(q.key); f != answer.files.end()) {
                const std::size_t kb = (f->second.size_bytes + 1023) / 1024;
                shown = f->second.name + " \xc2\xb7 " + std::to_string(kb) + " KB";
            } else if (const auto r = answer.file_refusals.find(q.key);
                       r != answer.file_refusals.end()) {
                shown = r->second;
                refused = true;
            }
            div(ctx, mk(row.ent(), 2),
                ComponentConfig{}
                    .with_label(shown)
                    .with_size(ComponentSize{percent(1.0f), pixels(hanabi::ask::field_h(ask_scale()))})
                    .with_margin(Margin{.left = pixels(8)})
                    .with_transparent_bg()
                    .with_custom_text_color(refused ? theme::ask_caveat_ink()
                                                    : theme::text_secondary())
                    .with_font_size(ask_px())
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name("ask_file_" + q.key));
            continue;
        }
        if (q.control == api::AskControl::File) {
            div(ctx, mk(content.ent(), key++),
                ComponentConfig{}
                    .with_label(ask.child_session.empty()
                                    ? kAskFileHint
                                    : (ask.child_keys_unknown
                                           ? kAskChildUnknownHint
                                           : kAskChildFileHint))
                    .with_size(ComponentSize{percent(1.0f),
                                             pixels(hanabi::ask::note_h(ask_scale()))})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::ask_caveat_ink())
                    .with_font_size(ask_px())
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name("ask_file_" + q.key));
            continue;
        }

        if (q.control == api::AskControl::Text) {
            hanabi::ui::edged_text_input(
                ctx, mk(content.ent(), key++), answer.text[q.key],
                ComponentConfig{}
                    .with_size(ComponentSize{percent(1.0f),
                                             pixels(hanabi::ask::field_h(ask_scale()))})
                    .with_border(theme::border_raised(), pixels(1.0f))
                    .with_corner_radius(6.0f)
                    .with_disabled(!inputLive),
                "ask_text_" + q.key, ask_px());
            continue;
        }

        int oi = 0;
        for (const api::AskOption& option : q.options) {
            const bool on = answer.picked(q.key, option.value);
            const bool atCursor = focusedPane && app.askFocused &&
                                  cursor.question == q.key &&
                                  cursor.option == option.value;
            const int optLines =
                static_cast<std::size_t>(oi) < qm.option_lines.size()
                    ? qm.option_lines[static_cast<std::size_t>(oi)]
                    : 1;
            auto row = button(ctx, mk(content.ent(), key++),
                ComponentConfig{}
                    .with_label(optLines > 1 ? std::string()
                                             : ask_option_text(option))
                    .with_size(ComponentSize{
                        percent(1.0f),
                        pixels(hanabi::ask::option_row_h(optLines, ask_scale()))})
                    .with_padding(Padding{.top = pixels(0),
                                          .right = pixels(0),
                                          .bottom = pixels(0),
                                          .left = pixels(0)})
                    .with_transparent_bg()
                    .with_custom_hover_bg(
                        theme::hover_over(theme::panel_bg_2()))
                    .with_custom_text_color(on ? theme::text_primary()
                                               : theme::text_secondary())
                    .with_font_size(ask_px())
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_alignment(TextAlignment::Left)
                    .with_corner_radius(6.0f)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_disabled(!inputLive)
                    .with_on_draw_fg([on, atCursor, optLines,
                                      control = q.control](RectangleType r) {
                        if (atCursor)
                            afterhours::draw_rectangle_outline(
                                RectangleType{r.x, r.y, r.width, r.height},
                                theme::accent());
                        RectangleType gr = r;
                        if (optLines > 1)
                            gr.height = hanabi::ask::option_row_h(1, ask_scale());
                        draw_ask_glyph(gr, control, on);
                    })
                    .with_debug_name("ask_option_" + q.key + "_" +
                                     std::to_string(oi)));
            if (optLines <= 1 && row.ent().has<afterhours::ui::HasLabel>()) {
                auto& label = row.ent().get<afterhours::ui::HasLabel>();
                label.set_text_inset(Vector2Type{26.0f, 0.0f});
                label.text_x_offset = 21.0f;
            }
            if (optLines > 1) {
                auto wrapCol = div(ctx, mk(row.ent(), 1),
                    ComponentConfig{}
                        .with_size(ComponentSize{
                            pixels(ask_option_text_w(bodyTextW)),
                            pixels(hanabi::ask::line_h(ask_scale()) *
                                   static_cast<float>(optLines))})
                        .with_margin(Margin{.left = pixels(kAskOptionInset)})
                        .with_flex_direction(FlexDirection::Column)
                        .with_flex_wrap(FlexWrap::NoWrap)
                        .with_transparent_bg()
                        .with_debug_name("ask_option_wrap_" + q.key + "_" +
                                         std::to_string(oi)));
                render_ask_wrapped(ctx, wrapCol.ent(), 1,
                                   ask_option_text(option), optLines,
                                   ask_option_text_w(bodyTextW),
                                   hanabi::ask::line_h(ask_scale()),
                                   on ? theme::text_primary()
                                      : theme::text_secondary(),
                                   "ask_option_line_" + q.key + "_" +
                                       std::to_string(oi));
            }
            askRowIds_.push_back({&q.key, &option.value, row.ent().id});
            ask_set_tab_stop(row.ent(), inputLive && !busy);
            if (row && !busy && inputLive &&
                row.ent().id != askEnterRow_) {
                hanabi::ask::toggle(ask, q.key, option.value, &answer);
                cursor.question = q.key;
                cursor.option = option.value;
                clicked = true;
            }
            ++oi;
        }

        if (!q.free_text_key.empty()) {
            div(ctx, mk(content.ent(), key++),
                ComponentConfig{}
                    .with_label("Or write your own answer  ·  " +
                                q.free_text_label)
                    .with_size(ComponentSize{percent(1.0f),
                                             pixels(hanabi::ask::note_h(ask_scale()))})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(ask_px())
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name("ask_other_label_" + q.key));
            hanabi::ui::edged_text_input(
                ctx, mk(content.ent(), key++), answer.text[q.free_text_key],
                ComponentConfig{}
                    .with_size(ComponentSize{percent(1.0f),
                                             pixels(hanabi::ask::field_h(ask_scale()))})
                    .with_border(theme::border_raised(), pixels(1.0f))
                    .with_corner_radius(6.0f)
                    .with_disabled(!inputLive),
                "ask_other_" + q.key, ask_px());
        }
    }

    const bool tightRow = ask_tight_row(app, ask);
    const std::string submitLabel = ask_submit_label(app, ask);
    const std::string declineLabel = ask_decline_label(app, ask);

    if (showNote) {
        const std::string note = ask_note_text(app, ask, tooShort);
        if (!note.empty()) {
            const theme::Color ink = ask_note_ink(app, ask, tooShort);
            const float noteW = ask_text_w(app);
            const int rows = layout.noteLines;
            auto noteBox = div(ctx, mk(card.ent(), 900),
                ComponentConfig{}
                    .with_size(ComponentSize{
                        percent(1.0f),
                        pixels(hanabi::ask::note_h(ask_scale()) *
                               static_cast<float>(rows))})
                    .with_transparent_bg()
                    .with_flex_direction(FlexDirection::Column)
                    .with_debug_name("ask_note"));
            render_ask_wrapped(ctx, noteBox.ent(), 0, note, rows, noteW,
                               hanabi::ask::note_h(ask_scale()), ink, "ask_note_line");
        }
    }

    auto actions = div(ctx, mk(card.ent(), 901),
        ComponentConfig{}
            .with_size(ComponentSize{
                percent(1.0f),
                pixels(hanabi::ask::kButtonsH - hanabi::ask::kActionsGap)})
            .with_margin(Margin{.top = pixels(hanabi::ask::kActionsGap)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_debug_name("ask_actions"));

    const bool expired = ask_expired(app, ask);
    const bool submitOff = busy || blocked || !answerable || !inputLive ||
                           expired || tooShort;
    // An intermediate question's primary action ADVANCES and never
    // delivers: the answers so far are a draft (the reference's ruling).
    const bool advancing = hanabi::ask::primary_action(full, page) ==
                           hanabi::ask::Primary::Next;
    if (advancing) {
        const bool nextOff = busy || !inputLive || expired || tooShort;
        auto pageNext = button(ctx, mk(actions.ent(), 1),
            ComponentConfig{}
                .with_label("Next")
                .with_disabled(nextOff)
                .with_size(ComponentSize{pixels(ask_action_w(app)), pixels(28)})
                .with_custom_background(nextOff ? theme::ask_action_disabled_fill()
                                                : theme::accent())
                .with_border(nextOff ? ask_disabled_border() : theme::accent(),
                             pixels(1.0f))
                .with_custom_text_color(nextOff ? ask_disabled_ink()
                                                : theme::window_bg())
                .with_font_size(theme::type::SM)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_corner_radius(6.0f)
                .with_click_activation(ClickActivationMode::Press)
                .with_debug_name("ask_page_next"));
        ask_set_tab_stop(pageNext.ent(), !nextOff);
        if (focusedPane && askFocusPrimary_ && !nextOff) {
            ctx.set_focus(pageNext.ent().id);
            askFocusPrimary_ = false;
        }
        if (pageNext && !nextOff) {
            app.askState.pages[askId] = page + 1;
            cursor.clear();
            clicked = true;
            // The page this lands on is drawn next frame; the caret goes to
            // ITS primary button, so Return keeps walking the form instead
            // of falling out of a card whose focused row just went away.
            askFocusPrimary_ = true;
        }
    }
    if (!advancing) {
    auto submit = button(ctx, mk(actions.ent(), 1),
        ComponentConfig{}
            .with_label(submitOff ? std::string() : submitLabel)
            .with_disabled(submitOff)
            .with_on_draw_fg([submitOff, submitLabel](RectangleType r) {
                if (submitOff)
                    draw_ask_action_label(r, submitLabel,
                                          ask_disabled_ink());
            })
            .with_size(ComponentSize{pixels(ask_action_w(app)),
                                     pixels(28)})
            .with_custom_background(
                submitOff ? theme::ask_action_disabled_fill()
                          : theme::accent())
            .with_border(submitOff ? ask_disabled_border()
                                   : theme::accent(),
                         pixels(1.0f))
            .with_custom_text_color(submitOff ? ask_disabled_ink()
                                              : theme::window_bg())
            .with_font_size(theme::type::SM)
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_corner_radius(6.0f)
            .with_click_activation(ClickActivationMode::Press)
            .with_debug_name("ask_submit"));
    ask_set_tab_stop(submit.ent(), !submitOff);
    if (focusedPane && askFocusPrimary_) {
        ctx.set_focus(submit.ent().id);
        askFocusPrimary_ = false;
    }
    if (submit && !submitOff && inputLive) {
        clicked = true;
        submit_ask(app, full, api::AskAction::Accept);
    }
    }

    const auto* allAsks =
        app.asks_for(ask_pane(app).openSession->summary.id);
    if (allAsks != nullptr && allAsks->size() > 1) {
        auto next = button(ctx, mk(actions.ent(), 3),
            ComponentConfig{}
                // "Next ask": a paged form's own Next is the primary
                // button, and two buttons both saying Next would leave
                // the reader guessing which one keeps their answers.
                .with_label(tightRow ? "»" : "Next ask")
                .with_size(ComponentSize{pixels(ask_action_w(app)),
                                         pixels(28)})
                .with_margin(Margin{.left = pixels(kAskActionGap)})
                .with_transparent_bg()
                .with_border(theme::border_raised(), pixels(1.0f))
                .with_custom_hover_bg(
                    theme::hover_over(theme::panel_bg_2()))
                .with_custom_text_color(ask_enabled_action_ink())
                .with_font_size(theme::type::SM)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_corner_radius(6.0f)
                .with_click_activation(ClickActivationMode::Press)
                .with_debug_name("ask_next"));
        if (next && inputLive) {
            const std::size_t at =
                (open_ask_index(app) + 1) % allAsks->size();
            auto& leaving = app.askState.cursor_for(ask.id());
            leaving.question.clear();
            leaving.option.clear();
            app.askState.shownId = (*allAsks)[at].id();
            clicked = true;
        }
    }

    auto decline = button(ctx, mk(actions.ent(), 2),
        ComponentConfig{}
            .with_label((busy || !answerable || !inputLive || expired ||
                         tooShort)
                            ? std::string()
                            : declineLabel)
            .with_disabled(busy || !answerable || !inputLive ||
                           expired || tooShort)
            .with_on_draw_fg([off = (busy || !answerable || !inputLive ||
                                     expired || tooShort),
                              declineLabel](RectangleType r) {
                if (off)
                    draw_ask_action_label(r, declineLabel,
                                          ask_disabled_ink());
            })
            .with_size(ComponentSize{pixels(ask_action_w(app)),
                                     pixels(28)})
            .with_margin(Margin{.left = pixels(kAskActionGap)})
            .with_custom_background(
                (busy || !answerable || !inputLive || expired || tooShort)
                    ? theme::ask_action_disabled_fill()
                    : theme::Color{0, 0, 0, 0})
            .with_border((busy || !answerable || !inputLive || expired ||
                          tooShort)
                             ? ask_disabled_border()
                             : theme::border_raised(),
                         pixels(1.0f))
            .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
            .with_custom_text_color(
                (busy || !answerable || !inputLive || expired)
                    ? ask_disabled_ink()
                    : ask_enabled_action_ink())
            .with_font_size(theme::type::SM)
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_corner_radius(6.0f)
            .with_click_activation(ClickActivationMode::Press)
            .with_debug_name("ask_decline"));
    ask_set_tab_stop(decline.ent(),
                     !(busy || !answerable || !inputLive || expired));
    if (decline && !busy && answerable && inputLive && !expired &&
        !tooShort) {
        clicked = true;
        submit_ask(app, full, api::AskAction::Decline);
    }

    if (focusedPane)
        app.askFocused = clicked || ctx.focus_in_subtree(card.ent().id);
    const bool actionFocused = ctx.focus_in_subtree(actions.ent().id);
    const bool widgetOwnsEnter = actionFocused;
    auto& cur = app.askState.cursor_for(ask.id());
    if (keysLive) {
        if (actionFocused) {
            cur.question.clear();
            cur.option.clear();
        }
        afterhours::EntityID focusedRow = 0;
        for (const AskRowId& row : askRowIds_)
            if (ctx.has_focus(row.id)) {
                focusedRow = row.id;
                cur.question = *row.question;
                cur.option = *row.option;
            }
        if (focusedRow != askFocusedRow_) {
            if (focusedRow != 0)
                scroll_ask_cursor_into_view(
                    body.ent(),
                    "ask_option_" + cur.question + "_" +
                        std::to_string(
                            hanabi::ask::option_index(ask, cur)));
            askFocusedRow_ = focusedRow;
        }
    }
    if (keysLive && app.escape == EscapeIntent::DeclineAsk && !busy &&
        answerable) {
        if (ask.kind == api::AskKind::Approval ||
            hanabi::ask::has_draft(ask, answer)) {
            app.askFocused = false;
            ctx.set_focus(ctx.ROOT);
        } else {
            submit_ask(app, full, api::AskAction::Cancel);
            app.askFocused = false;
            ctx.set_focus(ctx.ROOT);
        }
    }
    if (focusedPane) askEnterRow_ = 0;
    drive_ask_keyboard(ctx, app, ask, &body.ent(), widgetOwnsEnter,
                       keysLive);
}

void MainPaneSystem::render_attachments(UIContext<InputAction>& ctx, Entity& parent,
                        AppComponent& app, float gutter,
                        const api::OutgoingTarget& target,
                        const std::string& debugName, float paneW) {
    auto& state = staged_state(target);
    auto& attachments = state.attachments;
    if (attachments.empty()) return;

    auto strip = div(ctx, mk(parent, 4),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f),
                                     pixels(attachments_h(app, target, paneW))})
            // The gutter is carried per-row now that the composer bar has
            // none of its own (it gave it up so the hairline could span
            // the pane), so this block asks for the same inset the meter
            // row and the input row do.
            .with_padding(Padding{.right = pixels(gutter),
                                  .left = pixels(gutter)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name(debugName));

    // This pane's width, not whichever pane rendered last. In a split
    // the shared number sized a narrow pane's chips for its neighbour.
    const float contentW = attachment_content_w(app, paneW);
    const std::size_t rows = attachment_rows(attachments, contentW);
    const theme::Color chipInk =
        theme::color::to_color(theme::roles().toolbar);
    const theme::Color chipGround =
        theme::color::to_color(theme::roles().field);
    auto chips = div(ctx, mk(strip.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f),
                                     pixels(kAttachChipH *
                                            static_cast<float>(rows))})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::Wrap)
            // Never Center in a wrapping row: the library centres a
            // child against the WHOLE container and then adds its row
            // offset, so every row past the first stands half the
            // slack too low and the last one hangs out of the strip.
            // The chips carry their own 4pt above and below instead,
            // which is the same 38pt row, priced the same way.
            .with_align_items(AlignItems::FlexStart)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("composer_attach_chips"));

    int removeAt = -1;
    for (size_t i = 0; i < attachments.size(); ++i) {
        const auto& att = attachments[i];
        const std::string idx = std::to_string(i);
        const float chipW = attachment_chip_w(att, contentW);

        auto chip = div(ctx, mk(chips.ent(), static_cast<int>(i) + 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(chipW), pixels(30)})
                .with_margin(Margin{.top = pixels(4),
                                    .right = pixels(8),
                                    .bottom = pixels(4)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.right = pixels(4), .left = pixels(4)})
                .with_custom_background(chipGround)
                .with_border(theme::hairline_on(chipGround), pixels(1.0f))
                .with_roundness(0.3f)
                .with_debug_name("attach_chip_" + idx));

        // The thumbnail, drawn through the same decode cache the
        // transcript's inline images use. A path that will not decode
        // draws nothing rather than a broken box — the name beside it
        // still says which file this is.
        const std::string path = att.path;
        const bool image = att.is_image();
        auto thumb = button(ctx, mk(chip.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(22), pixels(22)})
                .with_cursor(image ? afterhours::ui::CursorType::Pointer
                                   : afterhours::ui::CursorType::Default)
                .with_margin(Margin{.right = pixels(6)})
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_on_draw_bg([path, image, chipInk](RectangleType r) {
                    if (image) {
                        hanabi::inline_image::draw(path, r.x, r.y, r.width,
                                                   r.height);
                        return;
                    }
                    const theme::Color ink = chipInk;
                    afterhours::draw_line_ex(
                        {r.x + 4.0f, r.y + 2.0f},
                        {r.x + 18.0f, r.y + 2.0f}, 1.0f, ink);
                    afterhours::draw_line_ex(
                        {r.x + 18.0f, r.y + 2.0f},
                        {r.x + 18.0f, r.y + 20.0f}, 1.0f, ink);
                    afterhours::draw_line_ex(
                        {r.x + 18.0f, r.y + 20.0f},
                        {r.x + 4.0f, r.y + 20.0f}, 1.0f, ink);
                    afterhours::draw_line_ex(
                        {r.x + 4.0f, r.y + 20.0f},
                        {r.x + 4.0f, r.y + 2.0f}, 1.0f, ink);
                    afterhours::draw_line_ex(
                        {r.x + 7.0f, r.y + 8.0f},
                        {r.x + 15.0f, r.y + 8.0f}, 1.0f, ink);
                    afterhours::draw_line_ex(
                        {r.x + 7.0f, r.y + 12.0f},
                        {r.x + 15.0f, r.y + 12.0f}, 1.0f, ink);
                })
                .with_debug_name("attach_thumb_" + idx));
        // Clicking a staged picture opens the markup sheet over it (the
        // reference's click-the-card-to-mark-up; Issues iss-xxxx).
        if (thumb && image) app.open_markup(target, i, att.path);

        div(ctx, mk(chip.ent(), 2),
            ComponentConfig{}
                .with_label(att.name)
                // Thumb, its gap, the remove control, and the chip's
                // own padding come off first; the old 56 forgot the
                // padding and overflowed every chip by 8.
                .with_size(ComponentSize{pixels(std::max(0.0f, chipW - 64.0f)),
                                         pixels(20)})
                .with_transparent_bg()
                .with_custom_text_color(chipInk)
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("attach_name_" + idx));

        auto x = button(ctx, mk(chip.ent(), 3),
            ComponentConfig{}

                .with_size(ComponentSize{
                    pixels(hanabi::control::kComfortableHitTarget),
                    pixels(hanabi::control::kComfortableHitTarget)})
                .with_custom_background(chipGround)
                .with_custom_hover_bg(theme::hover_over(chipGround))
                .with_custom_text_color(chipInk)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.3f)
                .with_on_draw_fg(hanabi::icons::draw_fg(
                    "close", "\xc3\x97", chipInk, 12.0f))
                .with_debug_name("attach_remove_" + idx));
        if (x) removeAt = static_cast<int>(i);
    }

    // A capture with app text gets a card under the chips: the shot at a
    // size the reader can recognise, and the text that will go with it,
    // from the text file's own lines. The chips above stay the controls --
    // either file can still be removed on its own, and the picture's
    // thumbnail still opens markup.
    int cardId = 10;
    for (size_t i = 0; i < attachments.size(); ++i) {
        const auto& text = attachments[i];
        if (text.capture_text.empty()) continue;
        const std::string stem = text.name.size() > 4
                                     ? text.name.substr(0, text.name.size() - 4)
                                     : text.name;
        std::string shotPath;
        for (const auto& a : attachments)
            if (a.is_image() && a.name.size() > 4 &&
                a.name.substr(0, a.name.size() - 4) == stem)
                shotPath = a.path;
        const float shotW = shotPath.empty() ? 0.0f : (contentW < 520.0f ? 110.0f : 176.0f);
        auto card = div(ctx, mk(strip.ent(), cardId++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(contentW), pixels(kCaptureCardH)})
                .with_margin(Margin{.top = pixels(8)})
                .with_padding(Padding{.top = pixels(10), .left = pixels(12),
                                      .bottom = pixels(10), .right = pixels(12)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_custom_background(chipGround)
                .with_border(theme::hairline_on(chipGround), pixels(1.0f))
                .with_corner_radius(hanabi::surface::kControlCorner)
                .with_debug_name("capture_text_card_" + std::to_string(i)));
        if (!shotPath.empty())
            div(ctx, mk(card.ent(), 1),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(shotW), pixels(kCaptureCardH - 20.0f)})
                    .with_margin(Margin{.right = pixels(14)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_on_draw_bg([shotPath](RectangleType r) {
                        float natW = 0.0f, natH = 0.0f;
                        hanabi::inline_image::natural_size(shotPath, natW, natH);
                        if (natW <= 0.0f || natH <= 0.0f) return;
                        const float scale = std::min(r.width / natW, r.height / natH);
                        hanabi::inline_image::draw(shotPath, r.x, r.y, natW * scale, natH * scale);
                    })
                    .with_debug_name("capture_text_shot_" + std::to_string(i)));
        const float textW = std::max(60.0f, contentW - 24.0f - (shotW > 0.0f ? shotW + 14.0f : 0.0f));
        auto lines = div(ctx, mk(card.ent(), 2),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(textW), pixels(kCaptureCardH - 20.0f)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("capture_text_lines_" + std::to_string(i)));
        int lineId = 1;
        for (const std::string& line :
             hanabi::screen_capture::app_text_preview(text.capture_text, 8)) {
            const bool head = line.rfind("App: ", 0) == 0 || line.rfind("Window: ", 0) == 0;
            const int thisLine = lineId++;
            div(ctx, mk(lines.ent(), thisLine),
                ComponentConfig{}
                    .with_label(line)
                    .with_size(ComponentSize{pixels(textW), pixels(15)})
                    .with_transparent_bg()
                    .with_custom_text_color(head ? theme::text_primary() : chipInk)
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_debug_name("capture_text_line_" + std::to_string(i) + "_" +
                                     std::to_string(thisLine)));
        }
    }

    const api::Client* attachOwner = target.session_id.empty()
                                         ? app.client.get()
                                         : app.client_for(target.session_id);
    const bool canAttach = attachOwner && attachOwner->supports_attachments();
    // A refusal is the shelf sentence above; saying it again under
    // the chips was two notices for one file.
    const std::string note = (canAttach
                                        ? "Ready to send · 5 files max"
                                        : "Text will send; files stay in the composer on this backend");
    div(ctx, mk(strip.ent(), 2),
        ComponentConfig{}
            .with_label(note)
            .with_size(ComponentSize{percent(1.0f), pixels(kAttachNoteH)})
            .with_margin(Margin{.top = pixels(rows > 1 ? 8.0f : 0.0f)})
            .with_transparent_bg()
            .with_custom_text_color(chipInk)
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("composer_attach_note"));

    if (removeAt >= 0) {
        api::disk_cache::remove_retained_attachment(
            attachments[static_cast<std::size_t>(removeAt)]);
        attachments.erase(attachments.begin() + removeAt);
        state.attachmentNotice.clear();
        const bool reply = app.view == SmartView::Chat &&
                           app.pane().openSession;
        const std::string id = reply
                                   ? app.pane().openSession->summary.id
                                   : std::string("__kickoff__");
        api::disk_cache::save_draft_state_async(
            model::persisted_reply_key(app.focusedPane, id),
            api::disk_cache::Draft{state.replyDraft, attachments});
        state.persistedAttachments = attachments;
    }
}

void MainPaneSystem::render_context_popover(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, Entity& anchorEnt, const Pane& ownPane,
                            const api::ContextUsage& usage, int64_t tok,
                            int64_t budget, bool counted) {
    if (!app.contextPopoverOpen && !contextPopoverWasOpen_) return;
    auto popRoot = mk(parent, 3500);
    RectangleType anchor = anchorEnt.get<afterhours::ui::UIComponent>().rect();
    anchor.y -= 24.0f;
    if (!app.contextPopoverOpen) {
        afterhours::ui::imm::popover(ctx, popRoot, anchor, app.contextPopoverOpen,
                                     afterhours::ui::overlay::Placement::Above);
        contextPopoverWasOpen_ = false;
        return;
    }
    // imm::popover puts focus on its panel at the open (menu.h :347) and
    // stays open while focus is inside the subtree. MEASURED (probe on
    // 613e2da): setting focus onto a child created THIS frame at the open
    // edge drops focus to ROOT at the end of the frame (the child is not
    // yet in focused_ids), and the next frame's dismiss rule closes the
    // panel before its body runs -- the popover never renders. So no
    // focus grab at the open edge; the library's own grab is the one.
    contextPopoverWasOpen_ = true;

    const bool detailSetting = Settings::get().get_context_detail();
    const bool ledgerOpen = detailSetting || app.contextDetailsExpanded;
    const bool hasConversation = usage.has_lifetime();
    const bool hasCache = usage.cache_read_durable >= 0 || usage.cache_creation_durable >= 0;
    const bool hasLastCall = usage.last_call_input >= 0;
    const bool hasCompaction = usage.last_compaction_before >= 0;
    const bool hasChildren = usage.children_input >= 0 || usage.children_output >= 0;
    const bool ledgerBuilt =
        hasConversation || hasCache || hasLastCall || hasCompaction || hasChildren;

    constexpr float kPopW = 300.0f;
    constexpr float kInset = 12.0f;
    constexpr float kHeadH = 22.0f;
    constexpr float kLineH = 18.0f;
    constexpr float kRuleH = 9.0f;
    const float innerW = kPopW - kInset * 2.0f;
    const std::string sessionId = ownPane.selectedId;
    const CompactState compactState = compact_state(app, ownPane);
    const auto* gesture = app.compaction_gesture(sessionId);
    std::string statusText;
    switch (compactState) {
        case CompactState::Available: break;
        case CompactState::Sending: statusText = "Sending\xe2\x80\xa6"; break;
        case CompactState::Queued:
            statusText = "Compaction queued. It lands at the next tool boundary.";
            break;
        case CompactState::Running: statusText = "Compacting now."; break;
        case CompactState::Offline:
            statusText = "Not connected. Reconnect to compact.";  // the attach was refused
            break;
        case CompactState::Unsupported:
            statusText = "This backend cannot compact a conversation.";
            break;
        case CompactState::ReadOnly:
            statusText = "Only this session's owner can compact it.";
            break;
    }
    // The gesture's own receipt while no fold has answered it: a send
    // that returned proves SENT; a refusal is the server's words; a
    // closed socket or deadline is unknown, never "refused" or "done".
    if (gesture && compactState != CompactState::Queued &&
        compactState != CompactState::Running && compactState != CompactState::Sending) {
        switch (gesture->outcome) {
            case AppComponent::CompactionOutcome::Sending:
                break;
            case AppComponent::CompactionOutcome::Sent:
                statusText = "Sent. Waiting for the server to queue it.";
                break;
            case AppComponent::CompactionOutcome::Refused:
                statusText = "Refused: " + gesture->text;
                break;
            case AppComponent::CompactionOutcome::Unconfirmed:
                statusText = "Sent, but not confirmed: " + gesture->text;
                break;
            case AppComponent::CompactionOutcome::Unsupported:
            case AppComponent::CompactionOutcome::None:
                break;
        }
    }
    // The button is OFFERED unless read-only (the reference's
    // compactOffered), enabled only when available.
    const bool compactOffered = compactState != CompactState::ReadOnly;
    int lines = 1;  // the fill line
    if (compactOffered) lines += 1;  // the Compact now row
    if (!statusText.empty()) lines += 1;
    if (!detailSetting) lines += 1;  // the Details row
    int rules = 0;
    if (ledgerOpen && ledgerBuilt) {
        if (hasConversation) { lines += 1; rules += 1; }
        if (hasCache) lines += 1;
        if (hasLastCall) lines += 1;
        if (hasCompaction) { lines += 1; rules += 1; }
        if (hasChildren) { lines += 1; rules += 1; }
        lines += 1; rules += 1;  // the closing sentence
    } else if (ledgerOpen && !ledgerBuilt) {
        lines += 1;
    }
    const float popH = kInset + kHeadH + kLineH * static_cast<float>(lines) +
                       kRuleH * static_cast<float>(rules) + kInset;

    const auto previousSurface = ctx.theme.surface;
    ctx.theme.surface = theme::panel_bg_2();
    auto pop = afterhours::ui::imm::popover(
        ctx, popRoot, anchor, app.contextPopoverOpen,
        afterhours::ui::overlay::Placement::Above,
        hanabi::surface::menu(kPopW, popH, 7)
            .with_padding(Padding{})
            .with_debug_name("context_popover"));
    ctx.theme.surface = previousSurface;
    if (!pop) return;
    publish_popover_occluder(pop.ent());
    // MEASURED (dump_focusable on 47814a0): every DIRECT child of the
    // panel -- the Details row, the compact button, even the plain status
    // label -- carried SkipWhenTabbing, re-added each frame. imm::popover
    // builds its panel as a tray() (menu.h :332), and HandleTrayNavigation
    // tags every child of a HasTray entity so the tray's own Up/Down
    // owns them; a tagged child never enters the focus set, so focus_ui /
    // Tab / a press's focus all dropped. The model panel's rows work
    // because they sit one level down, inside a column. Same shape here:
    // one column under the panel, every line a child of the column. (It
    // also carries the insets the panel drops -- gap #600's cousin.)
    auto column = div(ctx, mk(pop.ent(), 899),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(kPopW), pixels(popH)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_padding(Padding{.top = pixels(kInset), .right = pixels(kInset),
                                  .bottom = pixels(kInset), .left = pixels(kInset)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_render_layer(8)
            .with_debug_name("context_popover_column"));
    Entity& col = column.ent();

    int key = 900;
    const auto line = [&](const std::string& text, theme::Color color, float h,
                          float pt, const std::string& name, bool emphasis = false) {
        auto row = div(ctx, mk(col, key++),
                       ComponentConfig{}
                           .with_size(ComponentSize{pixels(innerW), pixels(h)})
                           .with_flex_direction(FlexDirection::Row)
                           .with_flex_wrap(FlexWrap::NoWrap)
                           .with_align_items(AlignItems::Center)
                           .with_transparent_bg()
                           .with_roundness(0.0f)
                           .with_debug_name(name));
        hanabi::a11y::set_name(row.ent(), text);
        numeric_text::render(
            ctx, row.ent(), text, h, color, pt, false,
            emphasis ? theme::type::EMPHASIS : theme::type::REGULAR, innerW);
        return row;
    };
    const auto rule = [&](const char* name) {
        div(ctx, mk(col, key++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(innerW), pixels(kRuleH)})
                .with_transparent_bg()
                .with_on_draw_fg([](RectangleType r) {
                    afterhours::draw_rectangle(
                        RectangleType{r.x, std::round(r.y + 4.0f), r.width, 1.0f},
                        theme::border());
                })
                .with_debug_name(name));
    };
    const auto n = [](int64_t v) { return fmtutil::compact_count(std::max<int64_t>(0, v)); };
    const auto in_out = [&](int64_t in, int64_t out) {
        return n(in) + " in \xc2\xb7 " + n(out) + " out";
    };

    auto head = line("Context", theme::text_primary(), kHeadH, theme::type::CHROME_BODY_PT,
                     "context_popover_title", /*emphasis=*/true);
    hanabi::a11y::set_name(head.ent(), "Context", hanabi::a11y::Role::Menu);
    // The title anchors focus when there is no Details row to hold it.
    head.ent().addComponentIfMissing<afterhours::ui::HasClickListener>(
        [](afterhours::Entity&) {});
    head.ent().addComponentIfMissing<afterhours::ui::InFocusCluster>();
    head.ent().addComponentIfMissing<afterhours::ui::SkipWhenTabbing>();

    std::string fill = counted ? n(tok) : "~" + n(tok);
    if (budget > 0) {
        const int pct = static_cast<int>(std::lround(
            100.0 * static_cast<double>(tok) / static_cast<double>(budget)));
        fill += " of " + n(budget) + " tokens \xc2\xb7 " + std::to_string(pct) + "% full";
    } else {
        fill += " tokens";
    }
    if (usage.stale) fill += " \xc2\xb7 stale";
    line(fill, theme::text_secondary(), kLineH, theme::type::CHROME_BODY_PT, "context_popover_fill");

    // ── Compact now: a stroke capsule, accent when pressable ──
    if (compactOffered) {
        const bool enabled = compactState == CompactState::Available;
        const std::string word = "Compact now";
        const float textW = std::ceil(theme::text_px(word.c_str(), theme::type::NANO));
        const float w = textW + 14.0f;
        auto actions = div(ctx, mk(col, key++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(innerW), pixels(kLineH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_debug_name("context_popover_actions"));
        auto btn = button(ctx, mk(actions.ent(), 1),
            ComponentConfig{}
                .with_label(word)
                .with_size(ComponentSize{pixels(w), pixels(kLineH - 2.0f)})
                .with_transparent_bg()
                .with_custom_hover_bg(enabled ? theme::hover_over(theme::panel_bg_2())
                                              : theme::panel_bg_2())
                .with_custom_text_color(enabled ? theme::accent() : theme::text_secondary())
                .with_font_size(theme::type::NANO)
                .with_alignment(TextAlignment::Center)
                .with_roundness(1.0f)
                .with_click_activation(ClickActivationMode::Press)
                .with_on_draw_fg([enabled](RectangleType r) {
                    theme::Color stroke = enabled ? theme::accent() : theme::border();
                    if (enabled) stroke.a = static_cast<unsigned char>(255 * 0.55f);
                    afterhours::draw_rectangle_rounded_lines(
                        RectangleType{r.x, r.y, r.width, r.height}, 1.0f, 12, stroke,
                        std::bitset<4>().set());
                })
                .with_debug_name("context_compact_now"));
        hanabi::a11y::describe(btn.ent(), {.value = "Compact now",
                                           .role = hanabi::a11y::Role::Button,
                                           .enabled = enabled});
        if (!enabled) {
            // Disabled: no listener (a press is a press on the panel; the
            // screen reader is refused), no place in the focus walk.
            btn.ent().removeComponentIfExists<afterhours::ui::HasClickListener>();
        } else {
            btn.ent().addComponentIfMissing<afterhours::ui::InFocusCluster>();
            btn.ent().removeComponentIfExists<afterhours::ui::SkipWhenTabbing>();
            const int paneAt = pane_index(app, ownPane);
            hanabi::ui::act_on_press(btn, [&app, sessionId, paneAt, &ctx,
                                           panelId = pop.ent().id] {
                if (sessionId.empty()) return;
                // ONE key per gesture: a retry of a gesture the server may
                // have seen reuses its key; a fresh gesture (no receipt
                // outstanding) mints one. Never a new key for an unknown
                // outcome.
                api::CompactionRequest req;
                if (const auto* g = app.compaction_gesture(sessionId);
                    g != nullptr && !g->last.idempotency_key.empty())
                    req = g->last;
                else
                    req.idempotency_key = api::attachments::make_local_id();
                app.requestCompaction =
                    AppComponent::CompactionAsk{sessionId, paneAt, req};
                // Focus onto the PANEL holds; onto the pressed button it
                // drops in-frame and the panel dismisses (measured on the
                // Details row; the full-suite run showed the same on this
                // button: found at :20, gone at :23).
                ctx.set_focus(panelId);
            });
        }
    }
    if (!statusText.empty())
        line(statusText,
             gesture && (gesture->outcome == AppComponent::CompactionOutcome::Refused ||
                         gesture->outcome == AppComponent::CompactionOutcome::Unconfirmed) &&
                     compactState != CompactState::Queued &&
                     compactState != CompactState::Running
                 ? theme::status_review()
                 : theme::text_faint(),
             kLineH, theme::type::CAPTION_PT, "context_compact_status");

    if (!detailSetting) {
        auto row = button(ctx, mk(col, key++),
            ComponentConfig{}
                .with_label(std::string(app.contextDetailsExpanded ? "\xe2\x8c\x84 " : "\xe2\x80\xba ") +
                            "Details")
                .with_size(ComponentSize{pixels(innerW), pixels(kLineH)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_click_activation(ClickActivationMode::Press)
                .with_debug_name("context_popover_details"));
        hanabi::a11y::describe(row.ent(), {.value = "Details",
                                           .role = hanabi::a11y::Role::Button,
                                           .expanded = app.contextDetailsExpanded});
        row.ent().addComponentIfMissing<afterhours::ui::InFocusCluster>();
        // MEASURED (dump_focusable on 57044e4): this row carried
        // SkipWhenTabbing -- HandleTabbing never admitted it to the focus
        // set, so every focus set on it (focus_ui, Tab, the press) was
        // dropped at the frame's end. The tag is sticky on an entity imm
        // re-uses (addComponentIfMissing, never removed), and this row's
        // key was 1 under a panel rebuilt on every size change; the row
        // now takes a fresh key like every other line and sheds the tag
        // explicitly each frame. Only the title is skipped.
        row.ent().removeComponentIfExists<afterhours::ui::SkipWhenTabbing>();
        hanabi::ui::act_on_press(row, [&app, panelId = pop.ent().id, &ctx] {
            app.contextDetailsExpanded = !app.contextDetailsExpanded;
            // MEASURED (dump_last_press on the press frame): the press
            // dispatches -- hot, active and `down` all name this row --
            // but focus set onto the ROW drops to ROOT by the end of the
            // frame and the next frame's dismiss rule closes the panel.
            // Focus onto the PANEL is what the library's own open does
            // (menu.h :347) and it holds; the panel then stays.
            ctx.set_focus(panelId);
        });
    }

    if (ledgerOpen && ledgerBuilt) {
        if (hasConversation) {
            rule("context_popover_rule_a");
            line("Conversation  " + in_out(usage.input_durable, usage.output_durable),
                 theme::text_primary(), kLineH, theme::type::CHROME_BODY_PT, "context_conversation");
        }
        if (hasCache)
            line("Cache  " + n(usage.cache_read_durable) + " read \xc2\xb7 " +
                     n(usage.cache_creation_durable) + " written",
                 theme::text_secondary(), kLineH, theme::type::CHROME_BODY_PT, "context_cache");
        if (hasLastCall)
            line("Last call  " + in_out(usage.last_call_input, usage.last_call_output),
                 theme::text_secondary(), kLineH, theme::type::CHROME_BODY_PT, "context_last_call");
        if (hasCompaction) {
            rule("context_popover_rule_b");
            line("Last compaction  ~" + n(usage.last_compaction_before) + " \xe2\x86\x92 ~" +
                     n(usage.last_compaction_after),
                 theme::text_secondary(), kLineH, theme::type::CHROME_BODY_PT, "context_compaction");
        }
        if (hasChildren) {
            rule("context_popover_rule_c");
            line("Sub-agents  " + in_out(usage.children_input, usage.children_output),
                 theme::text_secondary(), kLineH, theme::type::CHROME_BODY_PT, "context_subagents");
        }
        rule("context_popover_rule_d");
        line("Durable counts survive restarts; older turns compact automatically as the "
             "session grows.",
             theme::text_faint(), kLineH, theme::type::CAPTION_PT, "context_popover_note");
    } else if (ledgerOpen && !ledgerBuilt) {
        line("The server reported no ledger for this conversation.", theme::text_faint(),
             kLineH, theme::type::CAPTION_PT, "context_popover_empty");
    }
}

void MainPaneSystem::render_changes_popover(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, Entity& anchorEnt,
                            const std::string& sessionId, bool earlierUnloaded,
                            const std::vector<api::changes::File>& files) {
    if (files.empty()) app.changesPopoverOpen = false;
    if (!app.changesPopoverOpen && app.changesStayOpen && !files.empty()) {
        app.changesStayOpen = false;
        app.changesPopoverOpen = true;
    }
    if (!app.changesPopoverOpen && !changesPopoverWasOpen_) return;
    auto popRoot = mk(parent, 3450);
    RectangleType anchor = anchorEnt.get<afterhours::ui::UIComponent>().rect();
    anchor.y -= 24.0f;
    if (!app.changesPopoverOpen) {
        afterhours::ui::imm::popover(ctx, popRoot, anchor, app.changesPopoverOpen,
                                     afterhours::ui::overlay::Placement::Above);
        changesPopoverWasOpen_ = false;
        // One showing's review state ends with the showing. The next open
        // starts from the reader's settings again. Viewed ticks aren't
        // here: Settings holds them.
        app.changesSession.clear();
        app.changesSeed.clear();
        app.changesExpandedFiles.clear();
        app.changesKnownFiles.clear();
        app.changesCollapsedDirs.clear();
        app.changesWholeFiles.clear();
        app.changesExpandedGaps.clear();
        app.changesHideTests = false;
        app.changesNodeFilter.clear();
        app.changesFind.clear();
        app.changesFindFor.clear();
        app.changesFindIndex = 0;
        app.changesJumpFile.clear();
        app.changesStayOpen = false;
        return;
    }
    changesPopoverWasOpen_ = true;

    // A file as this panel draws it: its edits through the same whitespace
    // model a diff card uses, its whole text where the transcript knows
    // it, and the fingerprint a viewed tick is earned against. Diffing
    // forty files is real work and the draw asks every frame, so the
    // result is memoised on the edits' shape.
    struct Prepared {
        std::vector<hanabi::unified_diff::Line> lines;
        std::vector<hanabi::unified_diff::Line> whole;
        std::string fingerprint;
    };
    const bool hideWhitespace = Settings::get().get_diff_hide_whitespace();
    const auto prepare = [&](const api::changes::File& f) {
        std::string key = sessionId + "\n" + f.key + (hideWhitespace ? "\nhide" : "");
        for (const auto& e : f.edits)
            key += "/" + std::to_string(e.oldText.size()) + ":" +
                   std::to_string(e.newText.size()) + (e.writesWhole ? "w" : "");
        static std::unordered_map<std::string, std::shared_ptr<const Prepared>> memo;
        static std::deque<std::string> order;
        if (const auto it = memo.find(key); it != memo.end()) return it->second;
        auto out = std::make_shared<Prepared>();
        std::vector<std::string> parts;
        for (const auto& e : f.edits) {
            parts.push_back(e.oldText);
            parts.push_back(e.newText);
        }
        out->fingerprint = hanabi::diff_nav::fingerprint(parts);
        using Kind = hanabi::unified_diff::Kind;
        for (std::size_t k = 0; k < f.edits.size(); ++k) {
            if (f.edits.size() > 1)
                out->lines.push_back({Kind::Header, "edit " + std::to_string(k + 1) +
                                                         " of " +
                                                         std::to_string(f.edits.size())});
            std::vector<hanabi::unified_diff::Line> lines;
            for (const auto& l :
                 api::changes::diff_lines(f.edits[k].oldText, f.edits[k].newText))
                lines.push_back(l.side == api::changes::Side::Added
                                    ? hanabi::unified_diff::Line{Kind::Added, "+" + l.text}
                                : l.side == api::changes::Side::Removed
                                    ? hanabi::unified_diff::Line{Kind::Removed, "-" + l.text}
                                    : hanabi::unified_diff::Line{Kind::Context, " " + l.text});
            for (auto& l : hanabi::diff_view::filter(lines, hideWhitespace).lines) {
                l.text = std::string(hanabi::diff_view::content(l));
                out->lines.push_back(std::move(l));
            }
        }
        std::string whole;
        if (api::changes::whole_text(f, &whole))
            for (auto& l : api::changes::split_lines(whole))
                out->whole.push_back({Kind::Context, std::move(l)});
        memo.emplace(key, out);
        order.push_back(key);
        if (order.size() > 256) {
            memo.erase(order.front());
            order.pop_front();
        }
        return std::shared_ptr<const Prepared>(out);
    };
    std::vector<std::shared_ptr<const Prepared>> prepared;
    prepared.reserve(files.size());
    for (const auto& f : files) prepared.push_back(prepare(f));
    const auto viewed_key = [&](std::size_t i) { return sessionId + "\n" + files[i].key; };
    const auto is_viewed = [&](std::size_t i) {
        return Settings::get().diff_file_viewed(viewed_key(i), prepared[i]->fingerprint);
    };

    const std::string seed = sessionId + "/" + Settings::get().get_diff_file_state();
    if (app.changesSeed != seed) {
        app.changesSeed = seed;
        app.changesSession = sessionId;
        app.changesExpandedFiles.clear();
        app.changesKnownFiles.clear();
        app.changesCollapsedDirs.clear();
        app.changesWholeFiles.clear();
        app.changesExpandedGaps.clear();
        app.changesHideTests = false;
        app.changesNodeFilter.clear();
        app.changesFind.clear();
        app.changesFindFor.clear();
        app.changesFindIndex = 0;
    }
    const bool expandedByDefault = Settings::get().get_diff_file_state() != "collapsed";
    for (std::size_t i = 0; i < files.size(); ++i)
        if (app.changesKnownFiles.insert(files[i].key).second && expandedByDefault &&
            !is_viewed(i))
            app.changesExpandedFiles.insert(files[i].key);

    // What the filters leave showing, in path order. The transcript knows
    // no repository, so the machine an edit ran on is the honest filter.
    std::vector<std::string> nodes;
    for (const auto& f : files)
        if (!f.node.empty() &&
            std::find(nodes.begin(), nodes.end(), f.node) == nodes.end())
            nodes.push_back(f.node);
    std::sort(nodes.begin(), nodes.end());
    const int testCount = static_cast<int>(std::count_if(
        files.begin(), files.end(),
        [](const api::changes::File& f) { return hanabi::diff_nav::is_test(f.path); }));
    std::vector<std::size_t> visible;
    for (std::size_t i = 0; i < files.size(); ++i) {
        if (app.changesHideTests && hanabi::diff_nav::is_test(files[i].path)) continue;
        if (!app.changesNodeFilter.empty() && files[i].node != app.changesNodeFilter)
            continue;
        visible.push_back(i);
    }
    std::sort(visible.begin(), visible.end(), [&](std::size_t a, std::size_t b) {
        return files[a].path != files[b].path ? files[a].path < files[b].path
                                              : files[a].node < files[b].node;
    });
    std::vector<std::pair<std::size_t, std::string>> visiblePaths;
    std::vector<std::vector<hanabi::unified_diff::Line>> visibleLines;
    for (const std::size_t i : visible) {
        visiblePaths.emplace_back(i, files[i].path);
        visibleLines.push_back(app.changesWholeFiles.count(files[i].key) &&
                                       !prepared[i]->whole.empty()
                                   ? prepared[i]->whole
                                   : prepared[i]->lines);
    }
    if (app.changesFindFor != app.changesFind) {
        app.changesFindFor = app.changesFind;
        app.changesFindIndex = 0;
    }
    const auto matches =
        hanabi::diff_nav::find(visiblePaths, visibleLines, app.changesFind);
    if (app.changesFindIndex >= static_cast<int>(matches.size()))
        app.changesFindIndex = 0;
    std::map<std::size_t, std::set<std::size_t>> matchLines;
    for (const auto& m : matches)
        if (m.line != hanabi::diff_nav::Match::kPath) matchLines[m.file].insert(m.line);

    const bool rows = Settings::get().get_changed_file_rows();
    const auto treeRows = rows ? hanabi::diff_nav::tree(visiblePaths, app.changesCollapsedDirs)
                               : std::vector<hanabi::diff_nav::TreeRow>{};

    constexpr float kTreeRowH = 24.0f;
    constexpr float kFileHeadH = 30.0f;
    constexpr float kLineH = 17.0f;
    constexpr float kGapH = 22.0f;
    struct Section {
        std::size_t file = 0;
        std::vector<hanabi::diff_nav::Item> items;
        float y = 0.0f;
        float h = 0.0f;
    };
    std::vector<Section> sections;
    float detailH = 0.0f;
    for (std::size_t k = 0; k < visible.size(); ++k) {
        Section sec;
        sec.file = visible[k];
        sec.y = detailH;
        sec.h = kFileHeadH;
        if (app.changesExpandedFiles.count(files[sec.file].key)) {
            std::set<int> gaps;
            const std::string prefix = files[sec.file].key + "\n";
            for (const std::string& g : app.changesExpandedGaps)
                if (g.rfind(prefix, 0) == 0) gaps.insert(std::stoi(g.substr(prefix.size())));
            sec.items = hanabi::diff_nav::fold_context(visibleLines[k], gaps);
            for (const auto& it : sec.items) sec.h += it.gap ? kGapH : kLineH;
            sec.h += 6.0f;
        }
        detailH += sec.h;
        sections.push_back(std::move(sec));
    }
    const float treeH =
        kTreeRowH * static_cast<float>(rows ? treeRows.size() : visible.size());
    const float screenW =
        ctx.screen_width > 0 ? static_cast<float>(ctx.screen_width) : 1100.0f;
    const float screenH =
        ctx.screen_height > 0 ? static_cast<float>(ctx.screen_height) : 760.0f;
    const float popW = std::clamp(screenW - 24.0f, 560.0f, 860.0f);
    const float bodyH = std::clamp(std::max({treeH, detailH, 96.0f}), 96.0f,
                                   std::max(160.0f, std::min(520.0f, screenH - 190.0f)));
    const float popH = 16.0f + 28.0f + 38.0f + bodyH;
    const float treeW = popW >= 760.0f ? 292.0f : 230.0f;
    const float treeRowW = treeW - 10.0f;
    const float detailW = popW - 20.0f - treeW - 9.0f;

    float jumpDetail = -1.0f, jumpTree = -1.0f;
    if (!app.changesJumpFile.empty()) {
        for (const Section& sec : sections) {
            if (files[sec.file].key != app.changesJumpFile) continue;
            jumpDetail = sec.y;
            if (app.changesJumpLine >= 0) {
                float y = sec.y + kFileHeadH;
                for (const auto& it : sec.items) {
                    if (!it.gap && static_cast<int>(it.source) == app.changesJumpLine) {
                        jumpDetail = std::max(sec.y, y - 110.0f);
                        break;
                    }
                    y += it.gap ? kGapH : kLineH;
                }
            }
        }
        if (app.changesJumpTree) {
            if (rows) {
                for (std::size_t i = 0; i < treeRows.size(); ++i)
                    if (!treeRows[i].directory &&
                        files[treeRows[i].file].key == app.changesJumpFile)
                        jumpTree = kTreeRowH * static_cast<float>(i) - 48.0f;
            } else {
                for (std::size_t i = 0; i < visible.size(); ++i)
                    if (files[visible[i]].key == app.changesJumpFile)
                        jumpTree = kTreeRowH * static_cast<float>(i) - 48.0f;
            }
        }
        app.changesJumpFile.clear();
        app.changesJumpLine = -1;
        app.changesJumpTree = false;
    }

    const auto previousSurface = ctx.theme.surface;
    // Opaque, unlike the small popovers: this panel is wide enough to
    // stand over the sidebar, and a translucent ground lets it read through.
    ctx.theme.surface = theme::panel_bg();
    auto pop = afterhours::ui::imm::popover(
        ctx, popRoot, anchor, app.changesPopoverOpen,
        afterhours::ui::overlay::Placement::Above,
        hanabi::surface::menu(popW, popH, 7)
            .with_padding(Padding{.top = pixels(8), .right = pixels(10),
                                  .bottom = pixels(8), .left = pixels(10)})
            .with_debug_name("changes_popover"));
    ctx.theme.surface = previousSurface;
    if (!pop) {
        if (app.changesStayOpen) {
            app.changesStayOpen = false;
            app.changesPopoverOpen = true;
        }
        return;
    }
    publish_popover_occluder(pop.ent());

    const auto stay = [&app](auto&& fn) {
        return [&app, fn]() mutable {
            fn();
            app.changesStayOpen = true;
        };
    };
    const auto label = [&](Entity& at, int key, const std::string& words, float w, float h,
                           theme::Color ink, const std::string& dbg, float pt,
                           TextAlignment align = TextAlignment::Left,
                           bool emphasis = false, bool mono = false) {
        auto cfg = hanabi::ui::built_config(ComponentConfig{}
                       .with_label(words.empty() ? " " : words)
                       .with_size(ComponentSize{pixels(w), pixels(h)})
                       .with_transparent_bg()
                       .with_custom_text_color(ink)
                       .with_font_size(pt)
                       .with_alignment(align)
                       .with_text_overflow(TextOverflow::Ellipsis)
                       .with_text_inset(0.0f, 0.0f)
                       .with_roundness(0.0f)
                       .with_render_layer(8)
                       .with_debug_name(dbg));
        if (emphasis) cfg.with_font_weight(theme::type::EMPHASIS);
        if (mono) cfg.with_font("mono", pt);
        return div(ctx, mk(at, key), cfg);
    };
    const auto small_button = [&](Entity& at, int key, const std::string& words, float w,
                                  bool on, const std::string& dbg) {
        return button(ctx, mk(at, key),
            ComponentConfig{}
                .with_label(words)
                .with_size(ComponentSize{pixels(w), pixels(26)})
                .with_custom_background(on ? theme::accent_soft() : theme::Color{0, 0, 0, 0})
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                .with_border(on ? theme::accent() : theme::border_raised(), pixels(1.0f))
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_corner_radius(6.0f)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_render_layer(8)
                .with_debug_name(dbg));
    };

    const auto sum = api::changes::summary(files);
    int viewedCount = 0;
    for (std::size_t i = 0; i < files.size(); ++i)
        if (is_viewed(i)) ++viewedCount;
    auto head = div(ctx, mk(pop.ent(), 1),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(popW - 20.0f), pixels(28)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_render_layer(8)
            .with_debug_name("changes_head"));
    std::string title = api::changes::header_label(sum) + "   " +
                        api::changes::counts(sum.additions, sum.deletions);
    if (viewedCount > 0)
        title += "   \xc2\xb7   " + std::to_string(viewedCount) + " of " +
                 std::to_string(files.size()) + " viewed";
    if (visible.size() != files.size())
        title += "   \xc2\xb7   showing " + std::to_string(visible.size());
    // The fold reads the loaded transcript, and a thread opens on its
    // newest window. A panel that stayed quiet about that would call
    // twenty files the whole change.
    if (earlierUnloaded) title += "   \xc2\xb7   earlier history isn't loaded";
    label(head.ent(), 1, title, popW - 20.0f - 196.0f, 24.0f, theme::text_primary(),
          "changes_header", theme::type::CHROME_BODY_PT, TextAlignment::Left, true);
    {
        std::vector<std::string> keys;
        for (const std::size_t i : visible) keys.push_back(files[i].key);
        auto expand = small_button(head.ent(), 2, "Expand all", 92.0f, false,
                                   "changes_expand_all");
        hanabi::ui::act_on_press(expand, stay([&app, keys] {
            for (const auto& k : keys) app.changesExpandedFiles.insert(k);
        }));
        auto collapse = small_button(head.ent(), 3, "Collapse all", 100.0f, false,
                                     "changes_collapse_all");
        hanabi::ui::act_on_press(collapse, stay([&app, keys] {
            for (const auto& k : keys) app.changesExpandedFiles.erase(k);
        }));
    }

    auto controls = div(ctx, mk(pop.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(popW - 20.0f), pixels(38)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_render_layer(8)
            .with_debug_name("changes_controls"));
    auto findField = hanabi::ui::edged_text_input(
        ctx, mk(controls.ent(), 1), app.changesFind,
        hanabi::surface::field(230.0f, 8, 28.0f)
            .with_font_size(theme::type::chrome_points(theme::type::INPUT_PT)),
        "changes_find", theme::type::chrome_points(theme::type::INPUT_PT),
        "Find in every file");

    struct Target {
        int index = 0;
        std::string key;
        std::string directory;
        int line = -1;
        std::string gap;
    };
    const auto target_of = [&](int index) {
        Target t;
        if (matches.empty()) return t;
        const int n = static_cast<int>(matches.size());
        const int at = ((index % n) + n) % n;
        const auto& m = matches[static_cast<std::size_t>(at)];
        t.index = at;
        t.key = files[m.file].key;
        t.directory = files[m.file].directory();
        if (m.line != hanabi::diff_nav::Match::kPath) {
            t.line = static_cast<int>(m.line);
            for (std::size_t k = 0; k < visible.size(); ++k)
                if (visible[k] == m.file) {
                    const int gap = hanabi::diff_nav::gap_holding(visibleLines[k], m.line);
                    if (gap >= 0) t.gap = t.key + "\n" + std::to_string(gap);
                }
        }
        return t;
    };
    const auto apply = [&app](const Target& t) {
        if (t.key.empty()) return;
        app.changesFindIndex = t.index;
        app.changesExpandedFiles.insert(t.key);
        std::string dir = t.directory;
        while (!dir.empty()) {
            app.changesCollapsedDirs.erase(dir);
            const std::size_t slash = dir.rfind('/');
            if (slash == std::string::npos) break;
            dir = dir.substr(0, slash);
        }
        if (!t.gap.empty()) app.changesExpandedGaps.insert(t.gap);
        app.changesJumpFile = t.key;
        app.changesJumpLine = t.line;
        app.changesJumpTree = true;
    };
    if (findField.ent().has<afterhours::text_input::HasTextInputState>() &&
        findField.ent().get<afterhours::text_input::HasTextInputState>().is_focused &&
        hanabi::keys::pressed(hanabi::keys::kEnter) && !matches.empty())
        apply(target_of(app.changesFindIndex + (hanabi::keys::shift_down() ? -1 : 1)));
    const std::string tally = app.changesFind.empty() ? std::string()
                              : matches.empty()       ? "no matches"
                                                      : std::to_string(app.changesFindIndex + 1) +
                                                            " of " +
                                                            std::to_string(matches.size());
    label(controls.ent(), 2, tally, 86.0f, 24.0f, theme::text_faint(), "changes_find_tally",
          theme::type::SM, TextAlignment::Center);
    {
        auto prev = small_button(controls.ent(), 3, "\xe2\x80\xb9", 30.0f, false,
                                 "changes_find_prev");
        hanabi::ui::act_on_press(
            prev, stay([apply, t = target_of(app.changesFindIndex - 1)] { apply(t); }));
        auto next = small_button(controls.ent(), 4, "\xe2\x80\xba", 30.0f, false,
                                 "changes_find_next");
        hanabi::ui::act_on_press(
            next, stay([apply, t = target_of(app.changesFindIndex + 1)] { apply(t); }));
        if (testCount > 0) {
            auto hide = small_button(
                controls.ent(), 5,
                app.changesHideTests ? "Tests hidden (" + std::to_string(testCount) + ")"
                                     : "Hide tests (" + std::to_string(testCount) + ")",
                138.0f, app.changesHideTests, "changes_hide_tests");
            hanabi::ui::act_on_press(hide, stay([&app] {
                app.changesHideTests = !app.changesHideTests;
                app.changesFindIndex = 0;
            }));
        }
        if (nodes.size() > 1) {
            std::string nextNode;
            if (app.changesNodeFilter.empty()) {
                nextNode = nodes.front();
            } else {
                const auto at = std::find(nodes.begin(), nodes.end(), app.changesNodeFilter);
                if (at != nodes.end() && std::next(at) != nodes.end())
                    nextNode = *std::next(at);
            }
            auto machine = small_button(
                controls.ent(), 6,
                app.changesNodeFilter.empty() ? "Every machine" : app.changesNodeFilter,
                132.0f, !app.changesNodeFilter.empty(), "changes_node_filter");
            hanabi::ui::act_on_press(machine, stay([&app, nextNode] {
                app.changesNodeFilter = nextNode;
                app.changesFindIndex = 0;
            }));
        }
    }
    if (earlierUnloaded) {
        auto load = small_button(controls.ent(), 7, "Load them", 92.0f, false,
                                 "changes_load_older");
        hanabi::ui::act_on_press(load, stay([&app] { app.changesLoadOlder = true; }));
    }

    auto body = div(ctx, mk(pop.ent(), 3),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(popW - 20.0f), pixels(bodyH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_render_layer(8)
            .with_debug_name("changes_body"));
    const auto scroll_column = [&](int key, float w, float contentH, float jump,
                                   const std::string& dbg) -> Entity* {
        auto scroll = div(ctx, mk(body.ent(), key),
            preset::ScrollPanel()
                .with_size(ComponentSize{pixels(w), pixels(bodyH)})
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_custom_background(theme::panel_bg_2())
                .with_roundness(0.0f)
                .with_render_layer(8)
                .with_debug_name(dbg));
        hanabi::apply_scroll_prefs(scroll.ent());
        if (jump >= 0.0f && scroll.ent().has<afterhours::ui::HasScrollView>()) {
            auto& sv = scroll.ent().get<afterhours::ui::HasScrollView>();
            const float want = std::clamp(jump, 0.0f, std::max(0.0f, contentH - bodyH));
            sv.scroll_offset.y = want;
            hanabi::set_scroll_target_y(sv, want);
        }
        auto content = div(ctx, mk(scroll.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(std::max(contentH, bodyH))})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(8)
                .with_debug_name(dbg + "_content"));
        return &content.ent();
    };
    Entity& treeContent = *scroll_column(1, treeW, treeH, jumpTree, "changes_tree");
    div(ctx, mk(body.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(1.0f), pixels(bodyH)})
            .with_margin(Margin{.right = pixels(8.0f)})
            .with_custom_background(theme::border())
            .with_roundness(0.0f)
            .with_render_layer(8)
            .with_debug_name("changes_divider"));
    Entity& detailContent = *scroll_column(3, detailW, detailH, jumpDetail, "changes_diffs");

    const auto tick = [&](Entity& at, int key, std::size_t i, float w,
                          const std::string& dbg) {
        const bool viewed = is_viewed(i);
        auto box = button(ctx, mk(at, key),
            ComponentConfig{}
                .with_label(viewed ? (w > 30.0f ? "\xe2\x9c\x93 Viewed" : "\xe2\x9c\x93")
                                   : (w > 30.0f ? "Viewed" : " "))
                .with_size(ComponentSize{pixels(w), pixels(22)})
                .with_custom_background(viewed ? theme::accent_soft()
                                               : theme::Color{0, 0, 0, 0})
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                .with_border(viewed ? theme::accent() : theme::border_raised(), pixels(1.0f))
                .with_custom_text_color(viewed ? theme::accent() : theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_corner_radius(w > 30.0f ? 6.0f : 4.0f)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_render_layer(8)
                .with_debug_name(dbg));
        hanabi::a11y::set_name(box.ent(),
                               (viewed ? "Viewed: " : "Mark viewed: ") + files[i].path);
        hanabi::ui::act_on_press(
            box, stay([&app, key2 = viewed_key(i), print = prepared[i]->fingerprint,
                       fileKey = files[i].key, viewed] {
                Settings::get().set_diff_file_viewed(key2, print, !viewed);
                if (viewed)
                    app.changesExpandedFiles.insert(fileKey);
                else
                    app.changesExpandedFiles.erase(fileKey);
            }));
    };

    if (visible.empty()) {
        label(detailContent, 1, "No files match these filters.", detailW, 28.0f,
              theme::text_secondary(), "changes_none", theme::type::SM);
        auto show = small_button(detailContent, 2, "Show everything", 140.0f, false,
                                 "changes_show_all");
        hanabi::ui::act_on_press(show, stay([&app] {
            app.changesHideTests = false;
            app.changesNodeFilter.clear();
        }));
        return;
    }

    const auto file_row = [&](int key, std::size_t i, int depth, const std::string& shown) {
        const api::changes::File& f = files[i];
        const bool viewed = is_viewed(i);
        auto row = div(ctx, mk(treeContent, key),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(treeRowW), pixels(kTreeRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(8)
                .with_debug_name("changes_tree_row_" + std::to_string(i)));
        const float indent = static_cast<float>(depth) * 14.0f;
        if (indent > 0.0f)
            div(ctx, mk(row.ent(), 1),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(indent), pixels(kTreeRowH)})
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_render_layer(8)
                    .with_debug_name("changes_tree_indent"));
        tick(row.ent(), 2, i, 22.0f, "changes_viewed_" + std::to_string(i));
        float rest = treeRowW - indent - 26.0f;
        if (rows) {
            const auto mark = hanabi::changed_files::mark_of(f);
            const bool added = mark == hanabi::changed_files::Mark::Written;
            div(ctx, mk(row.ent(), 3),
                ComponentConfig{}
                    .with_label(std::string(1, hanabi::changed_files::letter(mark)))
                    .with_size(ComponentSize{pixels(18), pixels(18)})
                    .with_margin(Margin{.right = pixels(6), .left = pixels(4)})
                    .with_custom_background(added ? theme::status_review()
                                                  : theme::status_active())
                    .with_custom_text_color(theme::window_bg())
                    .with_font("mono", theme::type::mono_chrome_points(10.0f))
                    .with_alignment(TextAlignment::Center)
                    .with_roundness(0.3f)
                    .with_render_layer(8)
                    .with_debug_name(added ? "changes_mark_written"
                                           : "changes_mark_modified"));
            rest -= 28.0f;
        }
        auto jump = button(ctx, mk(row.ent(), 4),
            hanabi::surface::option_row(std::max(40.0f, rest), kTreeRowH, false, 8,
                                            theme::panel_bg_2())
                .with_label("")
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{})
                .with_debug_name("changes_file_" + std::to_string(i)));
        label(jump.ent(), 1, shown, std::max(30.0f, rest - 64.0f), 18.0f,
              viewed ? theme::text_faint() : theme::text_primary(),
              "changes_path_" + std::to_string(i), theme::type::SM);
        label(jump.ent(), 2, api::changes::counts(f.additions(), f.deletions()), 60.0f,
              18.0f, theme::text_faint(), "changes_counts_" + std::to_string(i),
              theme::type::mono_chrome_points(10.0f), TextAlignment::Right, false, true);
        hanabi::ui::act_on_press(jump, stay([&app, fileKey = f.key] {
            app.changesExpandedFiles.insert(fileKey);
            app.changesJumpFile = fileKey;
            app.changesJumpLine = -1;
            app.changesJumpTree = false;
        }));
    };
    if (rows) {
        for (std::size_t r = 0; r < treeRows.size(); ++r) {
            const auto& t = treeRows[r];
            if (!t.directory) {
                file_row(10 + static_cast<int>(r), t.file, t.depth, t.label);
                continue;
            }
            const bool folded = app.changesCollapsedDirs.count(t.dir) != 0;
            auto wrap = div(ctx, mk(treeContent, 10 + static_cast<int>(r)),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(treeRowW), pixels(kTreeRowH)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_roundness(0.0f)
                    .with_render_layer(8)
                    .with_debug_name("changes_dir_row_" + t.dir));
            const float indent = static_cast<float>(t.depth) * 14.0f;
            if (indent > 0.0f)
                div(ctx, mk(wrap.ent(), 1),
                    ComponentConfig{}
                        .with_size(ComponentSize{pixels(indent), pixels(kTreeRowH)})
                        .with_transparent_bg()
                        .with_roundness(0.0f)
                        .with_render_layer(8)
                        .with_debug_name("changes_tree_indent"));
            auto row = button(ctx, mk(wrap.ent(), 2),
                hanabi::surface::option_row(treeRowW - indent, kTreeRowH, false, 8,
                                            theme::panel_bg_2())
                    .with_label("")
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_padding(Padding{})
                    .with_debug_name("changes_dir_" + t.dir));
            label(row.ent(), 1,
                  std::string(folded ? "\xe2\x96\xb8 " : "\xe2\x96\xbe ") + t.label,
                  treeRowW - indent - 44.0f, 18.0f, theme::text_secondary(),
                  "changes_dir_label_" + t.dir, theme::type::SM, TextAlignment::Left, true);
            label(row.ent(), 2, std::to_string(t.files), 36.0f, 18.0f, theme::text_faint(),
                  "changes_dir_count_" + t.dir, theme::type::SM, TextAlignment::Right);
            hanabi::ui::act_on_press(row, stay([&app, dir = t.dir, folded] {
                if (folded)
                    app.changesCollapsedDirs.erase(dir);
                else
                    app.changesCollapsedDirs.insert(dir);
            }));
        }
    } else {
        for (std::size_t k = 0; k < visible.size(); ++k)
            file_row(10 + static_cast<int>(k), visible[k], 0, files[visible[k]].path);
    }

    using Kind = hanabi::unified_diff::Kind;
    const bool blueOrange = diff_blue_orange();
    for (std::size_t s = 0; s < sections.size(); ++s) {
        const Section& sec = sections[s];
        const api::changes::File& f = files[sec.file];
        const bool viewed = is_viewed(sec.file);
        const bool open = app.changesExpandedFiles.count(f.key) != 0;
        const bool wholeKnown = !prepared[sec.file]->whole.empty();
        const bool whole = wholeKnown && app.changesWholeFiles.count(f.key) != 0;
        auto section = div(ctx, mk(detailContent, 10 + static_cast<int>(s)),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(detailW), pixels(sec.h)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_render_layer(8)
                .with_debug_name("changes_section_" + std::to_string(sec.file)));
        auto bar = div(ctx, mk(section.ent(), 1),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(detailW), pixels(kFileHeadH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_custom_background(theme::hover_over(theme::panel_bg_2()))
                .with_corner_radius(6.0f)
                .with_render_layer(8)
                .with_debug_name("changes_file_bar_" + std::to_string(sec.file)));
        const float wholeW = wholeKnown ? 92.0f : 0.0f;
        auto fold = button(ctx, mk(bar.ent(), 1),
            ComponentConfig{}
                .with_label("")
                .with_size(ComponentSize{pixels(detailW - 96.0f - wholeW), pixels(kFileHeadH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_roundness(0.0f)
                .with_render_layer(8)
                .with_padding(Padding{})
                .with_debug_name("changes_fold_" + std::to_string(sec.file)));
        label(fold.ent(), 1, open ? "\xe2\x96\xbe" : "\xe2\x96\xb8", 20.0f, 18.0f,
              theme::text_secondary(), "changes_chevron_" + std::to_string(sec.file),
              theme::type::SM, TextAlignment::Center);
        std::string path =
            f.path + "   " + api::changes::counts(f.additions(), f.deletions());
        if (nodes.size() > 1 && !f.node.empty()) path += "   \xc2\xb7 " + f.node;
        if (viewed) path += "   \xc2\xb7 viewed";
        label(fold.ent(), 2, path, detailW - 96.0f - wholeW - 24.0f, 18.0f,
              viewed ? theme::text_faint() : theme::text_primary(),
              "changes_file_path_" + std::to_string(sec.file), theme::type::SM,
              TextAlignment::Left, true);
        hanabi::ui::act_on_press(fold, stay([&app, fileKey = f.key, open] {
            if (open)
                app.changesExpandedFiles.erase(fileKey);
            else
                app.changesExpandedFiles.insert(fileKey);
        }));
        if (wholeKnown) {
            auto toggle = small_button(bar.ent(), 2, whole ? "Changes" : "Whole file",
                                       88.0f, whole,
                                       "changes_whole_" + std::to_string(sec.file));
            hanabi::ui::act_on_press(toggle, stay([&app, fileKey = f.key, whole] {
                if (whole)
                    app.changesWholeFiles.erase(fileKey);
                else
                    app.changesWholeFiles.insert(fileKey);
                app.changesExpandedFiles.insert(fileKey);
            }));
        }
        tick(bar.ent(), 3, sec.file, 92.0f, "changes_viewed_bar_" + std::to_string(sec.file));
        if (!open) continue;
        for (std::size_t i = 0; i < sec.items.size(); ++i) {
            const auto& item = sec.items[i];
            if (item.gap) {
                auto gap = button(ctx, mk(section.ent(), 10 + static_cast<int>(i)),
                    ComponentConfig{}
                        .with_label((item.expanded ? "Hide " : "Show ") +
                                    std::to_string(item.hidden) + " more lines")
                        .with_size(ComponentSize{pixels(detailW), pixels(kGapH)})
                        .with_custom_background(theme::accent_soft())
                        .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                        .with_custom_text_color(theme::accent())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Center)
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_corner_radius(4.0f)
                        .with_render_layer(8)
                        .with_debug_name("changes_gap_" + std::to_string(sec.file) + "_" +
                                         std::to_string(item.gap_id)));
                hanabi::ui::act_on_press(
                    gap, stay([&app, id = f.key + "\n" + std::to_string(item.gap_id),
                               expanded = item.expanded] {
                        if (expanded)
                            app.changesExpandedGaps.erase(id);
                        else
                            app.changesExpandedGaps.insert(id);
                    }));
                continue;
            }
            const auto& l = item.line;
            const bool header = l.kind == Kind::Header;
            const char* sign = header                 ? ""
                               : l.kind == Kind::Added ? "+ "
                               : l.kind == Kind::Removed ? "\xe2\x88\x92 "
                                                          : "  ";
            const theme::Color ink = header ? theme::text_secondary()
                                     : l.kind == Kind::Added ? theme::diff_added(blueOrange)
                                     : l.kind == Kind::Removed
                                         ? theme::diff_removed(blueOrange)
                                         : theme::text_primary();
            const bool matched = matchLines[sec.file].count(item.source) != 0;
            const bool current =
                matched && !matches.empty() &&
                matches[static_cast<std::size_t>(app.changesFindIndex)].file == sec.file &&
                matches[static_cast<std::size_t>(app.changesFindIndex)].line == item.source;
            theme::Color ground{0, 0, 0, 0};
            if (l.kind == Kind::Added || l.kind == Kind::Removed)
                ground =
                    theme::over(theme::Color{ink.r, ink.g, ink.b, 26}, theme::panel_bg_2());
            if (matched)
                ground = theme::over_opacity(theme::accent(), theme::panel_bg_2(),
                                             current ? 0.38 : 0.16);
            const std::string shownLine = std::string(sign) + (l.text.empty() ? " " : l.text);
            const auto lep = mk(section.ent(), 10 + static_cast<int>(i));
            Entity& lineEnt = lep.first.get();
            auto& ld = lineEnt.addComponentIfMissing<ecs::LineDrawState>();
            ld.text = shownLine;
            ld.query.clear();
            ld.findOffsets.clear();
            ld.links.clear();
            ld.id = lineEnt.id;
            ecs::LineDrawState* ldp = &ld;
            auto lineEl = div(ctx, lep,
                ComponentConfig{}
                    .with_label(shownLine)
                    .with_size(ComponentSize{pixels(detailW), pixels(kLineH)})
                    .with_custom_background(ground)
                    .with_custom_text_color(ink)
                    .with_font("mono", theme::type::code_chrome_points(12.0f))
                    .with_line_height(pixels(kLineH))
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_roundness(0.0f)
                    .with_render_layer(8)
                    .with_on_draw_bg([ldp](RectangleType r) {
                        hanabi::text_select::draw(
                            ldp->id, r, ldp->text,
                            theme::type::code_chrome_points(12.0f), {}, {}, 0.0f, "mono");
                    })
                    .with_debug_name(current ? "changes_line_current"
                                     : matched ? "changes_line_match"
                                               : "changes_line_" + std::to_string(sec.file) +
                                                     "_" + std::to_string(item.source)));
            selectable_text(ctx, lineEl.ent(), shownLine,
                            theme::type::code_chrome_points(12.0f), {}, {}, 0.0f, "mono");
        }
    }
}

void MainPaneSystem::render_drafts_menu(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app,
                        float absX, float absY, float inputW, float gutter) {
    auto& sd = app.serverDrafts;
    if (!sd.open) return;
    constexpr float kRowH = hanabi::surface::kMenuRowH;
    const std::size_t shown = std::min<std::size_t>(sd.rows.size(), 8);
    const float bodyH = sd.rows.empty() ? kRowH : kRowH * static_cast<float>(shown);
    const float moreH = sd.rows.size() > shown ? 20.0f : 0.0f;
    const float menuH = 26.0f + bodyH + moreH + 8.0f;
    auto menuConfig = hanabi::surface::menu(inputW, menuH, 7);
    menuConfig.with_absolute_position()
        .with_translate(absX + gutter, absY - menuH - 6.0f)
        .with_debug_name("drafts_popover");
    auto menu = div(ctx, mk(parent, 3150), menuConfig);
    div(ctx, mk(menu.ent(), 1),
        ComponentConfig{}
            .with_label("SAVED DRAFTS")
            .with_size(ComponentSize{percent(1.0f), pixels(26)})
            .with_margin(Margin{.left = pixels(hanabi::slash_row::kPad)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Left)
            .with_debug_name("drafts_popover_title"));
    if (sd.rows.empty()) {
        div(ctx, mk(menu.ent(), 2),
            ComponentConfig{}
                .with_label(sd.pending ? "Loading your saved drafts\xe2\x80\xa6" : sd.note)
                .with_size(ComponentSize{percent(1.0f), pixels(kRowH)})
                .with_margin(Margin{.left = pixels(hanabi::slash_row::kPad)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name("drafts_popover_note"));
        return;
    }
    for (std::size_t i = 0; i < shown; ++i) {
        const api::drafts::ServerDraft& d = sd.rows[i];
        auto row = button(ctx, mk(menu.ent(), 10 + static_cast<int>(i)),
            hanabi::surface::option_row(inputW - 8.0f, kRowH, false, 8)
                .with_label(api::drafts::first_line(d.body))
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name("draft_row_" + std::to_string(i)));
        if (row) {
            sd.picked = d.body;
            sd.open = false;
            app.request_composer_focus();
        }
    }
    if (sd.rows.size() > shown)
        div(ctx, mk(menu.ent(), 3),
            ComponentConfig{}
                .with_label(std::to_string(sd.rows.size() - shown) + " more on the web")
                .with_size(ComponentSize{percent(1.0f), pixels(18)})
                .with_margin(Margin{.left = pixels(hanabi::slash_row::kPad)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::MICRO)
                .with_alignment(TextAlignment::Left)
                .with_debug_name("drafts_popover_more"));
}

void MainPaneSystem::render_plan_popover(UIContext<InputAction>& ctx, Entity& parent,
                         AppComponent& app, Entity& anchorEnt,
                         const api::Session& session) {
    const bool hasPlan = session.plan && !session.plan->steps.empty();
    const bool hasGoal = session.goal &&
                         session.goal->phase != api::GoalPhase::Cleared;
    if (!hasPlan && !hasGoal) app.planPopoverOpen = false;
    if (!app.planPopoverOpen && !planPopoverWasOpen_) return;

    auto popRoot = mk(parent, 3400);
    RectangleType anchor =
        anchorEnt.get<afterhours::ui::UIComponent>().rect();
    anchor.y -= 24.0f;
    if (!app.planPopoverOpen) {
        afterhours::ui::imm::popover(
            ctx, popRoot, anchor, app.planPopoverOpen,
            afterhours::ui::overlay::Placement::Above);
        planPopoverWasOpen_ = false;
        return;
    }
    planPopoverWasOpen_ = true;

    constexpr float kPopW = 372.0f;
    constexpr float kRowH = 30.0f;
    float popH = 42.0f;
    if (hasGoal) {
        popH += 46.0f;
        if (!session.goal->done_when.empty()) popH += 20.0f;
        if (!session.goal->note.empty()) popH += 20.0f;
    }
    if (hasPlan)
        popH += 30.0f + kRowH * static_cast<float>(session.plan->steps.size());
    popH += 8.0f;

    const auto previousSurface = ctx.theme.surface;
    ctx.theme.surface = theme::panel_bg_2();
    auto pop = afterhours::ui::imm::popover(
        ctx, popRoot, anchor, app.planPopoverOpen,
        afterhours::ui::overlay::Placement::Above,
        hanabi::surface::menu(kPopW, popH, 7)
            .with_padding(Padding{.top = pixels(8),
                                  .right = pixels(10),
                                  .bottom = pixels(8),
                                  .left = pixels(10)})
            .with_debug_name("plan_popover"));
    ctx.theme.surface = previousSurface;
    if (!pop) return;
    publish_popover_occluder(pop.ent());

    const std::string title = hasGoal && hasPlan
                                  ? "Goal and plan"
                                  : (hasPlan ? "Plan" : "Goal");
    div(ctx, mk(pop.ent(), 1),
        ComponentConfig{}
            .with_label(title)
            .with_size(ComponentSize{percent(1.0f), pixels(26)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::CHROME_BODY)
            .with_font_weight(theme::type::EMPHASIS)
            .with_alignment(TextAlignment::Left)
            .with_debug_name("plan_popover_title"));

    int key = 10;
    if (hasGoal) {
        const api::SessionGoal& goal = *session.goal;
        const std::string heading =
            std::string("GOAL  ·  ") + goal_phase_label(goal.phase);
        div(ctx, mk(pop.ent(), key++),
            ComponentConfig{}
                .with_label(heading)
                .with_size(ComponentSize{percent(1.0f), pixels(18)})
                .with_transparent_bg()
                .with_custom_text_color(
                    goal.phase == api::GoalPhase::Blocked
                        ? theme::status_blocked()
                        : (goal.phase == api::GoalPhase::Completed
                               ? theme::status_review()
                               : theme::accent()))
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_debug_name("goal_phase"));
        div(ctx, mk(pop.ent(), key++),
            ComponentConfig{}
                .with_label(goal.objective)
                .with_size(ComponentSize{percent(1.0f), pixels(24)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name("goal_objective"));
        if (!goal.done_when.empty()) {
            div(ctx, mk(pop.ent(), key++),
                ComponentConfig{}
                    .with_label("Done when: " + goal.done_when)
                    .with_size(ComponentSize{percent(1.0f), pixels(20)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name("goal_done_when"));
        }
        if (!goal.note.empty()) {
            div(ctx, mk(pop.ent(), key++),
                ComponentConfig{}
                    .with_label(goal.note)
                    .with_size(ComponentSize{percent(1.0f), pixels(20)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name("goal_note"));
        }
    }

    if (hasPlan) {
        const api::SessionPlan& plan = *session.plan;
        std::string heading = plan.title.empty() ? "PLAN" : plan.title;
        heading += "  ·  " + std::to_string(plan.completed()) + " of " +
                   std::to_string(plan.steps.size());
        div(ctx, mk(pop.ent(), key++),
            ComponentConfig{}
                .with_label(heading)
                .with_size(ComponentSize{percent(1.0f), pixels(26)})
                .with_margin(Margin{.top = pixels(hasGoal ? 4.0f : 0.0f)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name("plan_heading"));
        for (size_t i = 0; i < plan.steps.size(); ++i) {
            const auto& step = plan.steps[i];
            const std::string stepText =
                step.text.empty() ? "(unnamed step)" : step.text;
            const std::string rowText =
                stepText + "  · " + plan_status_label(step.status);
            auto row = div(ctx, mk(pop.ent(), key++),
                ComponentConfig{}
                    .with_label(rowText)
                    .with_size(ComponentSize{percent(1.0f), pixels(kRowH)})
                    .with_transparent_bg()
                    .with_custom_text_color(
                        step.status == api::SessionPlanStep::Status::Cancelled
                            ? theme::text_secondary()
                            : theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_on_draw_fg([status = step.status](RectangleType r) {
                        draw_plan_status(r, status);
                    })
                    .with_debug_name("plan_step_" + std::to_string(i)));
            row.ent().get<afterhours::ui::HasLabel>().set_text_inset(
                Vector2Type{28.0f, 0.0f});
            row.ent().get<afterhours::ui::HasLabel>().text_x_offset = 23.0f;
        }
    }
}

void MainPaneSystem::render_fold_popover(UIContext<InputAction>& ctx, Entity& parent,
                         AppComponent& app, Entity& anchorEnt,
                         hanabi::fold::Mode current) {
    if (!app.foldPopoverOpen && !foldPopoverWasOpen_) return;
    constexpr float kRowH = 30.0f;
    constexpr float kPopW = 230.0f;
    const auto& choices = hanabi::fold::all();
    const float popH = kRowH * static_cast<float>(choices.size()) + 8.0f;
    const RectangleType anchor =
        anchorEnt.get<afterhours::ui::UIComponent>().rect();
    auto popRoot = mk(parent, 3500);
    if (!app.foldPopoverOpen) {
        afterhours::ui::imm::popover(ctx, popRoot, anchor, app.foldPopoverOpen,
                                     afterhours::ui::overlay::Placement::Above);
        foldPopoverWasOpen_ = false;
        return;
    }
    foldPopoverWasOpen_ = true;
    auto pop = afterhours::ui::imm::popover(
        ctx, popRoot, anchor, app.foldPopoverOpen,
        afterhours::ui::overlay::Placement::Above,
        ComponentConfig{}
            .with_size(ComponentSize{pixels(kPopW), pixels(popH)})
            .with_custom_background(theme::panel_bg_2())
            .with_border(theme::border(), pixels(1.0f))
            .with_padding(Padding{.top = pixels(4), .bottom = pixels(4)})
            .with_roundness(0.25f)
            .with_render_layer(7)
            .with_debug_name("fold_popover"));
    if (!pop) return;
    publish_popover_occluder(pop.ent());
    for (size_t i = 0; i < choices.size(); ++i) {
        const auto& c = choices[i];
        const bool selected = c.mode == current;
        auto row = button(ctx, mk(pop.ent(), static_cast<int>(i)),
            ComponentConfig{}
                .with_label(std::string(c.name) + "   \xc2\xb7   " +
                            std::string(c.note))
                .with_size(ComponentSize{percent(1.0f), pixels(kRowH)})
                .with_custom_background(selected ? theme::selected_bg()
                                                 : theme::panel_bg_2())
                .with_custom_hover_bg(
                    theme::hover_over(theme::panel_bg_2()))
                .with_custom_text_color(selected ? theme::text_primary()
                                                 : theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_padding(Padding{.left = pixels(26)})
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.0f)
                .with_render_layer(8)
                .with_on_draw_fg([selected](RectangleType r) {
                    // Drawn, not typed: Roboto has no geometric shapes and
                    // a codepoint it lacks paints nothing (gap #48).
                    hanabi::glyph::radio(
                        RectangleType{r.x + 8.0f, r.y, 12.0f, r.height},
                        selected,
                        selected ? theme::accent() : theme::text_faint());
                })
                .with_debug_name("fold_row_" + std::to_string(i)));
        // The session is resolved when the press lands, not captured: the
        // pane may have switched between build and activation.
        hanabi::ui::act_on_press(row, [&app, mode = c.mode] {
            if (!app.pane().openSession) return;
            Settings::get().set_tool_fold(app.pane().openSession->summary.id,
                                          hanabi::fold::to_int(mode));
            // The sub-agent rollups share this set but aren't tool rows,
            // so every view's disclosure is left exactly as its reader
            // left it.
            std::vector<std::string> rollups;
            for (const std::string& key : app.expandedPiles)
                if (model::is_subagent_rollup_key(key)) rollups.push_back(key);
            app.expandedPiles.clear();
            app.collapsedPiles.clear();
            for (const std::string& key : rollups)
                app.expandedPiles.insert(key);
            model::transcript_ledgers().mark_all_dirty();
            app.foldPopoverOpen = false;
        });
    }
}

void MainPaneSystem::render_folder_popover(UIContext<InputAction>& ctx, Entity& parent,
                           AppComponent& app, Entity& anchorEnt) {
    if (!app.folderPopoverOpen && !folderPopoverWasOpen_) return;
    constexpr float kRowH = 30.0f;
    const float popH = kRowH * static_cast<float>(app.webFolders.folders.size() + 1) + 8.0f;
    const RectangleType anchor = anchorEnt.get<afterhours::ui::UIComponent>().rect();
    auto popRoot = mk(parent, 3650);
    if (!app.folderPopoverOpen) {
        afterhours::ui::imm::popover(ctx, popRoot, anchor, app.folderPopoverOpen,
                                     afterhours::ui::overlay::Placement::Above);
        folderPopoverWasOpen_ = false;
        return;
    }
    folderPopoverWasOpen_ = true;
    auto pop = afterhours::ui::imm::popover(
        ctx, popRoot, anchor, app.folderPopoverOpen,
        afterhours::ui::overlay::Placement::Above,
        ComponentConfig{}
            .with_size(ComponentSize{pixels(260), pixels(popH)})
            .with_custom_background(theme::panel_bg_2())
            .with_border(theme::border(), pixels(1.0f))
            .with_padding(Padding{.top = pixels(4), .bottom = pixels(4)})
            .with_corner_radius(12.0f).with_render_layer(7)
            .with_debug_name("folder_popover"));
    if (!pop) return;
    publish_popover_occluder(pop.ent());
    int slot = 0;
    const auto row = [&](const std::string& label, const std::string& id,
                         const std::string& dbg) {
        const bool selected = app.newThreadFolderId == id;
        auto hit = button(ctx, mk(pop.ent(), slot++),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{percent(1.0f), pixels(kRowH)})
                .with_custom_background(selected ? theme::selected_bg() : theme::panel_bg_2())
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                .with_custom_text_color(selected ? theme::text_primary() : theme::text_secondary())
                .with_font_size(theme::type::SM).with_alignment(TextAlignment::Left)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.0f).with_render_layer(8)
                .with_on_draw_fg([selected](RectangleType r) {
                    hanabi::glyph::radio(RectangleType{r.x + 8.0f, r.y, 12.0f, r.height},
                                         selected, selected ? theme::accent() : theme::text_faint());
                })
                .with_debug_name(dbg));
        hit.ent().get<afterhours::ui::HasLabel>().text_x_offset = 21.0f;
        if (hit) { app.newThreadFolderId = id; app.folderPopoverOpen = false; }
    };
    row("None", "", "folder_row_none");
    for (const auto& f : app.webFolders.folders) row(f.name, f.id, "folder_row_" + f.id);
}

void MainPaneSystem::render_options_popover(UIContext<InputAction>& ctx, Entity& parent,
                            AppComponent& app, Entity& anchorEnt) {
    if (!app.optionsPopoverOpen && !optionsPopoverWasOpen_) return;
    constexpr float kRowH = 34.0f;
    const auto setups = Settings::get().get_launch_setups();
    const float popH = 42.0f + kRowH * static_cast<float>(setups.size() + 1) + 8.0f;
    const RectangleType anchor = anchorEnt.get<afterhours::ui::UIComponent>().rect();
    auto popRoot = mk(parent, 3700);
    if (!app.optionsPopoverOpen) {
        afterhours::ui::imm::popover(ctx, popRoot, anchor, app.optionsPopoverOpen,
                                     afterhours::ui::overlay::Placement::Above);
        optionsPopoverWasOpen_ = false;
        return;
    }
    optionsPopoverWasOpen_ = true;
    auto pop = afterhours::ui::imm::popover(
        ctx, popRoot, anchor, app.optionsPopoverOpen,
        afterhours::ui::overlay::Placement::Above,
        ComponentConfig{}
            .with_size(ComponentSize{pixels(320), pixels(popH)})
            .with_custom_background(theme::panel_bg_2())
            .with_border(theme::border(), pixels(1.0f))
            .with_padding(Padding{.top = pixels(8), .bottom = pixels(8),
                                  .left = pixels(8), .right = pixels(8)})
            .with_corner_radius(12.0f).with_render_layer(7)
            .with_debug_name("options_popover"));
    if (!pop) return;
    publish_popover_occluder(pop.ent());
    div(ctx, mk(pop.ent(), 900),
        ComponentConfig{}.with_label("Saved setups")
            .with_size(ComponentSize{percent(1.0f), pixels(26)})
            .with_transparent_bg().with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::CHROME_BODY)
            .with_font_weight(theme::type::EMPHASIS)
            .with_alignment(TextAlignment::Left).with_render_layer(8)
            .with_debug_name("options_title"));
    int slot = 0;
    for (const auto& setup : setups) {
        auto row = button(ctx, mk(pop.ent(), slot),
            ComponentConfig{}
                .with_label(setup.name)
                .with_size(ComponentSize{percent(1.0f), pixels(kRowH)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_custom_background(theme::panel_bg_2())
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM).with_alignment(TextAlignment::Left)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f).with_render_layer(8)
                .with_debug_name("options_setup_" + std::to_string(slot)));
        auto remove = button(ctx, mk(row.ent(), 1),
            ComponentConfig{}.with_label("Remove")
                .with_size(ComponentSize{pixels(64), pixels(24)})
                .with_margin(Margin{.left = pixels(220)})
                .with_transparent_bg().with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_click_activation(ClickActivationMode::Press)
                .with_render_layer(9)
                .with_debug_name("options_remove_" + std::to_string(slot)));
        ++slot;
        if (remove) { Settings::get().remove_launch_setup(setup.name); return; }
        if (row) {
            Settings::get().set_default_model(setup.model.empty() ? "default" : setup.model);
            Settings::get().set_default_effort(setup.effort);
            app.newThreadHarness = setup.harness;
            app.newThreadSelection = setup.selection;
            app.newThreadFast = setup.fast;
            app.newThreadSpaceId.clear();
            for (const auto& sp : app.spaces) if (sp.id == setup.space) app.newThreadSpaceId = sp.id;
            app.newThreadFolderId.clear();
            for (const auto& f : app.webFolders.folders) if (f.id == setup.folder) app.newThreadFolderId = f.id;
            app.pendingNodeIds = setup.nodes;
            app.pendingNodeId = setup.nodes.empty() ? std::string() : setup.nodes.front();
            app.newThreadSensitiveAsk = setup.sensitive == 1;
            app.newThreadBornSensitive = setup.sensitive == 2;
            app.optionsPopoverOpen = false;
        }
    }
    auto save = button(ctx, mk(pop.ent(), 901),
        ComponentConfig{}.with_label("Save current setup")
            .with_size(ComponentSize{percent(1.0f), pixels(kRowH)})
            .with_custom_background(theme::panel_bg_2())
            .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
            .with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::SM).with_alignment(TextAlignment::Left)
            .with_click_activation(ClickActivationMode::Press)
            .with_corner_radius(6.0f).with_render_layer(8)
            .with_debug_name("options_save_setup"));
    if (save) {
        Settings::LaunchSetup x;
        int n = 1;
        const auto taken = [&](const std::string& name) {
            for (const auto& y : setups) if (y.name == name) return true;
            return false;
        };
        while (taken("Setup " + std::to_string(n))) ++n;
        x.name = "Setup " + std::to_string(n);
        x.model = Settings::get().get_default_model();
        x.effort = Settings::get().get_default_effort();
        x.harness = app.newThreadHarness;
        x.selection = app.newThreadSelection;
        x.space = app.newThreadSpaceId;
        x.folder = app.newThreadFolderId;
        x.nodes = app.pendingNodeIds;
        x.fast = app.newThreadFast;
        x.sensitive = app.newThreadBornSensitive ? 2 : app.newThreadSensitiveAsk ? 1 : 0;
        Settings::get().add_launch_setup(std::move(x));
    }
}

void MainPaneSystem::render_node_popover(UIContext<InputAction>& ctx, Entity& parent,
                         AppComponent& app, Entity& anchorEnt,
                         const api::Session* session) {
    // Closed, this still scanned every session for an attached node to
    // price a panel nobody had opened -- the model popover's pattern,
    // with one closing call so dismissal keeps its final frame.
    if (!app.nodePopoverOpen && !nodePopoverWasOpen_) return;
    constexpr float kRowH = 30.0f;
    constexpr float kPopW = 300.0f;
    const std::vector<api::NodeInfo>& roster = app.nodeRoster;
    std::string note;
    if (!app.nodeRosterLoaded) note = "Looking for your nodes\xe2\x80\xa6";
    else if (!app.nodeRosterError.empty()) note = app.nodeRosterError;
    else if (roster.empty()) note = "No node is announcing";
    else if (!app.nodeAttachError.empty()) note = app.nodeAttachError;
    // The allocation board's door, drawn only while the board holds a
    // node -- announcing, or held by a thread in the catalog.
    const bool boardDoor = nodes_hold_data(app);
    const size_t rows = roster.size() + (note.empty() ? 0 : 1) +
                        (boardDoor ? 1 : 0) + (session ? 0 : 1);
    const float popH = kRowH * static_cast<float>(rows) + 8.0f;
    const RectangleType anchor =
        anchorEnt.get<afterhours::ui::UIComponent>().rect();
    auto popRoot = mk(parent, 3600);
    if (!app.nodePopoverOpen) {
        afterhours::ui::imm::popover(ctx, popRoot, anchor, app.nodePopoverOpen,
                                     afterhours::ui::overlay::Placement::Above);
        nodePopoverWasOpen_ = false;
        return;
    }
    nodePopoverWasOpen_ = true;
    auto pop = afterhours::ui::imm::popover(
        ctx, popRoot, anchor, app.nodePopoverOpen,
        afterhours::ui::overlay::Placement::Above,
        ComponentConfig{}
            .with_size(ComponentSize{pixels(kPopW), pixels(popH)})
            .with_custom_background(theme::panel_bg_2())
            .with_border(theme::border(), pixels(1.0f))
            .with_padding(Padding{.top = pixels(4), .bottom = pixels(4)})
            .with_roundness(0.25f)
            .with_render_layer(7)
            .with_debug_name("node_popover"));
    if (!pop) return;
    publish_popover_occluder(pop.ent());
    int slot = 0;
    if (!note.empty()) {
        auto noteRow = div(ctx, mk(pop.ent(), 900),
            ComponentConfig{}
                .with_label(fmtutil::ellipsize(note, 60))
                .with_size(ComponentSize{percent(1.0f), pixels(kRowH)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_render_layer(8)
                .with_debug_name("node_popover_note"));
        noteRow.ent().get<afterhours::ui::HasLabel>().text_x_offset = 7.0f;
    }
    const bool attaching = app.nodeAttachFuture.valid();
    if (!session) {
        const bool automatic = app.pendingNodeIds.empty() && app.pendingNodeId.empty();
        auto row = button(ctx, mk(pop.ent(), 902),
            ComponentConfig{}
                .with_label("Automatic")
                .with_size(ComponentSize{percent(1.0f), pixels(kRowH)})
                .with_custom_background(automatic ? theme::selected_bg() : theme::panel_bg_2())
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                .with_custom_text_color(automatic ? theme::text_primary() : theme::text_secondary())
                .with_font_size(theme::type::SM).with_alignment(TextAlignment::Left)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.0f).with_render_layer(8)
                .with_on_draw_fg([automatic](RectangleType r) {
                    hanabi::glyph::radio(RectangleType{r.x + 8.0f, r.y, 12.0f, r.height},
                                         automatic, automatic ? theme::accent() : theme::text_faint());
                })
                .with_debug_name("node_row_automatic"));
        row.ent().get<afterhours::ui::HasLabel>().text_x_offset = 21.0f;
        if (row) { app.pendingNodeIds.clear(); app.pendingNodeId.clear(); }
    }
    for (size_t i = 0; i < roster.size(); ++i) {
        const api::NodeInfo& n = roster[i];
        bool selected = false;
        if (session) {
            selected = std::find(session->attached_nodes.begin(),
                                 session->attached_nodes.end(),
                                 n.id) != session->attached_nodes.end();
        } else {
            selected = n.id == app.pendingNodeId ||
                       std::find(app.pendingNodeIds.begin(), app.pendingNodeIds.end(), n.id) !=
                           app.pendingNodeIds.end();
        }
        std::string label = n.id;
        if (Settings::get().get_node_picker_kinds()) {
            std::string facts;
            if (!n.os.empty()) facts = n.os;
            if (!n.host_class.empty())
                facts += (facts.empty() ? "" : " ") + n.host_class;
            if (!facts.empty()) label += "   \xc2\xb7   " + facts;
        }
        auto row = button(ctx, mk(pop.ent(), slot++),
            ComponentConfig{}
                .with_label(fmtutil::ellipsize(label, 48))
                .with_size(ComponentSize{percent(1.0f), pixels(kRowH)})
                .with_custom_background(selected ? theme::selected_bg()
                                                 : theme::panel_bg_2())
                .with_custom_hover_bg(
                    theme::hover_over(theme::panel_bg_2()))
                .with_custom_text_color(selected ? theme::text_primary()
                                                 : theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.0f)
                .with_render_layer(8)
                .with_on_draw_fg([selected](RectangleType r) {
                    hanabi::glyph::radio(
                        RectangleType{r.x + 8.0f, r.y, 12.0f, r.height},
                        selected,
                        selected ? theme::accent() : theme::text_faint());
                })
                .with_debug_name("node_row_" + std::to_string(i)));
        row.ent().get<afterhours::ui::HasLabel>().text_x_offset = 21.0f;
        // The intended target is captured BY VALUE at build time: the
        // session id this row was drawn for, and this node's id. A press
        // that lands after the pane switched still acts on the row the
        // reader saw, never on whatever is open now.
        const std::string sid = session ? session->summary.id : std::string();
        hanabi::ui::act_on_press(
            row, [&app, sid, nid = n.id, selected, attaching] {
                if (!sid.empty()) {
                    if (selected || attaching) return;
                    std::shared_ptr<api::Client> c = app.client;
                    app.nodeAttachSession = sid;
                    app.nodeAttachError.clear();
                    app.nodeAttachFuture = std::async(
                        std::launch::async,
                        [c, sid, nid] { return c->attach_node(sid, nid); });
                    app.nodePopoverOpen = false;
                } else {
                    // Several nodes can stage. The panel stays open so
                    // the next one is one press away, not a reopen.
                    if (selected) {
                        app.pendingNodeIds.erase(
                            std::remove(app.pendingNodeIds.begin(), app.pendingNodeIds.end(), nid),
                            app.pendingNodeIds.end());
                        if (app.pendingNodeId == nid) app.pendingNodeId.clear();
                    } else {
                        app.pendingNodeIds.push_back(nid);
                    }
                    app.pendingNodeId = app.pendingNodeIds.empty()
                                            ? std::string()
                                            : app.pendingNodeIds.front();
                }
            });
    }
    if (boardDoor) {
        auto door = button(ctx, mk(pop.ent(), 901),
            ComponentConfig{}
                .with_label("See every nodeâ¦")
                .with_size(ComponentSize{percent(1.0f), pixels(kRowH)})
                .with_custom_background(theme::panel_bg_2())
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_click_activation(ClickActivationMode::Press)
                .with_roundness(0.0f)
                .with_render_layer(8)
                .with_debug_name("node_popover_board"));
        door.ent().get<afterhours::ui::HasLabel>().text_x_offset = 21.0f;
        if (door) {
            app.nodePopoverOpen = false;
            app.requestOpenTab = model::surface_tab_id(model::Surface::Nodes);
            app.requestOpenTabKeep = true;
            app.view = SmartView::Chat;
        }
    }
}

ComponentConfig MainPaneSystem::launch_chip_cfg(const std::string& label, const char* icon,
                                       theme::Color tint,
                                       const std::string& debugName,
                                       int effortFilled, int effortTotal) {
    const std::string iconName = icon;
    const bool glyphOnly = label.empty();
    const theme::Color ground = theme::over_opacity(
        theme::roles().tab_ink, theme::header(), 0.07);
    return hanabi::ui::built_config(ComponentConfig{}
        .with_size(ComponentSize{pixels(launch_chip_w(label, effortTotal > 0)), pixels(26)})
        .with_padding(Padding{})
        .with_flex_direction(FlexDirection::Row)
        .with_flex_wrap(FlexWrap::NoWrap)
        .with_align_items(AlignItems::Center)
        .with_margin(Margin{.right = pixels(6)})
        .with_custom_background(ground)
        .with_custom_hover_bg(theme::hover_over(ground))
        .with_border(theme::over_opacity(theme::roles().tab_ink, ground, 0.14),
                     pixels(1.0f))
        .with_custom_text_color(tint)
        .with_font_size(theme::type::CHROME_BODY)
        .with_font_weight(theme::type::EMPHASIS)
        .with_cursor(afterhours::ui::CursorType::Pointer)
        .with_alignment(TextAlignment::Left)
        .with_click_activation(ClickActivationMode::Press)
        .with_corner_radius(13.0f)
        .with_on_draw_fg([iconName, tint, glyphOnly, effortFilled, effortTotal](RectangleType rr) {
            hanabi::icons::draw_at(iconName,
                                   glyphOnly ? rr.x + rr.width * 0.5f : rr.x + 15.0f,
                                   rr.y + rr.height * 0.5f, 12.0f, tint);
            if (glyphOnly) return;
            const float cy = rr.y + rr.height * 0.5f;
            if (effortTotal > 0) {
                theme::Color dim = tint;
                dim.a = static_cast<unsigned char>(dim.a * 0.28f);
                const float x = rr.x + rr.width - 10.0f -
                                static_cast<float>(effortTotal) * 5.0f + 2.0f;
                for (int i = 0; i < effortTotal; ++i)
                    afterhours::draw_rectangle_rounded(
                        RectangleType{x + static_cast<float>(i) * 5.0f, cy - 4.0f,
                                      3.0f, 8.0f},
                        0.3f, 4, i < effortFilled ? theme::accent() : dim);
                return;
            }
            const float cx = rr.x + rr.width - 10.0f;
            afterhours::draw_line_ex({cx - 3.0f, cy - 1.0f}, {cx, cy - 4.0f}, 1.2f, tint);
            afterhours::draw_line_ex({cx, cy - 4.0f}, {cx + 3.0f, cy - 1.0f}, 1.2f, tint);
            afterhours::draw_line_ex({cx - 3.0f, cy + 1.0f}, {cx, cy + 4.0f}, 1.2f, tint);
            afterhours::draw_line_ex({cx, cy + 4.0f}, {cx + 3.0f, cy + 1.0f}, 1.2f, tint);
        })
        .with_debug_name(debugName));
}

void MainPaneSystem::render_queue(UIContext<InputAction>& ctx, Entity& parent,
                  AppComponent& app, int paneIndex, float paneW) {
    Pane& ownPane = app.panes[static_cast<std::size_t>(app.clamp_pane(paneIndex))];
    const std::string id = ownPane.selectedId;
    if (id.empty()) return;
    const api::Session* session = ownPane.openSession ? &*ownPane.openSession : nullptr;
    const auto rows = app.queue_rows(id, session);
    const int deliverAt = hanabi::composer_queue::last_deliverable(rows);
    const bool canOps =
        app.client_for(id) && app.client_for(id)->supports_server_queue();
    int slot = 100;
    const auto strip = [&](const std::string& words, const char* dbg) {
        auto card = div(ctx, mk(parent, slot++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(std::max(0.0f, paneW - 28.0f)), pixels(34)})
                .with_margin(Margin{.top = pixels(5), .left = pixels(14)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_padding(Padding{.top = pixels(7), .right = pixels(10),
                                      .bottom = pixels(7), .left = pixels(10)})
                .with_custom_background(theme::over_opacity(
                    theme::roles().tab_ink, theme::canvas(), 0.045))
                .with_border(theme::hairline_on(theme::canvas()), pixels(1.0f))
                .with_corner_radius(9.0f)
                .with_debug_name(dbg));
        div(ctx, mk(card.ent(), 1),
            ComponentConfig{}
                .with_label(words)
                .with_size(ComponentSize{pixels(std::max(30.0f, paneW - 220.0f)), pixels(20)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name("clear_strip_text"));
        return card;
    };
    const auto small = [&](Entity& card, int cid, const std::string& label, float w,
                           const std::string& dbg, bool accent = false) {
        return button(ctx, mk(card, cid),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(w), pixels(20)})
                .with_margin(Margin{.left = pixels(4)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::hover_over(theme::canvas()))
                .with_custom_text_color(accent ? theme::accent() : theme::text_secondary())
                .with_font_size(theme::type::MICRO)
                .with_font_weight(theme::type::EMPHASIS)
                .with_alignment(TextAlignment::Center)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f)
                .with_debug_name(dbg));
    };

    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto& row = rows[i];
        using Kind = hanabi::composer_queue::Kind;
        const bool expanded = row.input != 0 && app.expandedQueued.count(row.input) != 0;
        const float h = queued_row_h(row, expanded);
        const theme::Color fill = theme::over_opacity(
            theme::roles().tab_ink, theme::canvas(),
            row.kind == Kind::Outgoing ? 0.06 : 0.045);
        auto card = div(ctx, mk(parent, slot++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(std::max(0.0f, paneW - 28.0f)), pixels(h)})
                .with_margin(Margin{.top = pixels(i == 0 ? 8.0f : 5.0f), .left = pixels(14)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(expanded ? AlignItems::FlexStart : AlignItems::Center)
                .with_padding(Padding{.top = pixels(7), .right = pixels(10),
                                      .bottom = pixels(7), .left = pixels(10)})
                .with_custom_background(fill)
                .with_border(theme::hairline_on(fill), pixels(1.0f))
                .with_corner_radius(9.0f)
                .with_debug_name("queued_card_" + std::to_string(i)));
        const bool server = row.kind == Kind::Server && canOps;
        float controls = 10.0f;
        if (server) controls += 62.0f + 36.0f + 22.0f + (hanabi::composer_queue::expandable(row) ? 40.0f : 0.0f);
        if (static_cast<int>(i) == deliverAt) controls += paneW < 420.0f ? 24.0f : 86.0f;
        if (row.kind != Kind::Server) controls += 130.0f;
        std::string words = row.text;
        if (words.empty() && !row.files.empty()) words = row.files.front().name;
        if (!row.author_name.empty()) words = row.author_name + ": " + words;
        auto textCfg = hanabi::ui::built_config(ComponentConfig{}
                .with_label(words)
                .with_size(ComponentSize{
                    pixels(std::max(30.0f, paneW - 48.0f - controls)),
                    pixels(h - 14.0f)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(composer_font_px())
                .with_line_height(pixels(composer_line_h()))
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("queued_text_" + std::to_string(i)));
        if (!expanded) textCfg.with_text_overflow(TextOverflow::Ellipsis);
        if (hanabi::composer_queue::expandable(row) && row.input != 0) {
            auto text = button(ctx, mk(card.ent(), 1),
                               textCfg.with_click_activation(ClickActivationMode::Press));
            if (text) {
                if (expanded) app.expandedQueued.erase(row.input);
                else app.expandedQueued.insert(row.input);
            }
        } else {
            div(ctx, mk(card.ent(), 1), textCfg);
        }
        if (row.kind == Kind::Held) {
            div(ctx, mk(card.ent(), 8),
                ComponentConfig{}
                    .with_label("held while you edit")
                    .with_size(ComponentSize{pixels(120), pixels(20)})
                    .with_margin(Margin{.left = pixels(10)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::MICRO)
                    .with_alignment(TextAlignment::Right)
                    .with_debug_name("queued_held_" + std::to_string(i)));
            continue;
        }
        if (row.kind == Kind::Outgoing) {
            div(ctx, mk(card.ent(), 8),
                ComponentConfig{}
                    .with_label("sending\xe2\x80\xa6")
                    .with_size(ComponentSize{pixels(120), pixels(20)})
                    .with_margin(Margin{.left = pixels(10)})
                    .with_transparent_bg()
                    .with_custom_text_color(theme::text_secondary())
                    .with_font_size(theme::type::MICRO)
                    .with_alignment(TextAlignment::Right)
                    .with_debug_name("queued_sending_" + std::to_string(i)));
            continue;
        }
        if (!canOps) continue;
        const auto queue_job = [&](api::QueueOpKind op) {
            AppComponent::QueueJob job;
            job.kind = AppComponent::QueueJob::Kind::Op;
            job.sessionId = id;
            job.pane = paneIndex;
            job.op = op;
            job.input = row.input;
            app.queueJobs.push_back(std::move(job));
        };
        if (small(card.ent(), 4, "Send now", 58, "queued_send_now_" + std::to_string(i)))
            queue_job(api::QueueOpKind::Deliver);
        // A preview can't seed an edit. The button appears only when
        // the journal row supplied the whole message.
        if (row.full_text && small(card.ent(), 5, "Edit", 32, "queued_edit_" + std::to_string(i))) {
            const auto target = app.composer_target_for(paneIndex);
            auto& state = staged_state(target);
            if (state.attachments.empty()) {
                // The click put focus on the button, so the edit
                // opened with the caret nowhere and typing went
                // missing until a second click in the field. The
                // queue renders before this pane's field, so the
                // refocus lands in the same composer this frame.
                if (open_queued_edit(app, paneIndex, row, state.replyDraft))
                    app.refocusComposer = true;
            } else {
                app.slashNotice = "Stash the draft's attachments before editing a queued message.";
                app.slashNoticePane = paneIndex;
            }
        } else if (!row.full_text) {
            div(ctx, mk(card.ent(), 5),
                ComponentConfig{}.with_size(ComponentSize{pixels(36), pixels(20)})
                    .with_transparent_bg().with_debug_name("queued_edit_absent"));
        }
        if (hanabi::composer_queue::expandable(row) &&
            small(card.ent(), 6, "Copy", 36, "queued_copy_" + std::to_string(i)))
            hanabi::clipboard::set_text(row.text);
        if (small(card.ent(), 3, "\xc3\x97", 18, "queued_remove_" + std::to_string(i)))
            queue_job(api::QueueOpKind::Remove);
        if (static_cast<int>(i) == deliverAt) {
            const bool stopping = app.interruptPending;
            const std::string label = paneW < 420.0f ? std::string("\xe2\x80\xba")
                                      : stopping ? std::string("Stopping\xe2\x80\xa6")
                                                 : std::string("Deliver now");
            if (small(card.ent(), 2, label, paneW < 420.0f ? 20.0f : 82.0f,
                      "queued_deliver_now", true) && !stopping) {
                app.requestInterruptId = id;
                app.requestInterruptPane = paneIndex;
            }
        }
    }
    // /clear stands under the queue, where the reference puts its
    // recall and clear-context strips.
    if (app.clearConfirming.count(id) != 0) {
        auto card = strip("Forget this conversation? The transcript stays.",
                          "clear_confirm");
        if (small(card.ent(), 2, "Clear", 48, "clear_confirm_yes", true)) {
            app.clearConfirming.erase(id);
            app.clearArmed.insert(id);
        }
        if (small(card.ent(), 3, "Cancel", 52, "clear_confirm_no"))
            app.clearConfirming.erase(id);
    } else if (app.clearArmed.count(id) != 0) {
        auto card = strip("Your next message starts fresh. The transcript stays.",
                          "clear_armed");
        if (small(card.ent(), 3, "Cancel", 52, "clear_armed_no"))
            app.clearArmed.erase(id);
    }
}

}  // namespace ecs
