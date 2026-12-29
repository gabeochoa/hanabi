// The settings rows that aren't shortcuts: cache, memory files,
// templates, appearance and the rest of the catalogue's own rows.
//
// Part of SettingsSystem, whose declarations and small helpers stay in
// settings_system.h.
#include "system_prelude.h"
#include "ui_imports.h"  // hanabi::ui::div, not the library's (check_div_routing.py)

#include "settings_system.h"

namespace ecs {

void SettingsSystem::row_name_with(UIContext<InputAction>& ctx, Entity& parent, int id,
                   const std::string& text, const std::string& suffix,
                   const std::string& dbg) {
    formRuled_ = true;
    std::string shown = rowTitle_.empty() ? text : rowTitle_;
    shown += suffix;
    const float px = form_body_px();
    pendingStack_ = content_w() < 280.0f;
    const float labelAvail = std::max(60.0f, content_w() - 22.0f - (pendingStack_ ? 0.0f : 54.0f));
    const auto lines = wrap_form_text(shown, px, labelAvail - 12.0f);
    const float rowH = lines.size() <= 1 ? FormMetrics::rowH
                           : 16.0f * static_cast<float>(lines.size()) + 16.0f;
    pendingRowH_ = rowH;
    auto line = div(ctx, mk(parent, id), ComponentConfig{}
            .with_size(ComponentSize{pixels(content_w()), pixels(rowH)})
            .with_flex_direction(FlexDirection::Row).with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_custom_background(revealRow_ ? theme::hover_bg() : card_color())
            .with_corner_radius(6.0f).with_debug_name(dbg + "_line"));
    const cat::Origin origin = rowOrigin_;
    auto mark = div(ctx, mk(line.ent(), 1), ComponentConfig{}
            .with_size(ComponentSize{pixels(14), pixels(14)})
            .with_transparent_bg().with_roundness(0.0f)
            .with_on_draw_fg([origin](RectangleType rc) { draw_origin_mark(rc, origin); })
            .with_debug_name(dbg + "_origin"));
    hanabi::a11y::set_name(mark.ent(), cat::origin_mark(origin));
    float labelW = 0.0f;
    for (const auto& ln : lines) labelW = std::max(labelW, std::ceil(theme::text_px(ln.c_str(), px)));
    labelW = std::clamp(labelW + 12.0f, 40.0f, labelAvail);
    auto words = div(ctx, mk(line.ent(), 2), ComponentConfig{}
            .with_size(ComponentSize{pixels(labelW), pixels(rowH)})
            .with_margin(Margin{.left = pixels(8)})
            .with_flex_direction(FlexDirection::Column).with_flex_wrap(FlexWrap::NoWrap)
            .with_justify_content(JustifyContent::Center)
            .with_transparent_bg().with_roundness(0.0f)
            .with_debug_name(dbg + "_name"));
    hanabi::a11y::set_name(words.ent(), shown);
    int k = 0;
    for (const auto& ln : lines) { ++k;
        div(ctx, mk(words.ent(), k), ComponentConfig{}
                .with_label(ln).with_size(ComponentSize{pixels(labelW), pixels(16)})
                .with_align_items(AlignItems::Center).with_transparent_bg()
                .with_custom_text_color(theme::text_primary()).with_font_size(px)
                .with_font_weight(afterhours::colors::FontWeight::Medium)
                .with_alignment(TextAlignment::Left).with_roundness(0.0f)
                .with_debug_name(dbg + "_name_" + std::to_string(k))); }
    pendingRowLine_ = &line.ent(); rowLine_ = &line.ent();
    pendingRowParent_ = &parent; pendingTitleEnd_ = 22.0f + labelW;
}

void SettingsSystem::render_cache_row(UIContext<InputAction>& ctx, Entity& parent,
                      AppComponent& app) {
    (void)app;
    row_name(ctx, parent, 20, "On-disk cache", "settings_cache_label");

    auto row = div(ctx, mk(parent, 21),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(content_w()), pixels(kCacheRowH)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::SpaceBetween)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("settings_cache_row"));
    anchor_control(row.ent());

    const std::uint64_t bytes = disk_usage_bytes();
    std::string usage = human_bytes(bytes);
    if (app.cacheWipeReported)
        usage += " · " + human_bytes(app.cacheWipeReclaimedBytes) +
                 " reclaimed";
    div(ctx, mk(row.ent(), 1),
        ComponentConfig{}
            .with_label(usage)
            .with_size(ComponentSize{children(), pixels(20)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Left)
            .with_roundness(0.0f)
            .with_debug_name("settings_cache_usage"));

    auto clear = button(ctx, mk(row.ent(), 2),
        ComponentConfig{}
            .with_label("Clear")
            .with_size(ComponentSize{pixels(76), pixels(24)})
            .with_custom_background(theme::over_opacity(theme::text_primary(), card_color(), 0.10))
            .with_custom_hover_bg(theme::button_hover_on(card_color()))
            .with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Center)
            .with_justify_content(JustifyContent::Center)
            .with_align_items(AlignItems::Center)
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_corner_radius(6.0f)
            .with_debug_name("settings_cache_clear"));
    if (clear || rowActivate_) {
        app.clear_transcript_cache();
        const auto result = api::disk_cache::wipe_all_report();
        app.cacheWipeReclaimedBytes = result.bytes_reclaimed;
        app.cacheWipeReported = true;
        invalidate_disk_usage();
    }
}

void SettingsSystem::render_export_row(UIContext<InputAction>& ctx, Entity& parent,
                       AppComponent& app) {
    (void)app;
    row_name(ctx, parent, 60, "Export", "settings_data_label");
    auto row = div(ctx, mk(parent, 61),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(content_w()), pixels(kExportRowH)})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("settings_export_row"));
    anchor_control(row.ent());

    static int s_exported = -1;  // -1 = not yet; >=0 = last export count
    const std::string dest = export_destination();
    std::string left = tilde(dest);
    if (s_exported >= 0) {
        const api::disk_cache::ExportTally tally = api::disk_cache::last_export_tally();
        left = "Exported " + std::to_string(s_exported) + " threads to " +
               tilde(dest) + " (Markdown + JSON/JSONL for " +
               std::to_string(tally.structured) + ")";
        if (tally.refused_seq > 0)
            left += "; " + std::to_string(tally.refused_seq) +
                    " Markdown only";
        if (tally.incomplete > 0)
            left += "; " + std::to_string(tally.incomplete) +
                    " incomplete";
    }
    div(ctx, mk(row.ent(), 1),
        ComponentConfig{}
            .with_label(left)
            .with_size(ComponentSize{percent(1.0f), pixels(18)})
            .with_transparent_bg()
            .with_custom_text_color(theme::text_secondary())
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_debug_name("settings_export_usage"));

    auto buttons = div(ctx, mk(row.ent(), 2),
        ComponentConfig{}
            .with_size(ComponentSize{percent(1.0f), pixels(28)})
            .with_margin(Margin{.top = pixels(6)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_justify_content(JustifyContent::FlexEnd)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("settings_export_buttons"));

    auto choose = button(ctx, mk(buttons.ent(), 1),
        ComponentConfig{}
            .with_label("Choose\xe2\x80\xa6")
            .with_size(ComponentSize{pixels(84), pixels(24)})
            .with_margin(Margin{.right = pixels(8)})
            .with_custom_background(theme::over_opacity(theme::text_primary(), card_color(), 0.10))
            .with_custom_hover_bg(theme::button_hover_on(card_color()))
            .with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Center)
            .with_justify_content(JustifyContent::Center)
            .with_align_items(AlignItems::Center)
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_corner_radius(6.0f)
            .with_debug_name("settings_export_choose"));
    if (choose) {
        std::string picked;
        if (ask_for_directory(&picked)) {
            Settings::get().set_export_dir(picked);
            s_exported = -1;  // a new destination has exported nothing yet
        }
    }

    auto exp = button(ctx, mk(buttons.ent(), 2),
        ComponentConfig{}
            .with_label("Export all")
            .with_size(ComponentSize{pixels(76), pixels(24)})
            .with_custom_background(theme::over_opacity(theme::text_primary(), card_color(), 0.10))
            .with_custom_hover_bg(theme::button_hover_on(card_color()))
            .with_custom_text_color(theme::text_primary())
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Center)
            .with_justify_content(JustifyContent::Center)
            .with_align_items(AlignItems::Center)
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_click_activation(ClickActivationMode::Press)
            .with_corner_radius(6.0f)
            .with_debug_name("settings_export_btn"));
    if (exp || rowActivate_)
        s_exported = api::disk_cache::export_all_markdown(dest);
}

void SettingsSystem::render_import_prefs_row(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app) {
    std::string& note = transfer_note();
    std::string& pending = pending_import_path();
    const std::string line = note.empty()
        ? "You'll preview changes before overwriting."
        : note;
    Entity& buttons = transfer_row(ctx, parent, 64, "Import settings from another Mac",
                                   "settings_import_prefs", line, "settings_import_prefs_line",
                                   "settings_import_prefs_row");
    if (!pending.empty()) {
        int at = 0;
        for (const std::string& change : pending_import_changes()) {
            if (at == 14) {
                readout_line(ctx, parent, 690 + at,
                             "and " +
                                 std::to_string(pending_import_changes().size() - 14) +
                                 " more, all of them in the file",
                             "settings_import_changes_more", false);
                break;
            }
            readout_line(ctx, parent, 690 + at, change,
                         "settings_import_change_" + std::to_string(at), false);
            ++at;
        }
        bool cancel = false, apply = false;
        transfer_button(ctx, buttons, 1, "Cancel", 84, "settings_import_prefs_cancel",
                        Margin{.right = pixels(8)}, cancel);
        transfer_button(ctx, buttons, 2, "Apply", 84, "settings_import_prefs_apply", Margin{}, apply);
        if (cancel) {
            pending.clear();
            pending_import_changes().clear();
            note.clear();
        }
        if (apply) {
            note = import_settings_file(app, pending);
            pending.clear();
            pending_import_changes().clear();
        }
        return;
    }
    bool choose = false;
    transfer_button(ctx, buttons, 1, "Import\xe2\x80\xa6", 92, "settings_import_prefs_btn", Margin{},
                    choose);
    if (Settings::get().has_import_undo()) {
        bool undo = false;
        transfer_button(ctx, buttons, 2, "Undo import", 104,
                        "settings_import_undo", Margin{.left = pixels(8)}, undo);
        if (undo) {
            const std::string why = Settings::get().undo_import();
            if (!why.empty()) {
                note = "Not undone: " + why;
            } else {
                reapply_imported(app);
                note = "Import undone.";
            }
        }
    }
    if (choose || rowActivate_) {
        std::string picked;
        if (ask_for_file(&picked)) {
            const Settings::ImportPreview p = Settings::get().import_preview(picked);
            if (!p.error.empty()) {
                note = "Not imported: " + p.error;
            } else {
                pending = picked;
                pending_import_changes() = p.changes;
                note = p.changes.empty()
                           ? "No changes to import."
                           : std::to_string(p.replacing) + " to replace, " +
                                 std::to_string(p.changes.size() -
                                                static_cast<size_t>(p.replacing)) +
                                 " to add, from " + tilde(picked) +
                                 ". Applying keeps a copy you can undo to.";
            }
        }
    }
}

void SettingsSystem::render_memory_files_row(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app) {
    MemoryPage& m = app.memory;
    const bool available = app.client && app.client->supports_memory();
    if (available && !m.listed && !m.busy() && m.error.empty() && !m.requestList) {
        m.requestList = true;
        m.requestListPath.clear();
    }
    const float w = content_w();
    const auto line = [&](int id, const std::string& words, theme::Color ink,
                          const std::string& dbg, float h = 20.0f) {
        div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_label(words)
                .with_size(ComponentSize{pixels(w), pixels(h)})
                .with_transparent_bg()
                .with_custom_text_color(ink)
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name(dbg));
    };
    const auto small_button = [&](Entity& at, int id, const std::string& label,
                                  float bw, const std::string& dbg, bool enabled = true) {
        return button(ctx, mk(at, id),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(bw), pixels(26)})
                .with_margin(Margin{.right = pixels(8)})
                .with_transparent_bg()
                .with_border(enabled ? theme::border_raised()
                                     : theme::border(), pixels(1.0f))
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                .with_custom_text_color(enabled ? theme::text_primary()
                                                : theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_corner_radius(6.0f)
                .with_disabled(!enabled)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_debug_name(dbg));
    };
    row_name(ctx, parent, 700, "Memory files", "settings_memory_files_label");
    if (!available) {
        line(701, "No agent memory on this server.", theme::text_faint(),
             "settings_memory_unavailable");
        return;
    }
    const auto bar_row = [&](int id, const std::string& dbg) {
        return div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(30)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(dbg));
    };

    if (m.doc) {
        // ONE FILE: its name, the editor, Save / Discard, back to the list.
        auto bar = bar_row(702, "settings_memory_file_bar");
        if (small_button(bar.ent(), 1, "\xe2\x80\xb9 Files", 70, "settings_memory_back")) {
            if (m.dirty()) {
                m.error = "Save or discard changes first.";
            } else {
                m.doc.reset();
                m.draft.clear();
                m.notice.clear();
                m.error.clear();
            }
        }
        div(ctx, mk(bar.ent(), 2),
            ComponentConfig{}
                .with_label((m.path.empty() ? std::string() : m.path + "/") + m.doc->key +
                            (m.dirty() ? "  \xc2\xb7  edited" : ""))
                .with_size(ComponentSize{pixels(w - 80.0f), pixels(24)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name("settings_memory_file_name"));
        auto box = div(ctx, mk(parent, 703),
            hanabi::surface::field(w, 11)
                .with_size(ComponentSize{pixels(w), pixels(240)})
                .with_border(theme::border_raised(), pixels(1.0f))
                // The text area paints its own ground (afterhours_gaps.md
                // #262): the box matches it and leaves room for its hairline.
                .with_custom_background(theme::panel_bg())
                .with_padding(Padding{.top = pixels(6), .right = pixels(8),
                                      .bottom = pixels(6), .left = pixels(8)})
                .with_debug_name("settings_memory_editor_wrap"));
        // The pending edit verbs, applied before the widget builds --
        // the call every edged field and the composer already made.
        // Without it Cmd+V here queued a paste the next frame dropped.
        auto memoryEp = mk(box.ent(), 1);
        if (memoryEp.first.get().has<afterhours::text_input::HasTextAreaState>())
            edit_actions::apply_pending(
                static_cast<int>(memoryEp.first.get().id),
                memoryEp.first.get().get<afterhours::text_input::HasTextAreaState>(),
                m.draft, edit_actions::app_clipboard());
        // The reader's code face, because this edits a file rather than
        // a sentence. Its size goes through the code ratio like every
        // other code request, and the pitch is that face's own line
        // rather than a pinned 15 that only suited the bundled one.
        const float code_points = theme::type_scale::code_size(
            theme::type_scale::kCode, hanabi::fonts::code_resolved_points());
        const float code_line = std::max(
            13.0f, std::round(theme::type::mono_chrome_points(code_points)));
        auto memoryField = afterhours::ui::imm::text_area(
            ctx, memoryEp, m.draft,
            ComponentConfig{}
                .with_line_height(pixels(code_line))
                .with_max_lines(400)
                .with_submit_on_enter(false)
                .with_size(ComponentSize{percent(1.0f), percent(1.0f)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_primary())
                .with_font("mono", theme::type::mono_chrome_points(code_points))
                .with_alignment(TextAlignment::Left)
                .with_disabled(m.doc->linked || m.doc->version.empty())
                .with_debug_name("settings_memory_editor"));
        hanabi::ui::field_caret::align_text_area(memoryField.ent(), ctx.theme);
        // The wrap above owns this field's ground and hairline. The
        // library now adds its own fill and control/focus border inside
        // it, which drew two boxes here just as it did in the composer.
        hanabi::ui::field_chrome::clear_forced_fill(focusable_field(memoryField.ent()));
        hanabi::ui::field_chrome::clear_focus_border(focusable_field(memoryField.ent()));
        auto actions = bar_row(704, "settings_memory_actions");
        if (small_button(actions.ent(), 1, m.busy() ? "Saving\xe2\x80\xa6" : "Save", 90,
                         "settings_memory_save", m.can_save()))
            m.requestSave = true;
        div(ctx, mk(actions.ent(), 9), ComponentConfig{}
                .with_label("Version: " + (m.doc->version.empty() ? std::string("unknown (read-only)") : m.doc->version))
                .with_size(ComponentSize{pixels(std::max(80.0f, w - 220.0f)), pixels(24)})
                .with_transparent_bg().with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::XS).with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis).with_roundness(0.0f)
                .with_debug_name("settings_memory_version"));
        if (small_button(actions.ent(), 2, "Discard", 90, "settings_memory_discard",
                         m.dirty() && !m.busy())) {
            m.draft = m.doc->content;
            m.error.clear();
        }
    } else {
        // THE FOLDER: up, its folders, its files, and a new file.
        auto bar = bar_row(705, "settings_memory_folder_bar");
        if (!m.path.empty() &&
            small_button(bar.ent(), 1, "\xe2\x80\xb9 Up", 60, "settings_memory_up")) {
            m.requestList = true;
            m.requestListPath = api::memory::parent_of(m.path);
        }
        div(ctx, mk(bar.ent(), 2),
            ComponentConfig{}
                .with_label(m.path.empty() ? std::string("My account") : "Memory / " + m.path)
                .with_size(ComponentSize{pixels(std::max(60.0f, w - 170.0f)), pixels(24)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_debug_name("settings_memory_path"));
        if (small_button(bar.ent(), 3, "Refresh", 82, "settings_memory_refresh", !m.busy())) {
            m.requestList = true; m.requestListPath = m.path; m.error.clear();
        }
        int k = 0;
        const auto entry = [&](const std::string& label, const std::string& tail,
                               const std::string& dbg) {
            auto r = button(ctx, mk(parent, 720 + k++),
                hanabi::surface::option_row(w, 28.0f, false, 6)
                    .with_label(label + (tail.empty() ? "" : "   " + tail))
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Left)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_debug_name(dbg));
            return static_cast<bool>(r);
        };
        for (const std::string& dir : m.folders)
            if (entry(api::memory::folder_name(dir) + "/", "", "settings_memory_folder_" +
                                                                   api::memory::folder_name(dir))) {
                m.requestList = true;
                m.requestListPath = dir;
            }
        for (const auto& f : m.files) {
            std::string tail;
            if (f.linked) tail = "linked";
            else if (f.bytes >= 0) tail = std::to_string(f.bytes) + " bytes";
            if (entry(f.key, tail, "settings_memory_file_" + f.key)) m.requestOpenKey = f.key;
        }
        if (m.listed && m.files.empty() && m.folders.empty())
            line(706, "Empty folder.", theme::text_faint(),
                 "settings_memory_empty");
        line(711, "File name", theme::text_secondary(), "settings_memory_new_caption", 18.0f);
        auto create = bar_row(707, "settings_memory_create");
        auto fieldChrome = hanabi::surface::field(w - 120.0f, 11, 28.0f);
        fieldChrome.with_border(theme::border_raised(), pixels(1.0f));
        auto name = hanabi::ui::edged_text_input(
            ctx, mk(create.ent(), 1), app.memoryNewKeyDraft, fieldChrome,
            "settings_memory_new_name",
            theme::type::MD);
        hanabi::a11y::set_name(name.ent(), "New memory file name");
        if (small_button(create.ent(), 2, "New file", 100, "settings_memory_create_button",
                         !app.memoryNewKeyDraft.empty() && !m.busy())) {
            m.requestCreateKey = app.memoryNewKeyDraft;
            app.memoryNewKeyDraft.clear();
        }
    }
    const bool err = !m.error.empty();
    line(708,
         err ? m.error
             : (!m.notice.empty() ? m.notice
                                  : (m.busy() ? std::string("Working\xe2\x80\xa6")
                                              : std::string())),
         err ? theme::destructive() : theme::text_faint(), "settings_memory_note");
    if (err && !m.listed && !m.busy() &&
        small_button(parent, 709, "Try again", 100, "settings_memory_retry")) {
        m.error.clear();
        m.requestList = true;
        m.requestListPath = m.path;
    }
}

void SettingsSystem::render_templates_row(UIContext<InputAction>& ctx, Entity& parent,
                          AppComponent& app) {
    row_name(ctx, parent, 610, "Templates", "settings_templates_label");
    if (Settings::get().get_templates().empty())
        help_line(ctx, parent, 609, "No templates yet. Save one below.",
                  "settings_templates_empty");
    const auto& templates = Settings::get().get_templates();
    std::string removeName;
    for (std::size_t i = 0; i < templates.size(); ++i) {
        const auto& t = templates[i];
        auto row = div(ctx, mk(parent, 620 + static_cast<int>(i)),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()),
                                         pixels(hanabi::control::kComfortableHitTarget)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_template_row_" + t.name));
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_label("/" + t.name + "  \xc2\xb7  " +
                            hanabi::templates::first_line(t.text))
                .with_size(ComponentSize{pixels(std::max(50.0f, content_w() - 170.0f)), pixels(22)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("settings_template_" + t.name));
        {
            auto edit = button(ctx, mk(row.ent(), 3), ComponentConfig{}
                    .with_label("Edit").with_size(ComponentSize{pixels(64), pixels(24)})
                    .with_margin(Margin{.right = pixels(6)})
                    .with_custom_background(theme::over_opacity(theme::text_primary(), card_color(), 0.08))
                    .with_custom_hover_bg(theme::button_hover_on(card_color()))
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::DESIGN_BUTTON)
                    .with_font_weight(afterhours::colors::FontWeight::Medium)
                    .with_corner_radius(6.0f)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_debug_name("settings_template_edit_" + t.name));
            if (edit) {
                app.templateNameDraft = t.name;
                app.templateTextDraft = t.text;
                app.templateNotice.clear();
                editingTemplate_ = t.name;
            }
        }
        auto remove = button(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label("Delete")
                .with_size(ComponentSize{pixels(76), pixels(24)})
                .with_transparent_bg()
                .with_border(theme::border_raised(), pixels(1.0f))
                .with_custom_hover_bg(theme::hover_over(theme::panel_bg_2()))
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_corner_radius(6.0f)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_debug_name("settings_template_remove_" + t.name));
        if (remove) removeName = t.name;
    }
    if (!removeName.empty()) Settings::get().remove_template(removeName);

    const float fieldW = content_w();
    // The fields sit on the card (panel_bg_2), where the standard field
    // chrome's window hairline has no edge: the raised one, and a
    // caption above each, since an empty field says nothing itself.
    const auto caption = [&](int id, const char* words, const char* dbg) {
        div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_label(words)
                .with_size(ComponentSize{pixels(fieldW), pixels(18)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name(dbg));
    };
    auto fieldChrome = [&] {
        auto c = hanabi::surface::field(fieldW, 11, 28.0f);
        c.with_border(theme::border_raised(), pixels(1.0f));
        return c;
    };
    caption(694, "Name", "settings_template_name_caption");
    auto name = hanabi::ui::edged_text_input(
        ctx, mk(parent, 690), app.templateNameDraft, fieldChrome(),
        "settings_template_name",
        theme::type::MD);
    hanabi::a11y::set_name(name.ent(), "Template name");
    caption(695, "Text", "settings_template_text_caption");
    auto text = hanabi::ui::edged_text_input(
        ctx, mk(parent, 691), app.templateTextDraft, fieldChrome(),
        "settings_template_text",
        theme::type::MD);
    hanabi::a11y::set_name(text.ent(), "Template text");
    auto save = button(ctx, mk(parent, 692),
        ComponentConfig{}
            .with_label("Save template")
            .with_size(ComponentSize{pixels(140), pixels(24)})
            .with_custom_background(theme::accent())
            .with_custom_text_color(theme::Color{255, 255, 255, 255})
            .with_font_size(theme::type::SM)
            .with_corner_radius(6.0f)
            .with_cursor(afterhours::ui::CursorType::Pointer)
            .with_debug_name("settings_template_save"));
    if (save) {
        std::vector<std::string_view> builtins;
        for (const auto& c : hanabi::slash::all()) builtins.push_back(c.name);
        if (!editingTemplate_.empty())
            Settings::get().remove_template(editingTemplate_);
        app.templateNotice = Settings::get().add_template(
            app.templateNameDraft, app.templateTextDraft, builtins);
        if (app.templateNotice.empty()) editingTemplate_.clear();
        else if (!editingTemplate_.empty()) {
            // The edit was refused; put the original back rather
            // than losing it to a typo.
            (void)Settings::get().add_template(editingTemplate_,
                                               app.templateTextDraft, builtins);
        }
        if (app.templateNotice.empty()) {
            app.templateNameDraft.clear();
            app.templateTextDraft.clear();
        }
    }
    div(ctx, mk(parent, 693),
        ComponentConfig{}
            .with_label(app.templateNotice.empty()
                            ? std::string("Type /name to insert.")
                            : app.templateNotice)
            .with_size(ComponentSize{pixels(content_w()), pixels(18)})
            .with_transparent_bg()
            .with_custom_text_color(app.templateNotice.empty()
                                        ? theme::text_faint()
                                        : theme::destructive())
            .with_font_size(theme::type::SM)
            .with_alignment(TextAlignment::Left)
            .with_text_overflow(TextOverflow::Ellipsis)
            .with_roundness(0.0f)
            .with_debug_name("settings_template_note"));
}

void SettingsSystem::render_quiet_preset_row(UIContext<InputAction>& ctx, Entity& parent,
                             AppComponent& app) {
    (void)app;
    const bool quiet = Settings::get().notifications_are_quiet();
    auto row = div(ctx, mk(parent, 120),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(content_w()), pixels(30)})
            .with_flex_direction(FlexDirection::Row)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_align_items(AlignItems::Center)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("settings_quiet_preset_row"));
    int at = 1;
    const auto press = [&](const char* label, const char* dbg, bool enabled) {
        const float w =
            std::ceil(theme::text_px(label, theme::type::SM)) + 24.0f;
        auto btn = button(ctx, mk(row.ent(), at++),
            ComponentConfig{}
                .with_label(label)
                .with_size(ComponentSize{pixels(w), pixels(24)})
                .with_margin(Margin{.right = pixels(8)})
                .with_custom_background(theme::over_opacity(theme::text_primary(), card_color(), 0.10))
                .with_custom_hover_bg(theme::button_hover_on(card_color()))
                .with_border(theme::border(), pixels(1.0f))
                .with_custom_text_color(enabled ? theme::text_primary()
                                                : theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_disabled(!enabled)
                .with_corner_radius(6.0f)
                .with_debug_name(dbg));
        anchor_control(btn.ent());
        return enabled && static_cast<bool>(btn);
    };
    if (press("Quiet", "settings_quiet_apply", !quiet))
        Settings::get().apply_quiet_notifications();
    if (Settings::get().can_undo_quiet() &&
        press("Undo Quiet", "settings_quiet_undo", true))
        Settings::get().undo_quiet_notifications();
    if (press("Default notifications", "settings_quiet_defaults", true))
        Settings::get().apply_default_notifications();
    help_line(ctx, parent, 121,
              "Turns off session banners, the chime and spoken alerts. The Dock badge still counts.",
              "settings_quiet_help");
}

void SettingsSystem::render_palette_row(UIContext<InputAction>& ctx, Entity& parent,
                        AppComponent& app) {
    const std::string current = current_palette(app);
    row_name(ctx, parent, 190, "Theme",
                  "settings_palette");
    // System, then every filed preset in its own canvas and ink. A
    // names-only list would make thirty-three themes thirty-three
    // guesses, so each chip wears the ground it would paint.
    struct Entry { std::string key, label; theme::Color ground, ink; };
    std::vector<Entry> entries{{"system", "System", theme::panel_bg_2(),
                                theme::text_primary()}};
    for (const auto& p : hanabi::theme_presets::kPresets) {
        const auto paint = [](std::uint32_t v) {
            return theme::Color{static_cast<unsigned char>(v >> 16),
                                static_cast<unsigned char>(v >> 8),
                                static_cast<unsigned char>(v), 255};
        };
        entries.push_back({p.key, p.label, paint(p.roles[0]), paint(p.roles[3])});
    }
    constexpr float kGap = 6.0f;
    const int kPerRow = std::clamp(static_cast<int>(content_w() / 118.0f), 2, 4);
    const float segW = (content_w() - kGap * static_cast<float>(kPerRow - 1)) / static_cast<float>(kPerRow);
    const int n = static_cast<int>(entries.size());
    int cur = 0;
    for (int i = 0; i < n; ++i)
        if (app.themeChoice == entries[static_cast<size_t>(i)].key) cur = i;
    for (int rowIdx = 0; rowIdx * kPerRow < n; ++rowIdx) {
        auto row = div(ctx, mk(parent, 191 + rowIdx),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(kThemeRowH)})
                .with_margin(Margin{.top = pixels(rowIdx == 0 ? 0.0f : kGap)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name(rowIdx == 0 ? std::string("settings_palette_row") : "settings_palette_row_" + std::to_string(rowIdx)));
        anchor_control(row.ent());
        for (int j = 0; j < kPerRow; ++j) {
            const int i = rowIdx * kPerRow + j;
            if (i >= n) break;
            const Entry& e = entries[static_cast<size_t>(i)];
            const bool sel = i == cur;
            auto btn = button(ctx, mk(row.ent(), j + 1),
                ComponentConfig{}
                    .with_label(e.label)
                    .with_size(ComponentSize{pixels(segW), pixels(kSegBtnH)})
                    .with_margin(Margin{.right = pixels(j == kPerRow - 1 ? 0.0f : kGap)})
                    .with_custom_background(e.ground)
                    .with_custom_hover_bg(theme::hover_over(e.ground))
                    .with_custom_text_color(e.ink)
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Center)
                    .with_text_overflow(TextOverflow::Ellipsis)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_border(sel ? theme::button_primary() : theme::border(),
                                 pixels(sel ? 2.0f : 1.0f))
                    .with_corner_radius(6.0f)
                    .with_debug_name("settings_palette_" + e.key));
            if (btn) apply_theme(app, e.key);
        }
    }
    if (const int stepped = activated_index(cur, n); stepped >= 0)
        apply_theme(app, entries[static_cast<size_t>(stepped)].key);
}

void SettingsSystem::render_background_row(UIContext<InputAction>& ctx, Entity& parent, AppComponent& app) {
    (void)app;
    namespace bg = hanabi::background;
    const bg::Preset current = bg::preset_from_key(Settings::get().get_background());
    row_name(ctx, parent, 300, "Background", "settings_background");
    constexpr float kGap = 6.0f;
    const int kPerRow = std::clamp(static_cast<int>(content_w() / 118.0f), 2, 4);
    const float segW = (content_w() - kGap * static_cast<float>(kPerRow - 1)) / static_cast<float>(kPerRow);
    const int n = static_cast<int>(bg::kPresetCount);
    int cur = 0;
    for (int i = 0; i < n; ++i)
        if (bg::kPresets[static_cast<size_t>(i)].preset == current) cur = i;
    for (int rowIdx = 0; rowIdx * kPerRow < n; ++rowIdx) {
        auto row = div(ctx, mk(parent, 301 + rowIdx),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(kThemeRowH)})
                .with_margin(Margin{.top = pixels(rowIdx == 0 ? 0.0f : kGap)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_background_row_" + std::to_string(rowIdx)));
        anchor_control(row.ent());
        for (int j = 0; j < kPerRow; ++j) {
            const int i = rowIdx * kPerRow + j;
            if (i >= n) break;
            const auto& entry = bg::kPresets[static_cast<size_t>(i)];
            const bool sel = i == cur;
            auto btn = button(ctx, mk(row.ent(), j + 1),
                ComponentConfig{}
                    .with_label(entry.label)
                    .with_size(ComponentSize{pixels(segW), pixels(kSegBtnH)})
                    .with_margin(Margin{.right = pixels(j == kPerRow - 1 ? 0.0f : kGap)})
                    .with_custom_background(theme::over_opacity(theme::text_primary(), card_color(), sel ? 0.14 : 0.06))
                    .with_custom_hover_bg(theme::button_hover_on(card_color()))
                    .with_border(sel ? theme::accent() : theme::Color{0,0,0,0}, pixels(sel ? 2.0f : 0.0f))
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(6.0f)
                    .with_debug_name(std::string("settings_background_") + entry.key));
            if (btn) Settings::get().set_background(entry.key);
        }
        if (const int stepped = activated_index(cur, n); stepped >= 0)
            Settings::get().set_background(bg::kPresets[static_cast<size_t>(stepped)].key);
    }
    // The store's own controls (iss-xxxx): the solid preset's colour, the
    // photo preset's file. Shown only for the preset they belong to.
    if (current == bg::Preset::Solid) {
        const std::string curColour = Settings::get().get_background_color();
        auto row = div(ctx, mk(parent, 310),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(kThemeRowH)})
                .with_margin(Margin{.top = pixels(kGap)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_background_colour_row"));
        anchor_control(row.ent());
        const float swW = (content_w() - kGap * 5.0f) / 6.0f;
        for (std::size_t i = 0; i < bg::kColourCount; ++i) {
            const bg::ColourEntry& e = bg::kColours[i];
            const bg::Rgba c = bg::rgba_from_hex(e.hex, {0, 0, 0, 1});
            const auto byte = [](float v) {
                return static_cast<unsigned char>(
                    std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
            };
            const theme::Color fill{byte(c.r), byte(c.g), byte(c.b), 255};
            const bool light = (0.299f * c.r + 0.587f * c.g + 0.114f * c.b) > 0.6f;
            const bool sel = curColour == e.key;
            auto btn = button(ctx, mk(row.ent(), static_cast<int>(i) + 1),
                ComponentConfig{}
                    .with_label(e.label)
                    .with_size(ComponentSize{pixels(swW), pixels(kSegBtnH)})
                    .with_margin(Margin{.right = pixels(i + 1 == bg::kColourCount ? 0.0f : kGap)})
                    .with_custom_background(fill)
                    .with_custom_hover_bg(fill)
                    .with_custom_text_color(light ? theme::Color{30, 30, 34, 255}
                                                  : theme::Color{245, 245, 248, 255})
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_border(sel ? theme::button_primary() : theme::border(), pixels(sel ? 2.0f : 1.0f))
                    .with_corner_radius(6.0f)
                    .with_debug_name(std::string("settings_background_colour_") + e.key));
            if (btn) Settings::get().set_background_color(e.key);
        }
    }
    if (current == bg::Preset::Photo) {
        const std::string photo = Settings::get().get_background_photo();
        auto row = div(ctx, mk(parent, 311),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(kThemeRowH)})
                .with_margin(Margin{.top = pixels(kGap)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_background_photo_row"));
        anchor_control(row.ent());
        div(ctx, mk(row.ent(), 1),
            ComponentConfig{}
                .with_label(photo.empty() ? std::string("No photo chosen")
                                          : photo.substr(photo.find_last_of('/') + 1))
                .with_size(ComponentSize{pixels(content_w() - 212.0f), pixels(kSegBtnH)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis)
                .with_roundness(0.0f)
                .with_debug_name("settings_background_photo_name"));
        auto choose = button(ctx, mk(row.ent(), 2),
            ComponentConfig{}
                .with_label("Choose\xe2\x80\xa6")
                .with_size(ComponentSize{pixels(100), pixels(kSegBtnH)})
                .with_margin(Margin{.right = pixels(kGap)})
                .with_custom_background(theme::panel_bg_2())
                .with_custom_hover_bg(theme::button_hover_on(theme::panel_bg_2()))
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Center)
                .with_justify_content(JustifyContent::Center)
                .with_align_items(AlignItems::Center)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_click_activation(ClickActivationMode::Press)
                .with_corner_radius(6.0f)
                .with_debug_name("settings_background_photo_choose"));
        if (choose) {
            std::string picked;
            if (ask_for_photo(&picked)) Settings::get().set_background_photo(picked);
        }
        if (!photo.empty()) {
            auto clear = button(ctx, mk(row.ent(), 3),
                ComponentConfig{}
                    .with_label("Clear")
                    .with_size(ComponentSize{pixels(100), pixels(kSegBtnH)})
                    .with_custom_background(theme::panel_bg_2())
                    .with_custom_hover_bg(theme::button_hover_on(theme::panel_bg_2()))
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::SM)
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(6.0f)
                    .with_debug_name("settings_background_photo_clear"));
            if (clear) Settings::get().set_background_photo("");
        }
    }
}

void SettingsSystem::render_thread_row_layout_row(UIContext<InputAction>& ctx,
                                                  Entity& parent,
                                                  AppComponent& app) {
    (void)app;
    namespace rows = hanabi::thread_rows;
    row_name(ctx, parent, row_element_id(), "Sidebar thread row layout",
             "settings_thread_row_layout");
    // Enter on this row shouldn't quietly reset an arrangement somebody
    // made by hand, so the keyboard activation ends here.
    rowActivate_ = false;
    if (action_button(ctx, parent, row_element_id(1), "Reset",
                      "settings_thread_row_layout_reset")) {
        Settings::get().set_thread_row_layout(rows::default_layout());
        rowLayoutDrag_.reset();
    }
    pendingRowLine_ = nullptr;

    const rows::Layout layout = Settings::get().get_thread_row_layout();
    const auto inside = [&](const RectangleType& r) {
        return r.width > 0.0f && ctx.mouse.pos.x >= r.x &&
               ctx.mouse.pos.x < r.x + r.width && ctx.mouse.pos.y >= r.y &&
               ctx.mouse.pos.y < r.y + r.height;
    };
    // A drop resolves against the lanes as they stood last frame, which
    // is where the reader aimed. Releasing anywhere else leaves the
    // layout alone, the way cancelling a drag should.
    if (rowLayoutDrag_ && !ctx.mouse.left_down) {
        if (ctx.mouse.just_released)
            for (int lane = 0; lane < 3; ++lane) {
                if (!inside(rowLayoutLaneRects_[static_cast<std::size_t>(lane)]))
                    continue;
                const auto to = static_cast<rows::Lane>(lane);
                std::size_t index = 0;
                for (const rows::Item chip : layout.lane(to)) {
                    if (chip == *rowLayoutDrag_) continue;
                    const RectangleType& r =
                        rowLayoutChipRects_[static_cast<std::size_t>(chip)];
                    if (r.width <= 0.0f) continue;
                    if (ctx.mouse.pos.y >= r.y + r.height ||
                        (ctx.mouse.pos.y >= r.y &&
                         ctx.mouse.pos.x > r.x + r.width * 0.5f))
                        ++index;
                }
                Settings::get().set_thread_row_layout(
                    rows::move(layout, *rowLayoutDrag_, to, index));
                // Dragging a fact onto the row means showing it, even if
                // its older switch was off. Leaving the switch off would
                // make the editor look broken in exactly the case somebody
                // came here to fix.
                if (to != rows::Lane::Hidden) {
                    if (*rowLayoutDrag_ == rows::Item::Age)
                        Settings::get().set_mark_last_updated(true);
                    if (*rowLayoutDrag_ == rows::Item::Subagents &&
                        !Settings::get().get_mark_subagent_total() &&
                        !Settings::get().get_mark_working_subagents()) {
                        Settings::get().set_mark_subagent_total(true);
                        Settings::get().set_mark_working_subagents(true);
                    }
                }
                break;
            }
        rowLayoutDrag_.reset();
    }

    auto editor = div(ctx, mk(parent, row_element_id(2)),
        ComponentConfig{}
            .with_size(ComponentSize{pixels(content_w()), children()})
            .with_flex_direction(FlexDirection::Column)
            .with_flex_wrap(FlexWrap::NoWrap)
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_debug_name("settings_thread_row_editor"));
    anchor_control(editor.ent());

    const struct {
        rows::Lane lane;
        const char* name;
        const char* hint;
    } lanes[] = {
        {rows::Lane::First, "First line", "beside the title"},
        {rows::Lane::Second, "Second line", "under the title"},
        {rows::Lane::Hidden, "Hidden", "still in the hover card"},
    };
    int key = 1;
    for (const auto& one : lanes) {
        const auto& chips = layout.lane(one.lane);
        std::vector<float> widths;
        for (const rows::Item chip : chips)
            widths.push_back(
                std::ceil(theme::text_px(rows::label(chip),
                                         theme::type::DESIGN_BUTTON,
                                         afterhours::colors::FontWeight::Medium)) +
                22.0f);
        // Chips wrap inside their lane rather than shrinking their words.
        const float laneInner = content_w() - 16.0f;
        std::vector<std::vector<std::size_t>> lines;
        float used = 0.0f;
        for (std::size_t i = 0; i < chips.size(); ++i) {
            const float need = widths[i] +
                               (lines.empty() || lines.back().empty() ? 0.0f : 6.0f);
            if (lines.empty() || used + need > laneInner) {
                lines.push_back({});
                used = 0.0f;
            }
            used += widths[i] + (lines.back().empty() ? 0.0f : 6.0f);
            lines.back().push_back(i);
        }
        if (lines.empty()) lines.push_back({});
        const bool targeted =
            rowLayoutDrag_.has_value() &&
            inside(rowLayoutLaneRects_[static_cast<std::size_t>(one.lane)]);
        auto heading = div(ctx, mk(editor.ent(), key++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(20)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg()
                .with_roundness(0.0f));
        div(ctx, mk(heading.ent(), 1),
            ComponentConfig{}
                .with_label(one.name)
                .with_size(ComponentSize{pixels(86), pixels(18)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_secondary())
                .with_font_size(theme::type::SM)
                .with_font_weight(afterhours::colors::FontWeight::SemiBold)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f)
                .with_debug_name("settings_thread_row_lane_name"));
        div(ctx, mk(heading.ent(), 2),
            ComponentConfig{}
                .with_label(one.hint)
                .with_size(ComponentSize{pixels(content_w() - 86.0f), pixels(18)})
                .with_transparent_bg()
                .with_custom_text_color(theme::text_faint())
                .with_font_size(theme::type::SM)
                .with_alignment(TextAlignment::Left)
                .with_roundness(0.0f));
        const float laneH =
            12.0f + static_cast<float>(lines.size()) * 30.0f;
        auto lane = div(ctx, mk(editor.ent(), key++),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(laneH)})
                .with_margin(Margin{.bottom = pixels(8)})
                .with_flex_direction(FlexDirection::Column)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_padding(Padding{.top = pixels(6), .right = pixels(8),
                                      .bottom = pixels(6), .left = pixels(8)})
                .with_custom_background(
                    targeted ? theme::over_opacity(theme::accent(), card_color(), 0.16)
                             : theme::over_opacity(theme::Color{0, 0, 0, 255},
                                                   card_color(),
                                                   theme::opacity::kSegmentTrackBlack))
                .with_corner_radius(8.0f)
                .with_debug_name("settings_thread_row_lane_" +
                                 std::to_string(static_cast<int>(one.lane))));
        if (lane.ent().has<afterhours::ui::UIComponent>())
            rowLayoutLaneRects_[static_cast<std::size_t>(one.lane)] =
                afterhours::ui::detail::apply_ancestor_transform(
                    lane.ent(), lane.ent().get<afterhours::ui::UIComponent>().rect());
        int lineKey = 1;
        for (const auto& line : lines) {
            auto strip = div(ctx, mk(lane.ent(), lineKey++),
                ComponentConfig{}
                    .with_size(ComponentSize{pixels(laneInner), pixels(30)})
                    .with_flex_direction(FlexDirection::Row)
                    .with_flex_wrap(FlexWrap::NoWrap)
                    .with_align_items(AlignItems::Center)
                    .with_transparent_bg()
                    .with_roundness(0.0f));
            if (line.empty())
                div(ctx, mk(strip.ent(), 99),
                    ComponentConfig{}
                        .with_label(one.lane == rows::Lane::Second
                                        ? "Rows stay one line"
                                        : "Nothing here")
                        .with_size(ComponentSize{pixels(laneInner), pixels(18)})
                        .with_transparent_bg()
                        .with_custom_text_color(theme::text_faint())
                        .with_font_size(theme::type::SM)
                        .with_alignment(TextAlignment::Left)
                        .with_roundness(0.0f)
                        .with_debug_name("settings_thread_row_lane_empty"));
            for (const std::size_t i : line) {
                const rows::Item chip = chips[i];
                const bool held = rowLayoutDrag_ == chip;
                auto btn = button(ctx, mk(strip.ent(), 10 + static_cast<int>(chip)),
                    ComponentConfig{}
                        .with_label(std::string(rows::label(chip)))
                        .with_size(ComponentSize{pixels(widths[i]), pixels(24)})
                        .with_margin(Margin{.left = pixels(i == line[0] ? 0.0f : 6.0f)})
                        .with_custom_background(
                            held ? theme::over_opacity(theme::accent(), card_color(), 0.35)
                                 : theme::segment_selected_on(card_color()))
                        .with_custom_hover_bg(theme::button_hover_on(card_color()))
                        .with_custom_text_color(one.lane == rows::Lane::Hidden && !held
                                                    ? theme::text_secondary()
                                                    : theme::text_primary())
                        .with_font_size(theme::type::DESIGN_BUTTON)
                        .with_font_weight(afterhours::colors::FontWeight::Medium)
                        .with_alignment(TextAlignment::Center)
                        .with_justify_content(JustifyContent::Center)
                        .with_align_items(AlignItems::Center)
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_click_activation(ClickActivationMode::Press)
                        .with_corner_radius(12.0f)
                        .with_debug_name("settings_thread_row_chip_" +
                                         std::string(rows::key(chip))));
                hanabi::a11y::set_name(
                    btn.ent(), std::string(rows::label(chip)) + ", " + one.name +
                                   ". Drag to move it.");
                if (btn.ent().has<afterhours::ui::UIComponent>())
                    rowLayoutChipRects_[static_cast<std::size_t>(chip)] =
                        afterhours::ui::detail::apply_ancestor_transform(
                            btn.ent(),
                            btn.ent().get<afterhours::ui::UIComponent>().rect());
                if (btn) {
                    rowLayoutDrag_ = chip;
                    const RectangleType& r =
                        rowLayoutChipRects_[static_cast<std::size_t>(chip)];
                    rowLayoutGrabX_ = ctx.mouse.pos.x - r.x;
                    rowLayoutGrabY_ = ctx.mouse.pos.y - r.y;
                }
            }
        }
    }
    // The chip in hand, following the pointer. Without it a drag is just
    // a lane changing colour, and nobody can tell what they're carrying.
    if (rowLayoutDrag_ && ctx.mouse.left_down) {
        const RectangleType& r =
            rowLayoutChipRects_[static_cast<std::size_t>(*rowLayoutDrag_)];
        const float w = r.width > 0.0f ? r.width : 90.0f;
        div(ctx, mk(ui_imm::getUIRootEntity(), 8898),
            ComponentConfig{}
                .with_label(std::string(rows::label(*rowLayoutDrag_)))
                .with_size(ComponentSize{pixels(w), pixels(24)})
                .with_absolute_position()
                .with_translate(ctx.mouse.pos.x - rowLayoutGrabX_,
                                ctx.mouse.pos.y - rowLayoutGrabY_)
                .with_ignore_pointer_events()
                .with_custom_background(theme::accent())
                .with_custom_text_color(theme::Color{255, 255, 255, 255})
                .with_font_size(theme::type::DESIGN_BUTTON)
                .with_font_weight(afterhours::colors::FontWeight::Medium)
                .with_alignment(TextAlignment::Center)
                .with_corner_radius(12.0f)
                .with_render_layer(30)
                .with_debug_name("settings_thread_row_drag_ghost"));
    }
    help_line(ctx, parent, row_element_id(3),
              "Drag facts between lines. The model and file changes appear "
              "once you've opened a thread here.",
              "settings_thread_row_layout_help");
}

void SettingsSystem::render_minimap_marks_row(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app) {
    (void)app;
    const std::string hidden = Settings::get().get_minimap_hidden_marks();
    const bool railOn = Settings::get().get_show_minimap();
    row_name(ctx, parent, 196, "Marks on the minimap", "settings_minimap_marks");
    pendingRowLine_ = nullptr;
    static const char* kLabels[6] = {"Starred", "Tools", "Replies", "Asks",
                                     "Events", "Quiet"};
    const int n = static_cast<int>(hanabi::minimap::kAllMarks.size());
    std::vector<float> widths;
    for (int i = 0; i < n; ++i)
        widths.push_back(std::ceil(theme::text_px(kLabels[i], theme::type::DESIGN_BUTTON,
                                                  afterhours::colors::FontWeight::Medium)) + 24.0f);
    std::vector<std::vector<int>> lines;
    float used = 0.0f;
    for (int i = 0; i < n; ++i) {
        const float need = widths[static_cast<size_t>(i)] + (lines.empty() || lines.back().empty() ? 0.0f : 6.0f);
        if (lines.empty() || used + need > content_w()) { lines.push_back({}); used = 0.0f; }
        used += widths[static_cast<size_t>(i)] + (lines.back().empty() ? 0.0f : 6.0f);
        lines.back().push_back(i);
    }
    int id = 197;
    for (const auto& line : lines) {
        ++id;
        auto row = div(ctx, mk(parent, id),
            ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(34)})
                .with_flex_direction(FlexDirection::Row)
                .with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_justify_content(JustifyContent::FlexEnd)
                .with_transparent_bg()
                .with_roundness(0.0f)
                .with_debug_name("settings_minimap_marks_row_" + std::to_string(id)));
        anchor_control(row.ent());
        for (int i : line) {
            const auto mark = hanabi::minimap::kAllMarks[static_cast<size_t>(i)];
            const bool on = !hanabi::minimap::mark_hidden(hidden, mark);
            auto btn = button(ctx, mk(row.ent(), i + 1),
                ComponentConfig{}
                    .with_label(kLabels[i])
                    .with_size(ComponentSize{pixels(widths[static_cast<size_t>(i)]), pixels(24)})
                    .with_margin(Margin{.left = pixels(i == line[0] ? 0.0f : 6.0f)})
                    .with_custom_background(on && railOn
                                                ? theme::segment_selected_on(card_color())
                                                : theme::over_opacity(theme::Color{0,0,0,255}, card_color(), theme::opacity::kSegmentTrackBlack))
                    .with_custom_hover_bg(theme::button_hover_on(card_color()))
                    .with_custom_text_color(railOn ? theme::text_primary() : theme::text_faint())
                    .with_font_size(theme::type::DESIGN_BUTTON)
                    .with_font_weight(afterhours::colors::FontWeight::Medium)
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center)
                    .with_align_items(AlignItems::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(12.0f)
                    .with_debug_name(std::string("settings_mark_") +
                                     std::string(hanabi::minimap::mark_key(mark))));
            hanabi::a11y::set_name(btn.ent(), std::string(kLabels[i]) + " marks " +
                                   (on ? "shown" : "hidden"));
            if (btn && railOn)
                Settings::get().set_minimap_hidden_marks(
                    hanabi::minimap::toggle_mark(hidden, mark));
        }
    }
    if (rowActivate_)
        Settings::get().set_minimap_hidden_marks(
            hanabi::minimap::toggle_mark(hidden, hanabi::minimap::kAllMarks[1]));
}

void SettingsSystem::render_restore_views_row(UIContext<InputAction>& ctx, Entity& parent,
                              AppComponent& app) {
    row_name(ctx, parent, 800, "Saved views", "settings_views_label");
    if (action_button(ctx, parent, 804, "Save current filter",
                      "settings_view_save_current"))
        open_view_editor(app);
    help_line(ctx, parent, 805, "Hidden views stay here.",
              "settings_views_help");
    struct Entry { std::string id, name; bool builtIn, hidden, present; };
    std::vector<Entry> entries;
    const auto& store = Settings::get().saved_views();
    for (const auto& v : store.all())
        entries.push_back({v.id, v.name, v.builtIn, v.hidden, true});
    for (const auto* v : store.hidden_panels())
        entries.push_back({v->id, v->name, true, true, false});
    int at = 0;
    for (const Entry& e : entries) {
        form_rule(ctx, parent, 21000 + at);
        auto row = div(ctx, mk(parent, 20000 + at), ComponentConfig{}
                .with_size(ComponentSize{pixels(content_w()), pixels(44)})
                .with_flex_direction(FlexDirection::Row).with_flex_wrap(FlexWrap::NoWrap)
                .with_align_items(AlignItems::Center)
                .with_transparent_bg().with_roundness(0.0f)
                .with_debug_name("settings_view_row_" + e.id));
        ++at;
        const float buttonsW = e.builtIn ? 190.0f : 250.0f;
        div(ctx, mk(row.ent(), 1), ComponentConfig{}
                .with_label(e.name + (e.hidden ? "  \xc2\xb7  hidden" : ""))
                .with_size(ComponentSize{pixels(std::max(50.0f, content_w() - buttonsW)), pixels(20)})
                .with_transparent_bg()
                .with_custom_text_color(e.hidden ? theme::text_faint() : theme::text_primary())
                .with_font_size(form_body_px()).with_alignment(TextAlignment::Left)
                .with_text_overflow(TextOverflow::Ellipsis).with_roundness(0.0f)
                .with_debug_name("settings_view_name_" + e.id));
        int bid = 2;
        const auto small = [&](const std::string& label, const std::string& dbg) {
            const float w = std::ceil(theme::text_px(label.c_str(), theme::type::DESIGN_BUTTON,
                                                      afterhours::colors::FontWeight::Medium)) + 20.0f;
            auto btn = button(ctx, mk(row.ent(), bid++), ComponentConfig{}
                    .with_label(label).with_size(ComponentSize{pixels(w), pixels(24)})
                    .with_margin(Margin{.left = pixels(6)})
                    .with_custom_background(theme::over_opacity(theme::text_primary(), card_color(), 0.08))
                    .with_custom_hover_bg(theme::button_hover_on(card_color()))
                    .with_custom_text_color(theme::text_primary())
                    .with_font_size(theme::type::DESIGN_BUTTON)
                    .with_font_weight(afterhours::colors::FontWeight::Medium)
                    .with_alignment(TextAlignment::Center)
                    .with_justify_content(JustifyContent::Center).with_align_items(AlignItems::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_click_activation(ClickActivationMode::Press)
                    .with_corner_radius(6.0f).with_debug_name(dbg));
            return static_cast<bool>(btn);
        };
        if (e.present && small("Up", "settings_view_up_" + e.id)) {
            auto& mut = Settings::get().saved_views_mut();
            if (e.builtIn) mut.move_panel(e.id, -1);
            else {
                for (size_t i = 1; i < mut.all().size(); ++i)
                    if (mut.all()[i].id == e.id) { mut.move(i, i - 1); break; }
            }
            Settings::get().save_views(); return;
        }
        if (e.present && small("Down", "settings_view_down_" + e.id)) {
            auto& mut = Settings::get().saved_views_mut();
            if (e.builtIn) mut.move_panel(e.id, 1);
            else {
                for (size_t i = 0; i + 1 < mut.all().size(); ++i)
                    if (mut.all()[i].id == e.id) { mut.move(i, i + 1); break; }
            }
            Settings::get().save_views(); return;
        }
        if (!e.builtIn && small("Edit", "settings_view_edit_" + e.id)) {
            open_view_editor(app, e.id); return;
        }
        if (small(e.hidden ? "Show" : "Hide",
                  std::string(e.hidden ? "settings_view_show_" : "settings_view_hide_") + e.id)) {
            auto& mut = Settings::get().saved_views_mut();
            if (e.builtIn) {
                if (e.hidden) mut.show_panel(e.id);
                else if (mut.hide_panel(e.id) && app.sidebarPanel == e.id) {
                    // Hiding the panel that's carving the list has to move
                    // the list, the way the panel's own menu always did.
                    // Straight to Home rather than through select_panel:
                    // the reader is in Settings, and that call would take
                    // the pane back to a conversation as a side effect. A
                    // saved view lit over the panel stays lit -- it's the
                    // ground under it that changed.
                    app.sidebarPanel = "home";
                    Settings::get().set_sidebar_panel("home");
                }
            }
            else mut.set_hidden(e.id, !e.hidden);
            Settings::get().save_views(); return;
        }
        if (!e.builtIn && small("Delete", "settings_view_delete_" + e.id)) {
            const bool wasLit = app.savedViewId == e.id;
            if (Settings::get().saved_views_mut().remove(e.id)) {
                Settings::get().save_views();
                if (wasLit) {
                    app.savedViewId.clear(); Settings::get().set_selected_view("");
                    app.sidebarPanel = "home"; Settings::get().set_sidebar_panel("home");
                }
            }
            return;
        }
    }
    const bool missing = store.has_deleted_built_ins();
    if (action_button(ctx, parent, 803, "Restore original views",
                      "settings_restore_views", missing)) {
        if (Settings::get().saved_views_mut().restore_defaults() > 0)
            Settings::get().save_views();
    }
}

}  // namespace ecs
