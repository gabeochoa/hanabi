const std = @import("std");

// hanabi's build graph. `zig build --help` lists every step; the makefile that
// used to own this is gone, and `make <target>` forwards here (see makefile).
//
// The shape, in one paragraph: three C++ programs (the app, the scripted-UI
// build of the app, and one executable per test) are compiled from explicit
// source lists with the flags the project has always used, against two
// generated headers -- branding.h/Info.plist from resources/macos/branding.json
// and build_stamp.h from `git rev-parse` -- and installed under output/ at the
// paths every script in scripts/ already reads. Everything that RUNS (tests,
// gates, captures) is a step that depends on the install and is marked as
// having side effects, so it runs on every invocation rather than being served
// from the cache; everything that COMPILES is cached by content, so a header
// edit rebuilds exactly the objects that include it and a no-op build does
// nothing.
//
// Compiler: Apple's clang++ (the makefile's), one Run node per object with a
// depfile, one per link -- see `cxx` below for why zig's own clang is not
// used. zig is the driver and the cache; the toolchain, libc++ and deployment
// target are the ones every baseline was captured against.

const Kind = enum { unit, perf, app };

const TestSpec = struct {
    name: []const u8,
    kind: Kind,
    // Its Objective-C++ sources compile under ARC (the make rule's API_LINK).
    arc: bool,
    srcs: []const []const u8,
    frameworks: []const []const u8,
};

// One executable per row; generated from the makefile's rules so nothing was
// dropped in the move (75 rules, 75 rows). `unit` compiles at -O0 -g, `perf`
// at -O2, `app` with the app's own flags (TLS included).
const tests = [_]TestSpec{
    .{ .name = "test_api", .kind = .unit, .arc = true, .srcs = &.{ "tests/unit/test_api.cpp", "src/api/backend_endpoints.cpp", "src/api/config.cpp", "src/api/mock_client.cpp", "src/api/http_client.cpp", "src/api/journal_client.cpp", "src/api/journal_auth.cpp", "src/ws_socket.mm" }, .frameworks = &.{ "CFNetwork", "Foundation" } },
    .{ .name = "test_auth", .kind = .unit, .arc = true, .srcs = &.{ "tests/unit/test_auth.cpp", "src/api/auth.cpp", "src/api/backend_endpoints.cpp", "src/api/config.cpp", "src/api/mock_client.cpp", "src/api/http_client.cpp", "src/api/journal_client.cpp", "src/api/journal_auth.cpp", "src/ws_socket.mm" }, .frameworks = &.{ "CFNetwork", "Foundation" } },
    .{ .name = "test_send", .kind = .unit, .arc = true, .srcs = &.{ "tests/unit/test_send.cpp", "src/api/backend_endpoints.cpp", "src/api/config.cpp", "src/api/mock_client.cpp", "src/api/http_client.cpp", "src/api/journal_client.cpp", "src/api/journal_auth.cpp", "src/ws_socket.mm" }, .frameworks = &.{ "CFNetwork", "Foundation" } },
    .{ .name = "test_stream", .kind = .unit, .arc = true, .srcs = &.{ "tests/unit/test_stream.cpp", "src/api/backend_endpoints.cpp", "src/api/config.cpp", "src/api/mock_client.cpp", "src/api/http_client.cpp", "src/api/journal_client.cpp", "src/api/journal_auth.cpp", "src/ws_socket.mm" }, .frameworks = &.{ "CFNetwork", "Foundation" } },
    .{ .name = "test_tools", .kind = .unit, .arc = true, .srcs = &.{ "tests/unit/test_tools.cpp", "src/api/backend_endpoints.cpp", "src/api/config.cpp", "src/api/mock_client.cpp", "src/api/http_client.cpp", "src/api/journal_client.cpp", "src/api/journal_auth.cpp", "src/ws_socket.mm" }, .frameworks = &.{ "CFNetwork", "Foundation" } },
    .{ .name = "test_textinput", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_textinput.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_notify_events", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_notify_events.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_elicitation", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_elicitation.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_widget_key", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_widget_key.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_diff", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_diff.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_trend", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_trend.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_heap_walk", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_heap_walk.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_ellipsize", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_ellipsize.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_compaction", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_compaction.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_wrap_count", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_wrap_count.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_md_spans", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_md_spans.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_text_cache", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_text_cache.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_atlas_guard", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_atlas_guard.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_outbox", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_outbox.cpp", "src/api/disk_cache.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_shortcuts", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_shortcuts.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_input_pipeline", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_input_pipeline.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_find_nav", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_find_nav.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_find_memo", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_find_memo.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_sticky_prompt", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_sticky_prompt.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_digest_layout", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_digest_layout.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_subagent_parent_index", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_subagent_parent_index.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_sidebar_buckets", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_sidebar_buckets.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_created_at_walk", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_created_at_walk.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_composer_templates", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_composer_templates.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_session_catalog", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_session_catalog.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_cold_catalog", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_cold_catalog.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_sidebar_query", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_sidebar_query.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_search_index", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_search_index.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_palette_ranking", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_palette_ranking.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_session_changes", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_session_changes.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_thread_mention", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_thread_mention.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_memory_wire", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_memory_wire.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_issues", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_issues.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_spaces_wire", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_spaces_wire.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_companion_wire", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_companion_wire.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_scroll_memory", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_scroll_memory.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_icon_ink", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_icon_ink.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_folders_wire", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_folders_wire.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_image_markup", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_image_markup.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_pins_wire", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_pins_wire.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_synced_preferences", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_synced_preferences.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_e2e_coord_args", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_e2e_coord_args.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_update_ready", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_update_ready.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_faces", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_faces.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_md_list_gap", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_md_list_gap.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_link_preview", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_link_preview.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_face_marks", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_face_marks.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_status_glyph", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_status_glyph.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_attachment_chip", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_attachment_chip.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_space_manage", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_space_manage.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_face_menubar", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_face_menubar.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_caret_clock", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_caret_clock.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_caret_geometry", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_caret_geometry.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_transcript_writer", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_transcript_writer.cpp", "src/api/disk_cache.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_screen_capture", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_screen_capture.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_create_title", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_create_title.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_list_failure", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_list_failure.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_selection_quote", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_selection_quote.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_element_table", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_element_table.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_element_kinds", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_element_kinds.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_element_tree", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_element_tree.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_md_table_align", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_md_table_align.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_code_wrap", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_code_wrap.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_reading_column", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_reading_column.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_transcript_preview", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_transcript_preview.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_md_image", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_md_image.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_shortcode", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_shortcode.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_memory_page", .kind = .unit, .arc = true, .srcs = &.{ "tests/unit/test_memory_page.cpp", "src/api/backend_endpoints.cpp", "src/api/config.cpp", "src/api/mock_client.cpp", "src/api/http_client.cpp", "src/api/journal_client.cpp", "src/api/journal_auth.cpp", "src/ws_socket.mm" }, .frameworks = &.{ "CFNetwork", "Foundation" } },
    .{ .name = "test_open_fetch", .kind = .unit, .arc = true, .srcs = &.{ "tests/unit/test_open_fetch.cpp", "src/api/backend_endpoints.cpp", "src/api/config.cpp", "src/api/mock_client.cpp", "src/api/http_client.cpp", "src/api/journal_client.cpp", "src/api/journal_auth.cpp", "src/ws_socket.mm" }, .frameworks = &.{ "CFNetwork", "Foundation" } },
    .{ .name = "test_folder_state", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_folder_state.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_home_buckets", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_home_buckets.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_contains_lower", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_contains_lower.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_snippet_text", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_snippet_text.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_tab_colors", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_tab_colors.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_theme_contrast", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_theme_contrast.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_theme_tokens", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_theme_tokens.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_design_tokens", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_design_tokens.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_font_weights", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_font_weights.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_code_font", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_code_font.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_script_fallback_fonts", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_script_fallback_fonts.cpp", "src/native_extras.mm" }, .frameworks = &.{ "AppKit", "AVFoundation", "ScreenCaptureKit", "Carbon", "CoreSpotlight", "CoreText", "MetalKit", "UniformTypeIdentifiers", "UserNotifications", "Intents", "ServiceManagement" } },
    .{ .name = "test_native_menu", .kind = .unit, .arc = true, .srcs = &.{ "tests/unit/test_native_menu.cpp", "src/native_menu.mm" }, .frameworks = &.{ "AppKit", "CoreGraphics" } },
    .{ .name = "test_native_menu_snapshot", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_native_menu_snapshot.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_halt_state", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_halt_state.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_a11y_bridge", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_a11y_bridge.mm", "src/a11y_bridge.mm" }, .frameworks = &.{ "AppKit" } },
    .{ .name = "test_anchored_surface", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_anchored_surface.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_slash_row", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_slash_row.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_slash_commands", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_slash_commands.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_thinking_elapsed", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_thinking_elapsed.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_keycaps", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_keycaps.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_run_outcome_label", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_run_outcome_label.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_edge_fade", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_edge_fade.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_tool_pace", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_tool_pace.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_share", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_share.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_inbox_triage", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_inbox_triage.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_send_chords", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_send_chords.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_send_routing", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_send_routing.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_changed_files", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_changed_files.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_unified_diff", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_unified_diff.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_md_table_ops", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_md_table_ops.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_syntax", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_syntax.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_read_cursor", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_read_cursor.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_mock_scale", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_mock_scale.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_switch_probe", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_switch_probe.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_session_sound", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_session_sound.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_settings_transfer", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_settings_transfer.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_slash_extras", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_slash_extras.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_session_theme", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_session_theme.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_background", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_background.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_artifact_models", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_artifact_models.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_artifact_document", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_artifact_document.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_artifact_exits", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_artifact_exits.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_companion_container", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_companion_container.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_bulk_select", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_bulk_select.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_link_detect", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_link_detect.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_redact_links", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_redact_links.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_emoji_clusters", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_emoji_clusters.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_bidi_preview", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_bidi_preview.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_plain_preview", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_plain_preview.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_inline_math", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_inline_math.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_work_stretch", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_work_stretch.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_transcript_display", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_transcript_display.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_drafts_wire", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_drafts_wire.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_menu_keys", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_menu_keys.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_activation", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_activation.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_tooltip", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_tooltip.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_overlay_lifecycle", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_overlay_lifecycle.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_control_state", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_control_state.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_global_hotkeys", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_global_hotkeys.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_settings_catalog", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_settings_catalog.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_reply_quote", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_reply_quote.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_focus_ring", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_focus_ring.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_ask_card", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_ask_card.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_tool_kinds", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_tool_kinds.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_notice_kinds", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_notice_kinds.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_transcript_reconcile", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_transcript_reconcile.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_element_rows", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_element_rows.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_thinking_tags", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_thinking_tags.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_snooze", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_snooze.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_journal_auth", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_journal_auth.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_inbox_sync_store", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_inbox_sync_store.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_wire_clock", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_wire_clock.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_session_cache_clocks", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_session_cache_clocks.cpp", "src/api/disk_cache.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_appearance_sink", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_appearance_sink.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_tab_keep_flash", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_tab_keep_flash.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_tab_find_state", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_tab_find_state.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_quit_confirmation", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_quit_confirmation.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_text_zoom", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_text_zoom.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_line_spacing", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_line_spacing.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_sidebar_rail", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_sidebar_rail.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_chart_spec", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_chart_spec.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_session_origin", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_session_origin.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_sidebar_hysteresis", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_sidebar_hysteresis.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_paste_image", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_paste_image.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_transcript_export", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_transcript_export.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_resume_paging", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_resume_paging.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_mock_knobs", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_mock_knobs.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_message_fixture", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_message_fixture.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_ui_clock", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_ui_clock.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_text_edit_actions", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_text_edit_actions.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_clipboard_isolation", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_clipboard_isolation.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_edit_verb_queue", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_edit_verb_queue.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_pin_geometry", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_pin_geometry.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_inbox_sync_driver", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_inbox_sync_driver.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_snooze_parse", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_snooze_parse.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_snooze_custom_flow", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_snooze_custom_flow.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_snooze_menu", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_snooze_menu.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_inbox_state_client", .kind = .unit, .arc = true, .srcs = &.{ "tests/unit/test_inbox_state_client.cpp", "src/api/journal_auth.cpp", "src/api/journal_client.cpp", "src/ws_socket.mm" }, .frameworks = &.{ "CFNetwork", "Foundation" } },
    .{ .name = "test_artifact_policy", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_artifact_policy.cpp", "src/api/disk_cache.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_pane_memory", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_pane_memory.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_transcript_ledger", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_transcript_ledger.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_composer_strip", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_composer_strip.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_composer_capsule", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_composer_capsule.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_surface_tabs", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_surface_tabs.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_web_panel_payload", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_web_panel_payload.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_saved_views", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_saved_views.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_model_menu_cache", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_model_menu_cache.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_surface_never_sends", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_surface_never_sends.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_child_rows", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_child_rows.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_catalog_boards", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_catalog_boards.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_artifact_library", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_artifact_library.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_blocked_recovery", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_blocked_recovery.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_widget_retire", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_widget_retire.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_gpu_mem", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_gpu_mem.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_texture_budget", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_texture_budget.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_downscale", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_downscale.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_footer_geometry", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_footer_geometry.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_secondary_surface", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_secondary_surface.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_minimap_marks", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_minimap_marks.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_minimap_scrub", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_minimap_scrub.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_frame_activity", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_frame_activity.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_click_latch", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_click_latch.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_native_e2e_guard", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_native_e2e_guard.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_latency", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_latency.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_new_thread", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_new_thread.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_focus_routing", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_focus_routing.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_follow_latch", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_follow_latch.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_tab_groups", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_tab_groups.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_tab_groups_json", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_tab_groups_json.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_layout_document", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_layout_document.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_pane_zoom", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_pane_zoom.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_layout_import", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_layout_import.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_pane_layout", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_pane_layout.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_workspace_switcher", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_workspace_switcher.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_pane_geometry", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_pane_geometry.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_draft_key", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_draft_key.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_data", .kind = .unit, .arc = true, .srcs = &.{ "tests/unit/test_data.cpp", "src/api/backend_endpoints.cpp", "src/api/config.cpp", "src/api/mock_client.cpp", "src/api/http_client.cpp", "src/api/journal_client.cpp", "src/api/journal_auth.cpp", "src/ws_socket.mm", "src/api/disk_cache.cpp" }, .frameworks = &.{ "CFNetwork", "Foundation" } },
    .{ .name = "test_settings", .kind = .unit, .arc = true, .srcs = &.{ "tests/unit/test_settings.cpp", "src/settings.cpp", "src/api/backend_endpoints.cpp", "src/api/config.cpp", "src/api/mock_client.cpp", "src/api/http_client.cpp", "src/api/journal_client.cpp", "src/api/journal_auth.cpp", "src/ws_socket.mm", "src/afterhours_files.cpp" }, .frameworks = &.{ "CFNetwork", "Foundation" } },
    .{ .name = "test_e2e", .kind = .unit, .arc = true, .srcs = &.{ "tests/e2e/test_e2e.cpp", "src/api/backend_endpoints.cpp", "src/api/config.cpp", "src/api/mock_client.cpp", "src/api/http_client.cpp", "src/api/journal_client.cpp", "src/api/journal_auth.cpp", "src/ws_socket.mm" }, .frameworks = &.{ "CFNetwork", "Foundation" } },
    .{ .name = "test_perf", .kind = .perf, .arc = false, .srcs = &.{ "tests/e2e/test_perf.cpp", "src/api/disk_cache.cpp", "src/api/backend_endpoints.cpp", "src/api/journal_auth.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_background_budget", .kind = .perf, .arc = false, .srcs = &.{ "tests/perf/test_background_budget.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_real", .kind = .app, .arc = true, .srcs = &.{ "tests/e2e/test_real.cpp", "src/api/backend_endpoints.cpp", "src/api/config.cpp", "src/api/mock_client.cpp", "src/api/http_client.cpp", "src/api/journal_client.cpp", "src/api/journal_auth.cpp", "src/ws_socket.mm" }, .frameworks = &.{ "CFNetwork", "Foundation" } },
    .{ .name = "test_journal", .kind = .unit, .arc = true, .srcs = &.{ "tests/unit/test_journal.cpp", "src/api/journal_auth.cpp", "src/api/journal_client.cpp", "src/ws_socket.mm" }, .frameworks = &.{ "CFNetwork", "Foundation" } },
    .{ .name = "test_menubar", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_menubar.mm", "src/menubar.mm", "src/settings.cpp", "src/afterhours_files.cpp" }, .frameworks = &.{ "AppKit", "Carbon" } },
    .{ .name = "bench_catalog", .kind = .perf, .arc = true, .srcs = &.{ "tools/bench_catalog.cpp", "src/api/journal_auth.cpp", "src/api/journal_client.cpp", "src/ws_socket.mm" }, .frameworks = &.{ "CFNetwork", "Foundation" } },
    .{ .name = "bench_chat_providers", .kind = .perf, .arc = true, .srcs = &.{ "tools/bench_chat_providers.cpp", "src/api/chat_providers.cpp", "src/api/backend_endpoints.cpp", "src/api/http_client.cpp", "src/api/journal_auth.cpp" }, .frameworks = &.{ "CFNetwork", "Foundation" } },
    .{ .name = "test_journal_local", .kind = .unit, .arc = true, .srcs = &.{ "tests/e2e/test_journal_local.cpp", "src/api/backend_endpoints.cpp", "src/api/journal_auth.cpp", "src/api/journal_client.cpp", "src/ws_socket.mm" }, .frameworks = &.{ "CFNetwork", "Foundation" } },
    .{ .name = "test_native_extras", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_native_extras.mm", "src/native_extras.mm" }, .frameworks = &.{ "AppKit", "AVFoundation", "ScreenCaptureKit", "Carbon", "CoreSpotlight", "CoreText", "MetalKit", "UniformTypeIdentifiers", "UserNotifications", "Intents", "ServiceManagement" } },
    .{ .name = "test_file_drop_bridge", .kind = .app, .arc = false, .srcs = &.{ "tests/unit/test_file_drop_bridge.mm", "src/native_extras.mm", "src/sokol_impl.mm" }, .frameworks = &.{  } },
    .{ .name = "test_session_privacy", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_session_privacy.cpp", "src/api/disk_cache.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_spotlight_catalog", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_spotlight_catalog.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_div_move", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_div_move.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_entity_lookup", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_entity_lookup.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_small_vector", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_small_vector.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_store_wire", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_store_wire.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_backend_endpoints", .kind = .unit, .arc = true, .srcs = &.{ "tests/unit/test_backend_endpoints.cpp", "src/api/backend_endpoints.cpp", "src/api/journal_auth.cpp" }, .frameworks = &.{ "CFNetwork", "Foundation" } },
    .{ .name = "test_chat_providers", .kind = .unit, .arc = true, .srcs = &.{ "tests/unit/test_chat_providers.cpp", "src/api/chat_providers.cpp", "src/api/backend_endpoints.cpp", "src/api/http_client.cpp", "src/api/journal_auth.cpp" }, .frameworks = &.{ "CFNetwork", "Foundation" } },
    .{ .name = "test_butterfly_client", .kind = .unit, .arc = true, .srcs = &.{ "tests/unit/test_butterfly_client.cpp", "src/api/butterfly_client.cpp", "src/api/backend_endpoints.cpp", "src/api/http_client.cpp", "src/api/journal_auth.cpp" }, .frameworks = &.{ "CFNetwork", "Foundation" } },
    .{ .name = "test_chat_widgets", .kind = .unit, .arc = false, .srcs = &.{ "tests/unit/test_chat_widgets.cpp" }, .frameworks = &.{  } },
    .{ .name = "test_journal_real", .kind = .unit, .arc = true, .srcs = &.{ "tests/e2e/test_journal_real.cpp", "src/api/journal_auth.cpp", "src/api/journal_client.cpp", "src/ws_socket.mm" }, .frameworks = &.{ "CFNetwork", "Foundation" } },
};

// The executables the default `test` step runs, in the makefile's order: UNIT_TEST_EXES
// then test_e2e and test_perf. test_real, test_journal_real and
// test_journal_local are reached by their own steps.
const run_by_default = [_][]const u8{
    "test_native_extras",
    "test_file_drop_bridge",
    "test_menubar",
    "test_shortcuts",
    "test_spotlight_catalog",
    "test_session_privacy",
    "test_api",
    "test_auth",
    "test_send",
    "test_stream",
    "test_tools",
    "test_textinput",
    "test_input_pipeline",
    "test_data",
    "test_settings",
    "test_journal",
    "test_backend_endpoints",
    "test_chat_providers",
    "test_butterfly_client",
    "test_chat_widgets",
    "test_store_wire",
    "test_elicitation",
    "test_ask_card",
    "test_notify_events",
    "test_find_nav",
    "test_subagent_parent_index",
    "test_sidebar_buckets",
    "test_created_at_walk",
    "test_composer_templates",
    "test_session_catalog",
    "test_cold_catalog",
    "test_sidebar_query",
    "test_search_index",
    "test_palette_ranking",
    "test_session_changes",
    "test_thread_mention",
    "test_memory_wire",
    "test_issues",
    "test_spaces_wire",
    "test_companion_wire",
    "test_scroll_memory",
    "test_icon_ink",
    "test_folders_wire",
    "test_image_markup",
    "test_pins_wire",
    "test_synced_preferences",
    "test_e2e_coord_args",
    "test_update_ready",
    "test_faces",
    "test_md_list_gap",
    "test_link_preview",
    "test_face_marks",
    "test_status_glyph",
    "test_attachment_chip",
    "test_space_manage",
    "test_face_menubar",
    "test_caret_clock",
    "test_caret_geometry",
    "test_transcript_writer",
    "test_screen_capture",
    "test_create_title",
    "test_list_failure",
    "test_selection_quote",
    "test_element_table",
    "test_element_kinds",
    "test_element_tree",
    "test_md_table_align",
    "test_code_wrap",
    "test_reading_column",
    "test_transcript_preview",
    "test_md_image",
    "test_shortcode",
    "test_memory_page",
    "test_folder_state",
    "test_home_buckets",
    "test_contains_lower",
    "test_snippet_text",
    "test_diff",
    "test_ellipsize",
    "test_compaction",
    "test_trend",
    "test_tab_colors",
    "test_footer_geometry",
    "test_secondary_surface",
    "test_pane_memory",
    "test_transcript_ledger",
    "test_composer_capsule",
    "test_composer_strip",
    "test_surface_tabs",
    "test_web_panel_payload",
    "test_surface_never_sends",
    "test_child_rows",
    "test_catalog_boards",
    "test_artifact_library",
    "test_blocked_recovery",
    "test_transcript_reconcile",
    "test_element_rows",
    "test_thinking_tags",
    "test_snooze",
    "test_journal_auth",
    "test_inbox_sync_store",
    "test_wire_clock",
    "test_session_cache_clocks",
    "test_appearance_sink",
    "test_tab_keep_flash",
    "test_tab_find_state",
    "test_quit_confirmation",
    "test_text_zoom",
    "test_line_spacing",
    "test_sidebar_rail",
    "test_chart_spec",
    "test_session_origin",
    "test_sidebar_hysteresis",
    "test_paste_image",
    "test_transcript_export",
    "test_resume_paging",
    "test_mock_knobs",
    "test_message_fixture",
    "test_ui_clock",
    "test_text_edit_actions",
    "test_clipboard_isolation",
    "test_edit_verb_queue",
    "test_pin_geometry",
    "test_inbox_sync_driver",
    "test_snooze_parse",
    "test_snooze_custom_flow",
    "test_snooze_menu",
    "test_inbox_state_client",
    "test_artifact_policy",
    "test_tool_kinds",
    "test_notice_kinds",
    "test_wrap_count",
    "test_md_spans",
    "test_text_cache",
    "test_widget_retire",
    "test_gpu_mem",
    "test_texture_budget",
    "test_downscale",
    "test_digest_layout",
    "test_heap_walk",
    "test_minimap_scrub",
    "test_minimap_marks",
    "test_focus_ring",
    "test_outbox",
    "test_atlas_guard",
    "test_frame_activity",
    "test_click_latch",
    "test_latency",
    "test_follow_latch",
    "test_tab_groups",
    "test_tab_groups_json",
    "test_layout_document",
    "test_layout_import",
    "test_pane_zoom",
    "test_pane_layout",
    "test_workspace_switcher",
    "test_pane_geometry",
    "test_draft_key",
    "test_new_thread",
    "test_focus_routing",
    "test_theme_contrast",
    "test_theme_tokens",
    "test_design_tokens",
    "test_font_weights",
    "test_code_font",
    "test_script_fallback_fonts",
    "test_native_menu",
    "test_native_menu_snapshot",
    "test_halt_state",
    "test_model_menu_cache",
    "test_a11y_bridge",
    "test_anchored_surface",
    "test_activation",
    "test_menu_keys",
    "test_slash_row",
    "test_slash_commands",
    "test_thinking_elapsed",
    "test_keycaps",
    "test_run_outcome_label",
    "test_edge_fade",
    "test_tool_pace",
    "test_share",
    "test_inbox_triage",
    "test_send_chords",
    "test_send_routing",
    "test_changed_files",
    "test_unified_diff",
    "test_md_table_ops",
    "test_read_cursor",
    "test_mock_scale",
    "test_open_fetch",
    "test_switch_probe",
    "test_session_sound",
    "test_settings_transfer",
    "test_slash_extras",
    "test_session_theme",
    "test_background",
    "test_background_budget",
    "test_artifact_models",
    "test_artifact_document",
    "test_artifact_exits",
    "test_companion_container",
    "test_bulk_select",
    "test_link_detect",
    "test_redact_links",
    "test_emoji_clusters",
    "test_bidi_preview",
    "test_plain_preview",
    "test_inline_math",
    "test_work_stretch",
    "test_transcript_display",
    "test_drafts_wire",
    "test_tooltip",
    "test_overlay_lifecycle",
    "test_control_state",
    "test_find_memo",
    "test_sticky_prompt",
    "test_div_move",
    "test_entity_lookup",
    "test_small_vector",
    "test_widget_key",
    "test_settings_catalog",
    "test_reply_quote",
    "test_global_hotkeys",
    "test_e2e",
    "test_perf",
};

// The tests whose whole include closure stays in core (scripts/check_layers.py
// recomputes it). They link libhanabi_core.a and nothing else of hanabi's, so
// `zig build test-core` never compiles a socket or a window. A test that
// isn't listed here or below is a UI test, which is the safe default for a
// new one; listing it is a claim the checker then holds it to.
const core_tests = [_][]const u8{
    "test_notify_events", "test_diff", "test_trend",
    "test_heap_walk", "test_ellipsize", "test_sidebar_query",
    "test_search_index", "test_palette_ranking", "test_update_ready",
    "test_switch_probe", "test_quit_confirmation", "test_text_zoom",
    "test_line_spacing", "test_paste_image", "test_web_panel_payload",
    "test_blocked_recovery", "test_downscale", "test_click_latch",
    "test_latency", "test_tab_groups", "test_tab_groups_json",
    "test_small_vector",
};
// The same claim one layer up: core plus the client, no UI header, no
// Afterhours, no AppKit or Metal. They link libhanabi_core.a and
// libhanabi_client.a.
const client_tests = [_][]const u8{
    "test_auth", "test_send", "test_tools",
    "test_elicitation", "test_compaction", "test_outbox",
    "test_session_catalog", "test_cold_catalog", "test_session_changes",
    "test_memory_wire", "test_issues", "test_spaces_wire",
    "test_companion_wire", "test_folders_wire", "test_pins_wire",
    "test_synced_preferences", "test_link_preview", "test_space_manage",
    "test_transcript_writer", "test_create_title", "test_list_failure",
    "test_element_table", "test_element_kinds", "test_element_tree",
    "test_shortcode", "test_halt_state", "test_mock_scale",
    "test_drafts_wire", "test_tool_kinds", "test_notice_kinds",
    "test_journal_auth", "test_session_cache_clocks", "test_transcript_export",
    "test_resume_paging", "test_mock_knobs", "test_message_fixture",
    "test_inbox_state_client", "test_artifact_policy", "test_surface_never_sends",
    "test_draft_key", "test_store_wire", "test_backend_endpoints",
    "test_chat_providers", "test_chat_widgets", "test_butterfly_client",
};

// ---- three static libraries, and a thin app on top ------------------------
//
// Hanabi is the client -- whatever it talks to is the server -- so the
// layers are:
//
//   hanabi_core    shared, pure code with no window and no network in it:
//                  the layout document, the query grammar, search, palette
//                  ranking, and the utilities under src/util that draw
//                  nothing. Most of it is header-only on purpose (there's no
//                  LTO here, so a helper called per line shouldn't trade
//                  inlining for a build saving), which is why this archive
//                  is small and `zig build test-core` is where the headers
//                  get proved on their own.
//   hanabi_client  src/api plus the socket: HTTP, the journal client, the
//                  provider clients, the mock, the disk cache and the outbox.
//                  It depends on core and on Foundation, and on nothing that
//                  can draw.
//   hanabi_ui      everything that draws or takes input: the ECS units,
//                  the font system, plugins, the native macOS bridges, and
//                  settings, which reads the UI's own tables.
//   hanabi         main.cpp, the build stamp, and the allocation counters.
//                  The counters stay here rather than in core because they
//                  define the global operator new; in an archive every test
//                  links, the linker would pull them into every test.
//
// src/core holds the headers both sides need, so the client no longer
// reaches into src/ui for a model list or a palette table and the layout
// document no longer lives with the systems that draw it. tab_model.h and
// components.h stayed UI: both include Afterhours, so calling them core
// would have been a label rather than a boundary.
//
// scripts/check_layers.py holds all of this to the tree -- every compiled
// source's include closure, the shared headers, and the test lists above.
// The archives themselves are per flag set, so the app, the scripted twin,
// the dev app and the tests each get the objects their own flags made, and
// an object nobody recompiled is still the cross-checkout cache's object.
const core_sources = [_][]const u8{"src/util/process.cpp"};
const client_sources = [_][]const u8{
    "src/api/journal_auth.cpp", "src/api/journal_client.cpp", "src/api/auth.cpp",
    "src/api/backend_endpoints.cpp", "src/api/butterfly_client.cpp", "src/api/chat_providers.cpp", "src/api/config.cpp",
    "src/api/disk_cache.cpp", "src/api/http_client.cpp", "src/api/mock_client.cpp",
    "src/api/token_store.cpp",
};
// The socket is Foundation, compiled under ARC. It's the client's one
// Objective-C++ file, and it imports no AppKit.
const client_arc_sources = [_][]const u8{"src/ws_socket.mm"};
const ui_sources = [_][]const u8{
    "src/preload.cpp",
    "src/settings.cpp", "src/plugins/plugin_host.cpp", "src/ui/font_system.cpp",
    "src/afterhours_files.cpp",     "src/ui_context.cpp",
    // The app's systems, a unit apiece where they're big and a unit per
    // neighbourhood where they aren't (ecs/system_units.h). main.cpp used to
    // include every one of these headers itself, and that single unit was
    // most of a clean build and all of an incremental one.
    "src/ecs/main_pane_unit.cpp",   "src/ecs/sidebar_unit.cpp",      "src/ecs/settings_unit.cpp",
    "src/ecs/loader_unit.cpp",      "src/ecs/tab_bar_unit.cpp",      "src/ecs/command_unit.cpp",
    "src/ecs/companion_unit.cpp", "src/ecs/plugin_unit.cpp", "src/ecs/overlay_unit.cpp",      "src/ecs/input_unit.cpp",
    "src/ecs/artifact_unit.cpp",    "src/ecs/memory_unit.cpp",
    "src/ecs/main_pane_popover_unit.cpp", "src/ecs/main_pane_composer_unit.cpp",
    "src/ecs/main_pane_text_unit.cpp", "src/ecs/main_pane_rows_unit.cpp",
    "src/ecs/settings_rows_unit.cpp", "src/ecs/settings_store_unit.cpp", "src/ecs/loader_drive_unit.cpp", "src/ecs/tab_bar_menu_unit.cpp",
    "src/ecs/sidebar_chrome_unit.cpp", "src/ecs/sidebar_rows_unit.cpp",
    "src/ecs/main_pane_bubble_unit.cpp", "src/ecs/main_pane_toolrow_unit.cpp", "src/ecs/main_pane_notice_unit.cpp", "src/ecs/main_pane_home_unit.cpp",
    "src/ecs/main_pane_shell_unit.cpp", "src/ecs/main_pane_find_unit.cpp", "src/ecs/sidebar_menu_unit.cpp", "src/ecs/sidebar_listmenu_unit.cpp",
    "src/ecs/sidebar_search_unit.cpp", "src/ecs/sidebar_chatrow_unit.cpp",
    "src/ecs/element_unit.cpp",
    // The scripted commands. Empty without the e2e define, so a shipping
    // binary carries no test vocabulary (ecs/e2e_unit.h).
    "src/ecs/e2e_unit.cpp",
};
const ui_objc_sources = [_][]const u8{
    "src/native_snooze_prompt.mm", "src/a11y_bridge.mm", "src/gpu_mem.mm", "src/menubar.mm", "src/native_capture_probe.mm", "src/native_extras.mm", "src/pointer_probe.mm", "src/resize_drive.mm", "src/pinch_bridge.mm", "src/return_keys.mm", "src/sokol_impl.mm",
};
// The ObjC++ files compiled under ARC (native_menu.mm needs __weak).
const ui_arc_sources = [_][]const u8{ "src/native_menu.mm", "src/plugins/native_plugins.mm" };
// What's left of the app itself.
const app_sources = [_][]const u8{ "src/main.cpp", "src/util/alloc_counters.cpp" };
// Compiled on its own with the commit hash as a define; see build_stamp.h.
const app_stamp_source = [_][]const u8{"src/build_stamp.cpp"};

const frameworks = [_][]const u8{
    "CoreFoundation", "CoreServices", "CoreText",           "Metal",        "MetalKit",
    "Cocoa",          "QuartzCore",   "Carbon",             "CoreSpotlight", "UniformTypeIdentifiers",
    "UserNotifications", "AVFoundation", "ScreenCaptureKit", "Intents", "ServiceManagement", "WebKit",
};

const cxx_std = "-std=c++23";
// CXXFLAGS_BASE + CXXFLAGS_SUPPRESS, verbatim from the makefile. The
// suppressions are the project's stated third-party policy: they silence
// patterns in vendored headers, not in hanabi's own sources, which are held to
// -Wall -Wextra -Wpedantic clean.
const app_warnings = [_][]const u8{
    "-Wall",                        "-Wextra",                        "-Wpedantic",
    "-Wno-deprecated-volatile",     "-Wno-missing-field-initializers", "-Wno-c99-extensions",
    "-Wno-unused-function",         "-Wno-sign-conversion",           "-Wno-deprecated-literal-operator",
};
const test_warnings = [_][]const u8{
    "-Wall", "-Wextra", "-Wno-deprecated-literal-operator", "-Wno-sign-conversion",
};

// The app sources the scripted-UI twin really compiles differently: the ones
// whose include closure reaches a file that branches on
// AFTER_HOURS_ENABLE_E2E_TESTING, in src/ or in afterhours itself. The
// define used to go on all 25, so `zig build uitest-build` after a built app
// recompiled config.cpp, http_client.cpp, sokol_impl.mm and 16 others into
// objects identical to the ones already on disk -- about 80 CPU-seconds of
// the twin's 240, spent contending with main.cpp for cores. The system units
// are all on the list, and that isn't the split giving the saving back: the
// library's renderer registers visible text under the define and the app's
// test hooks branch on it, so a unit that draws really does compile to
// something else. What changed is that the twin now recompiles those units
// side by side instead of queueing them all through main.cpp.
// scripts/check_e2e_sources.py recomputes the closure in source checks so a
// new include cannot make this list stale in the dangerous direction: a
// source that starts reaching an e2e branch fails there until it is listed.
const e2e_sources = [_][]const u8{
    "src/api/journal_client.cpp", "src/main.cpp",           "src/preload.cpp",
    "src/ui/font_system.cpp",        "src/native_extras.mm",   "src/pointer_probe.mm",
    "src/pinch_bridge.mm", "src/return_keys.mm",
    "src/ui_context.cpp",            "src/ecs/main_pane_unit.cpp", "src/ecs/sidebar_unit.cpp",
    "src/ecs/settings_unit.cpp",     "src/ecs/loader_unit.cpp",    "src/ecs/tab_bar_unit.cpp",
    "src/ecs/command_unit.cpp", "src/ecs/plugin_unit.cpp", "src/ecs/companion_unit.cpp", "src/ecs/overlay_unit.cpp",
    "src/ecs/input_unit.cpp",        "src/ecs/e2e_unit.cpp",        "src/ecs/element_unit.cpp",
    "src/ecs/artifact_unit.cpp",     "src/ecs/memory_unit.cpp",
    "src/ecs/main_pane_popover_unit.cpp", "src/ecs/main_pane_composer_unit.cpp",
    "src/ecs/main_pane_text_unit.cpp", "src/ecs/main_pane_rows_unit.cpp",
    "src/ecs/settings_rows_unit.cpp", "src/ecs/settings_store_unit.cpp", "src/ecs/loader_drive_unit.cpp", "src/ecs/tab_bar_menu_unit.cpp",
    "src/ecs/sidebar_chrome_unit.cpp", "src/ecs/sidebar_rows_unit.cpp",
    "src/ecs/main_pane_bubble_unit.cpp", "src/ecs/main_pane_toolrow_unit.cpp", "src/ecs/main_pane_notice_unit.cpp", "src/ecs/main_pane_home_unit.cpp",
    "src/ecs/main_pane_shell_unit.cpp", "src/ecs/main_pane_find_unit.cpp", "src/ecs/sidebar_menu_unit.cpp", "src/ecs/sidebar_listmenu_unit.cpp",
    "src/ecs/sidebar_search_unit.cpp", "src/ecs/sidebar_chatrow_unit.cpp",
};

pub fn build(b: *std.Build) void {
    // Everything lands in output/ -- the paths scripts/*.sh, the screenshot
    // suite and the docs already use -- not zig-out/.
    b.resolveInstallPrefix(b.pathFromRoot("output"), .{ .exe_dir = b.pathFromRoot("output") });

    // No -Dtarget / -Doptimize: the compiler is Apple clang++ for the host,
    // and optimisation is stated per source group (-O2 app, -O0 unit tests,
    // -O2 perf), the way the makefile did it.

    const sanitize = b.option(bool, "sanitize", "AddressSanitizer + UndefinedBehaviorSanitizer on the app, the scripted-UI harness and every test (default false; see docs/SANITIZERS.md for the toolchain this Mac needs)") orelse false;
    // A sanitized app defaults to -O1 rather than -O2: the optimiser at -O2
    // inlines and reorders enough that a report's line is often a neighbour
    // of the fault, and -O0 makes the harness too slow to fuzz with. An
    // explicit -Dopt still wins, because somebody asking for -O2 reports is
    // asking what the shipped optimisation does.
    const opt_option = b.option(u8, "opt", "App optimisation level (0-3). With none given the installed app -- the one run, run-mock and live launch -- is -O2 and the dev app is -O0; under -Dsanitize=true both are -O1. An explicit level applies to both, and the gates then refuse anything that isn't their -O2 (or sanitized) binary");
    const opt = opt_option orelse (if (sanitize) @as(u8, 1) else @as(u8, 2));
    // What `dev`, `dev-uitest` and `run-dev` build, and nothing else. The
    // interactive launches used to take this app on the theory that nobody
    // launching Hanabi to look at an edit is measuring it. The theory was
    // wrong in the way that matters: `make run` and `make muse` are also
    // how a person USES Hanabi all day, and at -O0 every frame missed a
    // 120 Hz budget (12-17 ms of thread CPU against 1.5-3.6 at -O2, on the
    // same fixtures), so the app a person felt was seven to nine times
    // slower than the app every gate measured. Docs/perf/DAILY_DRIVER.md
    // has the paired numbers. Editing keeps its fast loop here; it just has
    // to ask for it by name now. Sanitized stays -O1 for the reason above:
    // -O0 under ASan is too slow to fuzz or soak with.
    const dev_opt = opt_option orelse (if (sanitize) @as(u8, 1) else @as(u8, 0));
    const openssl_prefix = detectOpenSsl(b);
    const tls = b.option(bool, "tls", "Link OpenSSL for https backends (default: on when `brew --prefix openssl@3` resolves)") orelse (openssl_prefix != null);
    // `zig build` reports a C translation unit's diagnostics only when it
    // FAILS; a warning on a successful compile is dropped on the floor
    // (measured: an unused-parameter warning `zig c++` prints is silent under
    // `zig build`). So warnings are errors here by default -- the toolchain is
    // pinned, so the set is deterministic -- and every warning is either fixed
    // or an explicit, named suppression in app_warnings. -Dwerror=false is the
    // escape hatch for reading past one while working.
    const werror = b.option(bool, "werror", "Treat compiler warnings as errors (default true; a warning is fixed, never hidden)") orelse true;
    // Optimised code carries line tables, not full DWARF. Measured on
    // src/main.cpp alone, -g took 83-84s and wrote a 91MB object where
    // -gline-tables-only took 70s and wrote 40MB, and every rebuild of a UI
    // header pays that again because main.cpp is the whole critical path.
    // What the line tables keep is what this project actually reads: 533,738
    // of the 535,175 inlined-subroutine entries survive, so `atos` still
    // resolves inlined header code for scripts/alloc_sites.py and a crash
    // still names its file and line. What goes is variables, parameters and
    // types in code the optimiser has mostly moved anyway. The unit tests
    // stay on full -g, where they are -O0 and a debugger can use all of it.
    const full_debug = b.option(bool, "full-debug", "Full DWARF for the optimised app as well (-g: variables and types in lldb, a slower build)") orelse false;
    // An unoptimised app is one somebody means to sit in with a debugger.
    const debug_flag: []const u8 = if (full_debug or opt == 0 or sanitize) "-g" else "-gline-tables-only";
    if (tls and openssl_prefix == null) {
        std.debug.print("-Dtls=true but `brew --prefix openssl@3` resolved nothing; install openssl@3 or build with -Dtls=false\n", .{});
        std.process.exit(2);
    }

    // The afterhours pin, checked before anything compiles. `git pull` moves
    // this repo without moving its submodule, and the first symptom used to
    // be a C++ error three headers down ("no member named
    // 'with_focus_ring_thickness'") a minute into src/main.cpp, pointing at
    // hanabi code that was not wrong. Every compile depends on this one
    // step, so a stale or uninitialised vendor stops the build in a second
    // with the command that fixes it; steps that compile nothing (`count`,
    // `--help`) are not held up by it. The checker itself decides the shapes
    // that pass -- a tarball with no git metadata, a vendor tree that is not
    // a checkout, a dirty vendor at the pin, a staged pin bump -- and never
    // moves a working tree. Deliberate vendor work at another commit says so
    // once, here or in the environment.
    const allow_vendor_mismatch = b.option(bool, "allow-vendor-mismatch", "Build against whatever vendor/afterhours is checked out, instead of refusing a commit other than the pin") orelse
        std.mem.eql(u8, b.graph.environ_map.get("HANABI_ALLOW_VENDOR_MISMATCH") orelse "", "1");
    {
        const pin = b.addSystemCommand(&.{ "/usr/bin/python3", "scripts/check_submodule_pin.py" });
        pin.setName("vendor/afterhours is the pinned commit");
        pin.setCwd(b.path("."));
        // It reads the working tree, so a cached pass would be a pass about
        // some earlier tree. It is a few git reads, and it produces no file,
        // so depending on it orders the compiles without re-keying them.
        pin.has_side_effects = true;
        pin_check = if (allow_vendor_mismatch) null else &pin.step;
        const step = b.step("check-vendor", "Check vendor/afterhours against the pin, without building anything");
        step.dependOn(&pin.step);
    }

    // ---- generated headers -------------------------------------------------
    // branding.h + Info.plist, from the config and the template: an output
    // directory of a Run step, so the header is regenerated when either input
    // (or the generator) changes and the compile that includes it follows.
    // The four identity fields default to resources/macos/branding.json;
    // -Dapp-name=Ember -Dbundle-id=... -Dexecutable-name=... -Durl-scheme=...
    // build an isolated alternate identity (the makefile's APP_NAME= etc.).
    const brand_overrides = [_][2]?[]const u8{
        .{ "--app-name", b.option([]const u8, "app-name", "Branding: display name (default from branding.json)") },
        .{ "--bundle-id", b.option([]const u8, "bundle-id", "Branding: bundle identifier") },
        .{ "--executable-name", b.option([]const u8, "executable-name", "Branding: executable name inside the bundle") },
        .{ "--url-scheme", b.option([]const u8, "url-scheme", "Branding: URL scheme") },
    };
    app_name_override = brand_overrides[0][1];
    const brand = b.addSystemCommand(&.{"/usr/bin/python3"});
    brand.addFileArg(b.path("scripts/branding.py"));
    brand.addArg("--config");
    brand.addFileArg(b.path("resources/macos/branding.json"));
    brand.addArg("generate");
    for (brand_overrides) |pair| if (pair[1]) |v| brand.addArgs(&.{ pair[0].?, v });
    brand.addArg("--template");
    brand.addFileArg(b.path("resources/macos/Info.plist"));
    brand.addArg("--output-dir");
    const branding_dir = brand.addOutputDirectoryArg("branding");
    const info_plist = branding_dir.path(b, "Info.plist");

    // The build stamp: the short hash of HEAD, re-read on every `zig build`,
    // handed as a define to src/build_stamp.cpp ALONE. A changed hash
    // recompiles that three-line file and relinks; nothing else sees it. (A
    // generated header on an include path would have re-keyed every object
    // in the tree -- the path of a content-addressed directory is part of
    // each compile's command line -- measured as a full rebuild per commit.)
    const stamp_define = b.fmt("-DHANABI_BUILD_STAMP_VALUE=\"{s}\"", .{gitShortHead(b)});

    // ---- the app, and its scripted-UI twin ----------------------------------
    const opt_flag = b.fmt("-O{d}", .{opt});
    const app = makeApp(b, .{
        .name = "hanabi",
        .opt_flag = opt_flag,
        .tls = if (tls) openssl_prefix else null,
        .e2e = false,
        .werror = werror,
        .sanitize = sanitize,
        .debug_flag = debug_flag,
        .branding_dir = branding_dir,
        .stamp_define = stamp_define,
    });
    // `output/hanabi.exe`: the extension the whole repo keys on.
    const install_app = b.addInstallFileWithDir(app.exe, .prefix, "hanabi.exe");
    const resources = b.addInstallDirectory(.{ .source_dir = b.path("resources"), .install_dir = .prefix, .install_subdir = "resources" });
    b.getInstallStep().dependOn(&install_app.step);
    b.getInstallStep().dependOn(&resources.step);

    const uitest = makeApp(b, .{
        .name = "hanabi_uitest",
        .opt_flag = opt_flag,
        .tls = if (tls) openssl_prefix else null,
        .e2e = true,
        .werror = werror,
        .sanitize = sanitize,
        .debug_flag = debug_flag,
        .branding_dir = branding_dir,
        .stamp_define = stamp_define,
    });
    const install_uitest = b.addInstallFileWithDir(uitest.exe, .prefix, "hanabi_uitest.exe");
    const uitest_build = b.step("uitest-build", "Build output/hanabi_uitest.exe (the scripted-UI harness) without running it");
    uitest_build.dependOn(&install_uitest.step);
    uitest_build.dependOn(&resources.step);

    // ---- the libraries on their own ------------------------------------------
    // The app's own archives, at the app's flags, installed where a person
    // can look at them. `client` brings core with it and `ui` brings both,
    // because that's the dependency each one states -- but neither compiles
    // anything above itself, which is the whole reason to ask for one.
    {
        const install_core = b.addInstallFileWithDir(app.core, .{ .custom = "lib" }, "libhanabi_core.a");
        const install_client = b.addInstallFileWithDir(app.client, .{ .custom = "lib" }, "libhanabi_client.a");
        const install_ui = b.addInstallFileWithDir(app.ui, .{ .custom = "lib" }, "libhanabi_ui.a");
        const core_step = b.step("core", "Build output/lib/libhanabi_core.a alone: no window, no network");
        core_step.dependOn(&install_core.step);
        const client_step = b.step("client", "Build output/lib/libhanabi_client.a (and core under it): the API, the socket, the providers and the mock, with nothing that draws");
        client_step.dependOn(&install_client.step);
        client_step.dependOn(&install_core.step);
        const ui_step = b.step("ui", "Build output/lib/libhanabi_ui.a (and the client and core under it): the ECS units, fonts, plugins and the native bridges");
        ui_step.dependOn(&install_ui.step);
        ui_step.dependOn(&install_client.step);
        ui_step.dependOn(&install_core.step);
    }

    // ---- the development build ----------------------------------------------
    // `zig build dev` is the app at -O0 and `zig build dev-uitest` the
    // harness the same way. Only `run-dev` below launches it. They land
    // under output/dev/, NOT at the paths every gate script reads.
    //
    // That separation is the whole safety story, so it's worth being precise
    // about which accidents it closes and which one needs a second lock.
    // The perf gates, the screenshot baselines and the latency sweep measure
    // or photograph output/hanabi.exe and output/hanabi_uitest.exe, and an
    // unoptimised frame isn't the frame anybody ships. While dev and -O2
    // shared those paths, a gate reached through zig was still honest --
    // measured: zig notices the installed file changed under it and
    // reinstalls the -O2 binary from cache -- but a gate script run directly
    // (`bash scripts/measure_launch.sh`, which is how the docs spell several
    // of them) measured whatever the last build happened to leave there.
    // With dev in its own directory that script either finds the -O2 binary
    // or refuses because there isn't one yet; it can no longer find a dev
    // binary wearing the optimised name. The basename stays hanabi.exe on
    // purpose: resources resolve beside the executable, and the resize
    // driver finds the app's frame by that name.
    //
    // The remaining hole is an explicit `-Dopt=0`, which really does install
    // an unoptimised app at the optimised path because somebody asked for a
    // debugger build. Gates therefore don't trust the path either: they
    // depend on scripts/check_build_mode.py reading the mode stamped into
    // the binary (build_stamp.cpp), and they refuse anything that isn't -O2,
    // or sanitized when the whole build is. The perf test executables and
    // bench_catalog never had the hole -- makeTest states -O2 for the perf
    // kind outright -- but they measure alongside the app, so the app beside
    // them is checked too.
    //
    // Dev keeps line tables rather than full DWARF: a crash still names its
    // file and line, and the build doesn't write types and variables nobody
    // asked for. `-Dfull-debug=true` (or an explicit `-Dopt=0` install) is
    // the debugger build.
    const dev_opt_flag = b.fmt("-O{d}", .{dev_opt});
    const dev_debug: []const u8 = if (sanitize or full_debug) "-g" else "-gline-tables-only";
    const dev_resources = b.addInstallDirectory(.{ .source_dir = b.path("resources"), .install_dir = .prefix, .install_subdir = "dev/resources" });
    const dev_step = b.step("dev", "Build output/dev/hanabi.exe unoptimised, for editing and looking (the gates still build and measure -O2 in output/)");
    {
        const dev_app = makeApp(b, .{
            .name = "hanabi",
            .opt_flag = dev_opt_flag,
            .tls = if (tls) openssl_prefix else null,
            .e2e = false,
            .werror = werror,
            .sanitize = sanitize,
            .debug_flag = dev_debug,
            .branding_dir = branding_dir,
            .stamp_define = stamp_define,
        });
        dev_step.dependOn(&b.addInstallFileWithDir(dev_app.exe, .{ .custom = "dev" }, "hanabi.exe").step);
        dev_step.dependOn(&dev_resources.step);
    }
    const dev_uitest_step = b.step("dev-uitest", "Build output/dev/hanabi_uitest.exe unoptimised, for running a few scripts while editing (HANABI_UI_EXE=output/dev/hanabi_uitest.exe; the suite still builds -O2)");
    {
        const dev_uitest = makeApp(b, .{
            .name = "hanabi_uitest",
            .opt_flag = dev_opt_flag,
            .tls = if (tls) openssl_prefix else null,
            .e2e = true,
            .werror = werror,
            .sanitize = sanitize,
            .debug_flag = dev_debug,
            .branding_dir = branding_dir,
            .stamp_define = stamp_define,
        });
        dev_uitest_step.dependOn(&b.addInstallFileWithDir(dev_uitest.exe, .{ .custom = "dev" }, "hanabi_uitest.exe").step);
        dev_uitest_step.dependOn(&dev_resources.step);
    }

    // ---- run -----------------------------------------------------------------
    // Interactive launches build the installed -O2 app, because they're how
    // a person uses Hanabi, not only how an edit gets looked at. The price
    // is real and worth naming: touching a UI unit and typing `make run`
    // pays the optimizer for that unit, which is tens of seconds where the
    // dev loop is a few. `make run-dev` is that loop, stated outright,
    // rather than a default that quietly serves everybody the slow app.
    // A launch with nothing edited costs the same no-op either way, and a
    // pull that moves a few units pays for those units once.
    const run = b.step("run", "Build the optimised app, then run it (.settings.json, then .env; the mock without either)");
    run.dependOn(&command(b, &.{ "bash", "scripts/run_app.sh" }, b.getInstallStep()).step);
    const run_dev = b.step("run-dev", "Build the unoptimised dev app, then run it -- the fast edit loop, at a frame cost nobody should judge the app by");
    const rd = command(b, &.{ "bash", "scripts/run_app.sh" }, dev_step);
    rd.setEnvironmentVariable("HANABI_EXE", "./output/dev/hanabi.exe");
    run_dev.dependOn(&rd.step);
    const run_mock = b.step("run-mock", "Build the optimised app, then run it against the offline mock backend");
    const rm = command(b, &.{"output/hanabi.exe"}, b.getInstallStep());
    rm.setEnvironmentVariable("HANABI_BACKEND", "mock");
    run_mock.dependOn(&rm.step);
    // The live review run, and the one step here that refuses rather than
    // degrading. `run` falls back to the mock when the socket backend
    // isn't configured, which keeps the zero-config default working and
    // makes a review against sample data look exactly like a review
    // against the real thing. This step checks the local .settings.json
    // (or the old HANABI_JOURNAL_* environment), names whatever is unusable, and
    // only then launches -- with the socket backend selected outright, so
    // neither the shell nor a stored token can quietly pick another one.
    // No deployment value lives in the graph or the script; the contract is
    // docs/SERVER_API.md section 5.1. The check is its own node so this
    // graph fails on it as early as a graph can, but the compiles are
    // shared with every other step, so `make live` runs the same check
    // before it hands over to zig at all.
    const live = b.step("live", "Build the optimised app, then run it against the live socket backend from .settings.json or the HANABI_JOURNAL_* environment (refuses rather than falling back to the mock)");
    const live_check = command(b, &.{ "bash", "scripts/run_live.sh", "--check" }, null);
    const live_run = command(b, &.{ "bash", "scripts/run_live.sh" }, b.getInstallStep());
    live_run.step.dependOn(&live_check.step);
    live.dependOn(&live_run.step);
    // Butterfly on its own: the one already running, or a new one started
    // detached and left running. Every launch above does this for itself,
    // so the step is for looking at the service without a window -- and
    // because it's the launches' own helper, typing it twice can't start
    // a second instance or describe a different settings file.
    const butterfly = b.step("butterfly", "Start Butterfly in the background, or report the one already running (HANABI_BUTTERFLY_LISTEN moves a new one)");
    butterfly.dependOn(&command(b, &.{ "/usr/bin/python3", "scripts/butterfly_launch.py" }, null).step);

    // ---- tests: one executable each, installed under output/tests/ ----------
    var installed = std.StringHashMap(*std.Build.Step).init(b.allocator);
    const tests_build = b.step("tests-build", "Compile every test executable into output/tests/ without running any");
    for (tests) |spec| {
        const exe = makeTest(b, spec, .{
            .opt_flag = opt_flag,
            .tls = if (tls) openssl_prefix else null,
            .werror = werror,
            .sanitize = sanitize,
            .debug_flag = debug_flag,
            .branding_dir = branding_dir,
        });
        const inst = b.addInstallFileWithDir(exe, .{ .custom = "tests" }, spec.name);
        installed.put(spec.name, &inst.step) catch @panic("oom");
        tests_build.dependOn(&inst.step);
        // `zig build test_<name>` builds and runs that one test from the repo
        // root, the way the makefile's `output/tests/test_<name>` target did.
        const one = b.step(spec.name, b.fmt("Build and run output/tests/{s}", .{spec.name}));
        const r = command(b, &.{b.fmt("output/tests/{s}", .{spec.name})}, &inst.step);
        one.dependOn(&r.step);
    }

    // The test executables in one summary line, in order, through the runner the makefile's
    // RUN_TESTS macro became.
    const unit = b.step("unit", "Build and run the unit + e2e + perf test executables, with a pass/fail summary");
    {
        var argv = std.ArrayList([]const u8).empty;
        argv.append(b.allocator, "bash") catch @panic("oom");
        argv.append(b.allocator, "scripts/run_unit_tests.sh") catch @panic("oom");
        for (run_by_default) |n| argv.append(b.allocator, b.fmt("output/tests/{s}", .{n})) catch @panic("oom");
        const r = b.addSystemCommand(argv.items);
        r.setCwd(b.path("."));
        r.has_side_effects = true;
        for (run_by_default) |n| r.step.dependOn(installed.get(n).?);
        // Deliberately NOT the app install. No unit test reads
        // output/hanabi.exe -- they link the sources they test and read
        // resources/ from the tree -- so depending on it made a cold
        // `zig build unit` compile main.cpp, which is the single longest
        // object in the project, before running a test that never opens it.
        unit.dependOn(&r.step);
    }

    // The makefile's two subsets, same runner.
    {
        const e2e = b.step("e2e", "Build and run test_e2e alone, with the summary line");
        const r = command(b, &.{ "bash", "scripts/run_unit_tests.sh", "output/tests/test_e2e" }, installed.get("test_e2e").?);
        e2e.dependOn(&r.step);
        const ue = b.step("unit-e2e", "Every test executable except test_perf");
        var argv = std.ArrayList([]const u8).empty;
        argv.appendSlice(b.allocator, &.{ "bash", "scripts/run_unit_tests.sh" }) catch @panic("oom");
        for (run_by_default) |n| if (!std.mem.eql(u8, n, "test_perf")) argv.append(b.allocator, b.fmt("output/tests/{s}", .{n})) catch @panic("oom");
        const r2 = command(b, argv.items, null);
        for (run_by_default) |n| r2.step.dependOn(installed.get(n).?);
        ue.dependOn(&r2.step);
    }

    // One layer's tests at a time. test-core compiles no socket and no
    // window, test-client adds the API and still draws nothing, and test-ui
    // is everything left -- the tests that name a UI header, which is most
    // of them and is worth knowing rather than rounding away. Together
    // they're unit-e2e, and check_layers.py keeps the lists honest.
    {
        const subsets = [_]struct { name: []const u8, desc: []const u8, names: ?[]const []const u8 }{
            .{ .name = "test-core", .desc = "The core tests alone, linking libhanabi_core.a and nothing else of hanabi's", .names = &core_tests },
            .{ .name = "test-client", .desc = "The client tests alone, linking libhanabi_core.a and libhanabi_client.a", .names = &client_tests },
            .{ .name = "test-ui", .desc = "Every other test executable: the ones whose closure names a UI header", .names = null },
        };
        for (subsets) |subset| {
            var names = std.ArrayList([]const u8).empty;
            if (subset.names) |listed| {
                names.appendSlice(b.allocator, listed) catch @panic("oom");
            } else {
                for (run_by_default) |n| {
                    if (std.mem.eql(u8, n, "test_perf")) continue;
                    if (inList(n, &core_tests) or inList(n, &client_tests)) continue;
                    names.append(b.allocator, n) catch @panic("oom");
                }
            }
            var argv = std.ArrayList([]const u8).empty;
            argv.appendSlice(b.allocator, &.{ "bash", "scripts/run_unit_tests.sh" }) catch @panic("oom");
            for (names.items) |n| argv.append(b.allocator, b.fmt("output/tests/{s}", .{n})) catch @panic("oom");
            const r = command(b, argv.items, null);
            for (names.items) |n| r.step.dependOn(installed.get(n).?);
            b.step(subset.name, subset.desc).dependOn(&r.step);
        }
    }

    // ---- the gates -----------------------------------------------------------
    // Each is a top-level step of its own, AND a member of `test`, which runs
    // them in the makefile's order, one after another (they measure the
    // machine, and two at once would measure each other). The two roles are
    // two Run instances of the same recipe: chaining the top-level steps
    // themselves would make `zig build uitest` run everything before it.
    // A gate needs the checked binary, not merely an installed one. The
    // checker reads the mode build_stamp.cpp stamps in, so `-Dopt=0` (or a
    // dev binary copied over the optimised path by hand) stops the gate with
    // the mode named instead of producing numbers about the wrong program.
    // Sanitized builds are the one deliberate exception: the fuzz and the
    // interactive soak exist to run that binary, and the checker then
    // requires the sanitizers rather than waving through whatever is there.
    const gate_mode: []const u8 = if (sanitize) "sanitized" else "optimized";
    const need_app = &command(b, &.{ "/usr/bin/python3", "scripts/check_build_mode.py", gate_mode, "output/hanabi.exe" }, b.getInstallStep()).step;
    const need_ui = &command(b, &.{ "/usr/bin/python3", "scripts/check_build_mode.py", gate_mode, "output/hanabi_uitest.exe" }, uitest_build).step;
    const R = Recipe;
    const gates = [_]R{
        .{ .name = "uitest", .desc = "Run the scripted-UI suite (tests/ui/*.e2e) against output/hanabi_uitest.exe", .cmds = &.{&.{ "bash", "scripts/run_ui_tests.sh" }}, .after = need_ui },
        .{ .name = "uitest-shuffle", .desc = "The scripted-UI suite in a random order (HANABI_UI_SEED=<n> to replay)", .cmds = &.{&.{ "bash", "scripts/run_ui_tests.sh" }}, .after = need_ui, .in_test = false },
        .{ .name = "uitest-alone", .desc = "Every scripted-UI script alone, one harness start each (slow, on purpose)", .cmds = &.{&.{ "bash", "scripts/run_ui_tests_alone.sh" }}, .after = need_ui, .in_test = false },
        .{ .name = "interactive-soak-gate", .desc = "Interactive soak at the measured layout and catalog scale, ASan+UBSan (run scripts/interactive_soak_gate.py, or this step through scripts/build_sanitized.py)", .cmds = &.{&.{ "python3", "scripts/interactive_soak_gate.py", "--no-build" }}, .after = need_ui, .in_test = false },
        .{ .name = "tab-fuzz", .desc = "Randomized tab drag/drop/split/close/reopen sequences against the harness, by seed (docs/SANITIZERS.md; run it sanitized for the full evidence)", .cmds = &.{&.{ "python3", "scripts/tab_fuzz.py", "--seeds", "1..60", "--steps", "28", "--jobs", "8" }}, .after = need_ui },
        .{ .name = "harness-gate", .desc = "The harness's own tests", .cmds = &.{&.{ "bash", "scripts/harness_gate.sh" }}, .after = need_ui },
        .{ .name = "tab-persistence-gate", .desc = "Tabs survive a restart", .cmds = &.{&.{ "bash", "scripts/tab_persistence_gate.sh" }}, .after = need_ui },
        .{ .name = "saved-view-restart-gate", .desc = "A saved view survives a restart (two processes, one settings file)", .cmds = &.{&.{ "bash", "scripts/saved_view_restart.sh" }}, .after = need_ui },
        .{ .name = "plugin-store-gate", .desc = "The plugin store end to end in real windows: add the reference store, search, consent, mount all three placements, restart, then sync into a fresh home (opens windows)", .cmds = &.{&.{ "python3", "scripts/plugin_store_proof.py" }}, .after = need_ui },
        .{ .name = "web-panels-gate", .desc = "Configured pages as panels in real windows: two sidebar rows and another copy in a split against a loopback server, one login across the tabs, then the same home again (opens windows)", .cmds = &.{&.{ "python3", "scripts/web_panels_proof.py" }}, .after = need_ui, .in_test = false },
        .{ .name = "chat-providers-gate", .desc = "Native provider chats in real windows: two chats from the section heading against a loopback completions server, one in a split with zero web views, then the same home again with no request on restore (opens windows)", .cmds = &.{&.{ "python3", "scripts/chat_providers_proof.py" }}, .after = need_ui, .in_test = false },
        .{ .name = "delivery-states-gate", .desc = "Optimistic sends in a real window against a loopback HTTP server: a steer the server commits before dropping the connection stands as not sent with its retry, a held steer says it is sending, and the retry carries the same idempotency key so each message lands exactly once (opens a window)", .cmds = &.{&.{ "python3", "scripts/delivery_states_proof.py" }}, .after = need_ui, .in_test = false },
        .{ .name = "butterfly-gate", .desc = "Butterfly end to end in real windows: two daemon subprocesses and a studio service in a split beside a local one, keys the client never holds, then the Connect Service sheet from no services at all (opens windows)", .cmds = &.{&.{ "python3", "scripts/butterfly_proof.py" }}, .after = need_ui, .in_test = false },
        .{ .name = "pane-identity-gate", .desc = "Every pane keeps its own conversation in a real window: an imported Multiplex in the unfocused split, a provider chat clicked in the sidebar, then the tab beside it closed (opens a window)", .cmds = &.{&.{ "python3", "scripts/pane_identity_gate.py" }}, .after = need_ui },
        .{ .name = "pane-zoom-restart-gate", .desc = "Pane zoom survives a restart (two processes, one layout and one settings file)", .cmds = &.{&.{ "bash", "scripts/pane_zoom_restart.sh" }}, .after = need_ui },
        .{ .name = "verify-vendor-patches", .desc = "Prove each vendor proof patch is absent from the pin and applies to it", .cmds = &.{&.{ "python3", "scripts/verify_vendor_patches.py" }}, .after = null },
        .{ .name = "chime-gate", .desc = "Run-finished cue", .cmds = &.{&.{ "bash", "scripts/chime_gate.sh" }}, .after = need_app },
        .{ .name = "ask-contrast-gate", .desc = "Ask-card contrast", .cmds = &.{&.{ "/usr/bin/python3", "scripts/ask_contrast_gate.py" }}, .after = null },
        .{ .name = "measure-launch", .desc = "Launch/RSS perf gate", .cmds = &.{&.{ "bash", "scripts/measure_launch.sh" }}, .after = need_app },
        .{ .name = "launch-big-catalog-gate", .desc = "Launch at the iss-xxxx shape: 9000-session catalog + 9 restored tabs", .cmds = &.{&.{ "bash", "scripts/launch_big_catalog_gate.sh" }}, .after = need_app },
        .{ .name = "perf-transcript-slope", .desc = "Transcript slope gate", .cmds = &.{&.{ "bash", "scripts/perf_transcript_slope.sh" }}, .after = need_app },
        .{ .name = "perf-text-gate", .desc = "Text measurement gate", .cmds = &.{&.{ "bash", "scripts/perf_text_gate.sh" }}, .after = need_app },
        .{ .name = "find-gate", .desc = "Find level gate", .cmds = &.{&.{ "bash", "scripts/find_gate.sh" }}, .after = need_app },
        .{ .name = "soak-gate", .desc = "Soak gate", .cmds = &.{&.{ "bash", "scripts/soak_gate.sh" }}, .after = need_app },
        .{ .name = "stress-resize-gate", .desc = "Stress-resize gate", .cmds = &.{&.{ "bash", "scripts/stress_resize_gate.sh" }}, .after = need_app },
        .{ .name = "pointer-gate", .desc = "After a native window resize the pointer the UI hit-tests is the pointer the paint is under (opens a window)", .cmds = &.{&.{ "bash", "scripts/pointer_gate.sh" }}, .after = need_app },
        .{ .name = "resize-drive-gate", .desc = "A live window resize through AppKit's tracking loop paints every size and settles (opens a window; selftest, then the gate)", .cmds = &.{ &.{ "bash", "scripts/resize_drive_gate.sh", "--selftest" }, &.{ "bash", "scripts/resize_drive_gate.sh" } }, .after = need_app },
        .{ .name = "windowed-smoke-gate", .desc = "The real window runs with lava moving, zooms and unzooms, folds the sidebar, takes a corner drag, receives files from another process, moves tabs around splits and a Multiplex and drags the window by its titlebar with the real cursor, and scrolls up through a very tall turn in a split with the presented pixels read back, with presented drawables counted and zero assertions (opens windows)", .cmds = &.{&.{ "bash", "scripts/windowed_smoke_gate.sh" }}, .after = need_ui },
        .{ .name = "viewport-bound-gate", .desc = "Per-frame transcript layout work is bounded by the viewport, not the thread: same stimulus at ~575 / 5,736 / 57,345 messages, worst-frame counts must match (opens a window; selftest, then the gate)", .cmds = &.{ &.{ "bash", "scripts/viewport_bound_gate.sh", "--selftest" }, &.{ "bash", "scripts/viewport_bound_gate.sh" } }, .after = need_ui },
        .{ .name = "latency-delay-sweep", .desc = "Latency instrument controls", .cmds = &.{&.{ "bash", "scripts/latency_delay_sweep.sh" }}, .after = need_ui },
        .{ .name = "alloc-gate", .desc = "Allocation gate", .cmds = &.{&.{ "bash", "scripts/alloc_gate.sh" }}, .after = need_app },
        .{ .name = "idle-gate", .desc = "Idle gate", .cmds = &.{&.{ "bash", "scripts/idle_gate.sh" }}, .after = need_app },
        .{ .name = "faces-idle-gate", .desc = "Faces idle gate: the faces icon set must not wake the frame loop (iss-xxxx)", .cmds = &.{&.{ "bash", "scripts/faces_idle_gate.sh" }}, .after = need_app },
        .{ .name = "thinking-idle-gate", .desc = "Thinking idle gate: a thinking turn must not hold the frame loop (iss-xxxx)", .cmds = &.{&.{ "bash", "scripts/thinking_idle_gate.sh" }}, .after = need_app },
        .{ .name = "scaling-gate", .desc = "Scaling gate", .cmds = &.{&.{ "bash", "scripts/scaling_gate.sh" }}, .after = need_app },
        .{ .name = "memory-scaling-gate", .desc = "Memory scaling gate", .cmds = &.{&.{ "bash", "scripts/memory_scaling_gate.sh" }}, .after = need_app },
        .{ .name = "ram-gate", .desc = "RAM gate: strict MiB ceilings at the measured nested layout, catalog and search cache, lava (docs/perf/RAM.md)", .cmds = &.{&.{ "python3", "scripts/ram_gate.py" }}, .after = need_ui },
        .{ .name = "scroll-gate", .desc = "Scroll gate", .cmds = &.{&.{ "bash", "scripts/scroll_gate.sh" }}, .after = need_app },
        .{ .name = "three-pane-gate", .desc = "Three-pane gate: three long edit-bearing transcripts scrolling, counted (files-changed folds and allocations a frame)", .cmds = &.{&.{ "bash", "scripts/three_pane_gate.sh" }}, .after = need_app },
        .{ .name = "retire-gate", .desc = "Widget retire gate", .cmds = &.{&.{ "bash", "scripts/retire_gate.sh" }}, .after = need_app },
        .{ .name = "digest-gate", .desc = "Digest gate (selftest, then the gate)", .cmds = &.{ &.{ "bash", "scripts/digest_gate.sh", "--selftest" }, &.{ "bash", "scripts/digest_gate.sh" } }, .after = need_app },
        .{ .name = "home-scan-gate", .desc = "Home scan gate (checker, selftest, gate)", .cmds = &.{ &.{ "/usr/bin/python3", "scripts/check_home_scan.py" }, &.{ "bash", "scripts/home_scan_gate.sh", "--selftest" }, &.{ "bash", "scripts/home_scan_gate.sh" } }, .after = need_app },
        .{ .name = "subagent-index-gate", .desc = "Subagent index gate", .cmds = &.{&.{ "bash", "scripts/subagent_index_gate.sh", "output/hanabi.exe" }}, .after = need_app },
        .{ .name = "sidebar-scan-gate", .desc = "Sidebar scan gate (selftest, then the gate)", .cmds = &.{ &.{ "bash", "scripts/sidebar_scan_gate.sh", "--selftest" }, &.{ "bash", "scripts/sidebar_scan_gate.sh", "output/hanabi.exe" } }, .after = need_app },
        .{ .name = "click-sweep-gate", .desc = "Click sweep: whole-step latency for the reachable controls at measured mock scale (planted post-frame and keystroke-count known-bads, then three runs)", .cmds = &.{ &.{ "python3", "scripts/click_sweep_gate.py", "--selftest" }, &.{ "python3", "scripts/click_sweep_gate.py", "--runs", "3" } }, .after = need_ui },
        .{ .name = "bounds-gate", .desc = "Bounds gate", .cmds = &.{&.{ "bash", "scripts/bounds_gate.sh" }}, .after = need_app },
        .{ .name = "validate-screenshots-fast", .desc = "The 10-scene screenshot subset", .cmds = &.{&.{ "bash", "scripts/validate_screenshots.sh", "--fast" }}, .after = need_app },
        .{ .name = "events-gate", .desc = "Events gate", .cmds = &.{&.{ "bash", "scripts/events_gate.sh" }}, .after = need_app },
        .{ .name = "atlas-gate", .desc = "Font atlas gate", .cmds = &.{&.{ "bash", "scripts/atlas_gate.sh" }}, .after = need_app },
        .{ .name = "chrome-gate", .desc = "Composer chrome gate", .cmds = &.{&.{ "bash", "scripts/composer_chrome_gate.sh" }}, .after = need_app },
        // Not in `test`:
        .{ .name = "validate-screenshots", .desc = "Capture every baselined scene and compare against docs/screenshots/baselines", .cmds = &.{&.{ "bash", "scripts/validate_screenshots.sh" }}, .after = need_app, .in_test = false },
        .{ .name = "update-baselines", .desc = "Recapture baselines (SHOT_FILTER=<regex> to narrow); review the PNGs before committing", .cmds = &.{&.{ "bash", "scripts/validate_screenshots.sh", "--update" }}, .after = need_app, .in_test = false },
        .{ .name = "test-screenshot-determinism", .desc = "Capture 01_home_dark twice and require byte-identical output", .cmds = &.{&.{ "bash", "scripts/validate_screenshots.sh", "--determinism" }}, .after = need_app, .in_test = false },
        .{ .name = "screens", .desc = "Capture every scene into output/screenshots/current", .cmds = &.{&.{ "bash", "scripts/screens.sh" }}, .after = need_app, .in_test = false },
        .{ .name = "gate-audit", .desc = "Gate audit (DEFECT=<n> through the environment)", .cmds = &.{&.{ "/usr/bin/python3", "scripts/gate_audit.py" }}, .after = need_app, .in_test = false },
        .{ .name = "soak", .desc = "Long soak (HANABI_SOAK_LONG_FRAMES / _ARMS / _JOBS through the environment)", .cmds = &.{&.{ "bash", "scripts/soak.sh" }}, .after = need_app, .in_test = false },
        .{ .name = "soak-report", .desc = "Soak report into output/soak-report.txt, diffed against docs/perf/soak-baseline.txt", .cmds = &.{&.{ "bash", "scripts/soak_report.sh" }}, .after = need_app, .in_test = false },
        .{ .name = "soak-baseline", .desc = "Rewrite docs/perf/soak-baseline.txt from a soak run", .cmds = &.{&.{ "bash", "scripts/soak_report.sh", "--baseline" }}, .after = need_app, .in_test = false },
        .{ .name = "stress", .desc = "Stress scenario (SCENARIO/FRAMES/EVERY/SESSIONS/UNTIL through the environment)", .cmds = &.{&.{ "bash", "scripts/stress.sh" }}, .after = need_app, .in_test = false },
        .{ .name = "stress-break", .desc = "The stress scenario at breaking defaults", .cmds = &.{&.{ "bash", "scripts/stress.sh", "--break" }}, .after = need_app, .in_test = false },
        .{ .name = "mock-server", .desc = "Run tools/mock_server (MOCK_PORT through the environment, default 8787)", .cmds = &.{&.{ "bash", "scripts/mock_server.sh" }}, .after = null, .in_test = false },
        .{ .name = "install-hooks", .desc = "Install the pre-push hook (runs `zig build gate` on push)", .cmds = &.{&.{ "bash", "scripts/install_hooks.sh" }}, .after = null, .in_test = false },
        .{ .name = "count", .desc = "Line counts of the tracked sources", .cmds = &.{&.{ "bash", "scripts/count.sh" }}, .after = null, .in_test = false },
    };
    for (gates) |g| _ = gateStep(b, g);

    // The local round-trip, test_real and friends want a test executable.
    const catalog_bench = b.step("bench-catalog", "Measured-shape catalog walk, head walk, and changed row");
    catalog_bench.dependOn(&command(b, &.{ "bash", "scripts/bench_catalog.sh" }, installed.get("bench_catalog").?).step);
    const journal_local_recipe = R{ .name = "test-journal-local", .desc = "Round-trip against the local mock journal server (test_journal_local)", .cmds = &.{&.{ "bash", "scripts/test_journal_local.sh" }}, .after = installed.get("test_journal_local").? };
    _ = gateStep(b, journal_local_recipe);
    // The latency sweep drives output/hanabi_uitest.exe through the UI
    // runner, but this step used to depend only on test_latency -- so it
    // measured whatever harness happened to be sitting in output/, stale or
    // unoptimised, without building one. It waits for the checked harness
    // now, and for the test beside it.
    const latency_ready = command(b, &.{ "/usr/bin/python3", "scripts/check_build_mode.py", gate_mode, "output/hanabi_uitest.exe" }, uitest_build);
    latency_ready.step.dependOn(installed.get("test_latency").?);
    _ = gateStep(b, .{ .name = "latency-gate", .desc = "test_latency, then the latency sweep against the checked harness", .cmds = &.{ &.{"output/tests/test_latency"}, &.{ "bash", "scripts/latency_delay_sweep.sh" } }, .after = &latency_ready.step, .in_test = false });
    _ = gateStep(b, .{ .name = "test-real", .desc = "Read-only smoke against the real backend (needs -Dtls=true and .env)", .cmds = &.{&.{"output/tests/test_real"}}, .after = installed.get("test_real").?, .in_test = false });
    _ = gateStep(b, .{ .name = "test-journal-real", .desc = "Live journal round-trip (needs .env)", .cmds = &.{&.{ "bash", "scripts/run_with_env.sh", "output/tests/test_journal_real" }}, .after = installed.get("test_journal_real").?, .in_test = false });

    // The branding checker compares against the generated directory, so the
    // runner is handed it as an argument (which also makes it depend on the
    // generator). Two instances again: the step, and the chain's tail.
    const source_checks = b.step("source-checks", "Branding, vocabulary, gap references and the other source checkers");
    {
        const sc = command(b, &.{ "bash", "scripts/source_checks.sh", "--branding-dir" }, null);
        sc.addDirectoryArg(branding_dir);
        source_checks.dependOn(&sc.step);
    }

    // `zig build test`: the makefile's `test`, same members, same order, each
    // waiting for the one before it.
    const test_step = b.step("test", "Everything `make test` ran: unit+e2e+perf, the local round-trip, the UI suite, every gate, the fast screenshots, source checks -- in order");
    {
        var prev: *std.Build.Step = unit;
        prev = chainRecipe(b, journal_local_recipe, prev);
        for (gates) |g| {
            if (!g.in_test) continue;
            prev = chainRecipe(b, g, prev);
        }
        const sc = command(b, &.{ "bash", "scripts/source_checks.sh", "--branding-dir" }, prev);
        sc.addDirectoryArg(branding_dir);
        test_step.dependOn(&sc.step);
    }

    // `perf`: the perf micro-benchmark and the four perf gates, in order.
    const perf = b.step("perf", "test_perf, then the launch, slope, text and find gates");
    {
        const perf_run = command(b, &.{"output/tests/test_perf"}, installed.get("test_perf").?);
        perf_run.step.dependOn(need_app);
        var prev: *std.Build.Step = &perf_run.step;
        for (gates) |g| {
            for ([_][]const u8{ "measure-launch", "perf-transcript-slope", "perf-text-gate", "find-gate" }) |want| {
                if (std.mem.eql(u8, g.name, want)) prev = chainRecipe(b, g, prev);
            }
        }
        perf.dependOn(prev);
    }

    // `gate`: test, then the full screenshot suite.
    const full_gate = b.step("gate", "`test` and then `validate-screenshots`");
    {
        var prev: *std.Build.Step = test_step;
        for (gates) |g| if (std.mem.eql(u8, g.name, "validate-screenshots")) {
            prev = chainRecipe(b, g, prev);
        };
        full_gate.dependOn(prev);
    }

    // ---- the .app bundle -----------------------------------------------------
    const bundle = b.step("bundle", b.fmt("Package output/{s}.app from the installed binary, resources and Info.plist", .{appName(b)}));
    const pack = b.addSystemCommand(&.{ "bash", "scripts/package_macos_app.sh", b.fmt("output/{s}.app", .{appName(b)}), "output/hanabi.exe", "output/resources" });
    pack.addFileArg(info_plist);
    pack.addArg(appVersion(b));
    pack.addFileArg(b.path("scripts/butterfly.py"));
    pack.setCwd(b.path("."));
    pack.has_side_effects = true;
    pack.step.dependOn(b.getInstallStep());
    bundle.dependOn(&pack.step);
    const app_step = b.step("app", "The bundle, with TLS required (use -Dtls=true; refuses without OpenSSL)");
    if (!tls) {
        const refuse = b.addFail("`zig build app` needs OpenSSL (brew install openssl@3) and -Dtls=true");
        app_step.dependOn(&refuse.step);
    } else app_step.dependOn(bundle);
    for ([_][2][]const u8{
        .{ "verify-app", "verify" },  .{ "register-app", "register" }, .{ "unregister-app", "unregister" },
        .{ "install-app", "install" }, .{ "uninstall-app", "uninstall" },
    }) |pair| {
        const st = b.step(pair[0], b.fmt("scripts/manage_macos_app.sh {s} on the bundle", .{pair[1]}));
        const script: []const u8 = if (std.mem.eql(u8, pair[1], "verify")) "scripts/verify_macos_app.sh" else "scripts/manage_macos_app.sh";
        const c = b.addSystemCommand(&.{ "bash", script });
        if (!std.mem.eql(u8, pair[1], "verify")) c.addArg(pair[1]);
        c.addArg(b.fmt("output/{s}.app", .{appName(b)}));
        if (!std.mem.eql(u8, pair[1], "verify")) c.addArg(b.graph.environ_map.get("APP_INSTALL_DIR") orelse b.fmt("{s}/Applications/{s}.app", .{ b.graph.environ_map.get("HOME") orelse "~", appName(b) }));
        c.addFileArg(info_plist);
        c.setCwd(b.path("."));
        c.has_side_effects = true;
        if (std.mem.eql(u8, pair[1], "unregister") or std.mem.eql(u8, pair[1], "uninstall")) {
            c.step.dependOn(&brand.step);
        } else c.step.dependOn(app_step);
        st.dependOn(&c.step);
    }

    const launch_app = b.step("launch-app", "register-app, then `open -na` the bundle");
    const open_cmd = command(b, &.{ "open", "-na", b.fmt("output/{s}.app", .{appName(b)}) }, null);
    if (b.top_level_steps.get("register-app")) |reg| open_cmd.step.dependOn(&reg.step);
    launch_app.dependOn(&open_cmd.step);

}

const AppOpts = struct {
    name: []const u8,
    opt_flag: []const u8,
    tls: ?[]const u8,
    e2e: bool,
    werror: bool,
    sanitize: bool,
    debug_flag: []const u8,
    branding_dir: std.Build.LazyPath,
    stamp_define: []const u8,
};

// The compiler. Apple's clang++ from the active Xcode toolchain, the same
// binary the makefile called, driving the same flags -- so the objects, the
// libc++ and the deployment target are the ones every baseline was captured
// against. (zig's own clang -- Homebrew clang 21 with a static libc++ -- was
// tried first: it built and passed 72/72 + 315/315, and moved 31 of 164
// screenshot baselines: centred text a subpixel, and the minimap's mark
// colours outright. A compiler swap is not an explained pixel change, so it
// is not the compiler.) Each object is its own node with a depfile, so a
// header edit rebuilds exactly the objects that include it.
const cxx = "clang++";

// One spelling, used at compile and link for every target, because half a
// sanitized program is worse than none: an uninstrumented object can walk
// straight through the redzone an instrumented one is watching, and the
// report then blames whoever touches the wreckage next.
// -fno-sanitize-recover=all makes the first undefined behaviour the last
// thing the process does. UBSan's default is to print and carry on, which in
// a harness run means a PASS line under a real fault -- the exact shape of
// evidence this build exists to stop producing.
const sanitize_flags = [_][]const u8{
    "-fsanitize=address,undefined",
    "-fno-sanitize-recover=all",
    "-fsanitize-address-use-after-scope",
    "-fno-omit-frame-pointer",
};

fn appFlags(b: *std.Build, opts: AppOpts) []const []const u8 {
    var f = std.ArrayList([]const u8).empty;
    f.append(b.allocator, cxx_std) catch @panic("oom");
    f.appendSlice(b.allocator, &.{ opts.debug_flag, opts.opt_flag, "-pipe", "-fno-common" }) catch @panic("oom");
    f.appendSlice(b.allocator, &app_warnings) catch @panic("oom");
    f.appendSlice(b.allocator, &.{ "-include", b.pathFromRoot("src/build_config.h") }) catch @panic("oom");
    if (opts.werror) f.append(b.allocator, "-Werror") catch @panic("oom");
    if (opts.sanitize) f.appendSlice(b.allocator, &sanitize_flags) catch @panic("oom");
    if (opts.tls) |prefix| f.appendSlice(b.allocator, &.{ "-DHANABI_ENABLE_TLS", b.fmt("-I{s}/include", .{prefix}) }) catch @panic("oom");
    return f.items;
}

fn appIncludes(b: *std.Build) []const []const u8 {
    return b.dupeStrings(&.{ "-isystem", b.pathFromRoot("vendor"), "-isystem", b.pathFromRoot("vendor/afterhours/vendor") });
}

fn appLinkFlags(b: *std.Build, tls: ?[]const u8, sanitize: bool) []const []const u8 {
    var f = std.ArrayList([]const u8).empty;
    if (sanitize) f.appendSlice(b.allocator, &sanitize_flags) catch @panic("oom");
    f.appendSlice(b.allocator, &.{ "-L", b.pathFromRoot(".") }) catch @panic("oom");
    for (frameworks) |fw| f.appendSlice(b.allocator, &.{ "-framework", fw }) catch @panic("oom");
    if (tls) |prefix| f.appendSlice(b.allocator, &.{ b.fmt("-L{s}/lib", .{prefix}), "-lssl", "-lcrypto", "-framework", "Security" }) catch @panic("oom");
    return f.items;
}

const Lang = enum { by_extension, objcpp_arc };

// Set in build() before any target is made: the submodule pin check every
// compile waits for, or null when this build said -Dallow-vendor-mismatch.
var pin_check: ?*std.Build.Step = null;

// Objects already asked for, by the exact command that makes them. The 196
// tests share their API sources heavily -- journal_client.cpp is in 14 of
// them -- and asking zig for each one separately gave it 60 duplicate nodes
// that could only ever be cache hits. Zig still had to prove each hit, by
// opening every header in that node's depfile, and the duplicates contended
// for the same cache manifest while doing it. One node per command, shared
// by every executable that links it, is what the graph meant all along.
// There is one branding directory in a build, so it is not part of the key.
var objects_by_command: ?std.StringHashMap(std.Build.LazyPath) = null;
// The same idea for precompiled preludes, one per flag set.
const Prelude = struct { pch: std.Build.LazyPath, depfile: std.Build.LazyPath };
var preludes_by_command: ?std.StringHashMap(Prelude) = null;

fn commandKey(b: *std.Build, parts: []const []const u8, flags: []const []const u8, includes: []const []const u8) []const u8 {
    var key = std.ArrayList(u8).empty;
    for (parts) |f| {
        key.appendSlice(b.allocator, f) catch @panic("oom");
        key.append(b.allocator, 0) catch @panic("oom");
    }
    for (flags) |f| {
        key.appendSlice(b.allocator, f) catch @panic("oom");
        key.append(b.allocator, 0) catch @panic("oom");
    }
    for (includes) |f| {
        key.appendSlice(b.allocator, f) catch @panic("oom");
        key.append(b.allocator, 0) catch @panic("oom");
    }
    return key.items;
}

// A prelude header, precompiled once for a flag set.
//
// Splitting the systems up would otherwise have bought parallelism by paying
// the shared floor ten times: the prelude alone is about seven seconds of
// frontend, and most of that isn't parsing, it's instantiating templates the
// headers call from inline functions. -fpch-instantiate-templates matters
// here for exactly that reason -- without it the precompiled header saves the
// parse and hands every unit the instantiations back, which measured at
// roughly half the win.
//
// A prelude per flag set, because clang won't take one built under different
// optimisation or a different define, and shouldn't: the scripted twin's
// renderer really is different code. The depfile is the usual one, so editing
// a header the prelude reaches rebuilds the prelude and then its users --
// which is what those users would have done anyway, since every one of them
// already includes all of it. That last part is the rule that keeps this
// honest, and system_prelude.h says it too: nothing goes in there that a
// system doesn't already read.
fn precompiledPrelude(b: *std.Build, header: []const u8, flags: []const []const u8, includes: []const []const u8, branding_dir: std.Build.LazyPath) Prelude {
    if (preludes_by_command == null) preludes_by_command = std.StringHashMap(Prelude).init(b.allocator);
    const key = commandKey(b, &.{ "prelude", header }, flags, includes);
    if (preludes_by_command.?.get(key)) |pch| return pch;

    const r = b.addSystemCommand(&.{"/usr/bin/python3"});
    r.addFileArg(b.path("scripts/compile_object.py"));
    r.addArg(cxx);
    r.setName(b.fmt("clang++ {s} (precompiled)", .{header}));
    r.setCwd(b.path("."));
    if (pin_check) |pin| r.step.dependOn(pin);
    r.addArgs(&.{ "-x", "c++-header" });
    r.addArgs(flags);
    r.addArg("-fpch-instantiate-templates");
    r.addArgs(includes);
    r.addArg("-I");
    r.addDirectoryArg(branding_dir);
    r.addArg("-c");
    r.addFileArg(b.path(header));
    r.addArg("-o");
    const stem = std.fs.path.stem(std.fs.path.basename(header));
    const pch = r.addOutputFileArg(b.fmt("{s}.h.gch", .{stem}));
    r.addArgs(&.{ "-MD", "-MF" });
    const depfile = r.addDepFileOutputArg(b.fmt("{s}.d", .{stem}));
    const prelude = Prelude{ .pch = pch, .depfile = depfile };
    preludes_by_command.?.put(b.dupe(key), prelude) catch @panic("oom");
    return prelude;
}

// Which prelude a source starts from, if any.
//
// The systems and main.cpp take the system prelude. The scripted commands
// only count in the build that has them -- the shipping unit is empty, and
// precompiling a UI layer into an empty file would be the joke this whole
// change is trying not to tell.
//
// The other three lists are the units that had no prelude at all and were
// paying for vendored headers one at a time: preload, the UI registration
// and the font system parsed Sokol and the UI layer each, and nine units
// parsed nlohmann/json, three of them cpp-httplib and OpenSSL behind it as
// well. They're separate preludes rather than one bigger one because the
// coupling is the cost -- each header says what its users already hold in
// common, and nothing of hanabi's that moves weekly is in any of them.
// The Objective-C++ files get none of this: clang won't take a C++
// precompiled header into an Objective-C++ translation, and the one that
// would benefit (pointer_probe.mm) isn't worth a second dialect's prelude.
const library_prelude_sources = [_][]const u8{ "src/preload.cpp", "src/ui_context.cpp", "src/ui/font_system.cpp" };
const api_prelude_sources = [_][]const u8{
    "src/api/auth.cpp", "src/api/backend_endpoints.cpp", "src/api/butterfly_client.cpp", "src/api/chat_providers.cpp", "src/api/config.cpp",
    "src/api/disk_cache.cpp", "src/api/token_store.cpp", "src/settings.cpp",
    "src/api/mock_client.cpp",
};
const http_prelude_sources = [_][]const u8{ "src/api/journal_auth.cpp", "src/api/journal_client.cpp", "src/api/http_client.cpp" };

fn preludeFor(src: []const u8, e2e: bool) ?[]const u8 {
    if (std.mem.eql(u8, src, "src/main.cpp")) return "src/ecs/system_prelude.h";
    if (std.mem.eql(u8, src, "src/ecs/e2e_unit.cpp"))
        return if (e2e) "src/ecs/system_prelude.h" else null;
    // The main pane's units share a header big enough to be their floor.
    if (std.mem.startsWith(u8, src, "src/ecs/main_pane_") and std.mem.endsWith(u8, src, "_unit.cpp"))
        return "src/ecs/main_pane_prelude.h";
    if (std.mem.startsWith(u8, src, "src/ecs/") and std.mem.endsWith(u8, src, "_unit.cpp"))
        return "src/ecs/system_prelude.h";
    for (library_prelude_sources) |s| if (std.mem.eql(u8, s, src)) return "src/library_prelude.h";
    for (http_prelude_sources) |s| if (std.mem.eql(u8, s, src)) return "src/api/http_prelude.h";
    for (api_prelude_sources) |s| if (std.mem.eql(u8, s, src)) return "src/api/api_prelude.h";
    return null;
}

// One object: `clang++ <flags> <includes> -I<branding> -c <src> -o <obj> -MD
// -MF <dep>`, run through scripts/compile_object.py so the depfile keeps the
// headers this project owns and drops the macOS SDK's. The source, the
// branding directory and every header the depfile names are the node's
// inputs; a change to any of them recompiles this object and nothing else.
// Stderr (a warning under -Dwerror=false) is shown even when the compile
// succeeds -- zig prints a Run step's stderr regardless of its result, and
// the wrapper inherits it rather than buffering it -- which is the property
// the built-in C compile step lacks.
fn compileObject(b: *std.Build, src: []const u8, flags: []const []const u8, includes: []const []const u8, branding_dir: std.Build.LazyPath, lang: Lang, prelude: ?Prelude) std.Build.LazyPath {
    if (objects_by_command == null) objects_by_command = std.StringHashMap(std.Build.LazyPath).init(b.allocator);
    // The prelude adds nothing to the key beyond its presence: it's built
    // from these same flags and includes, and it's a file input below, so a
    // changed prelude recompiles this object without the key knowing why.
    const key = commandKey(b, &.{ src, @tagName(lang), if (prelude != null) "prelude" else "plain" }, flags, includes);
    if (objects_by_command.?.get(key)) |obj| return obj;

    const r = b.addSystemCommand(&.{"/usr/bin/python3"});
    // The wrapper is a file input: editing it changes what a compile means,
    // so it has to change the compile's cache key too.
    r.addFileArg(b.path("scripts/compile_object.py"));
    if (prelude) |p| {
        r.addArg("--pch-depfile");
        r.addFileArg(p.depfile);
    }
    r.addArg(cxx);
    r.setName(b.fmt("clang++ {s}", .{src}));
    r.setCwd(b.path("."));
    if (pin_check) |pin| r.step.dependOn(pin);
    if (lang == .objcpp_arc) r.addArgs(&.{ "-ObjC++", "-fobjc-arc" });
    r.addArgs(flags);
    r.addArgs(includes);
    r.addArg("-I");
    r.addDirectoryArg(branding_dir);
    if (prelude) |pch| {
        r.addArg("-include-pch");
        r.addFileArg(pch.pch);
    }
    r.addArg("-c");
    r.addFileArg(b.path(src));
    r.addArg("-o");
    const stem = std.fs.path.stem(std.fs.path.basename(src));
    const obj = r.addOutputFileArg(b.fmt("{s}.o", .{stem}));
    r.addArgs(&.{ "-MD", "-MF" });
    _ = r.addDepFileOutputArg(b.fmt("{s}.d", .{stem}));
    objects_by_command.?.put(b.dupe(key), obj) catch @panic("oom");
    return obj;
}

// One link: the objects and archives are file inputs, the executable the
// output.
//
// `forced` archives go in whole. A macOS linker drops an archive member
// nothing references yet, and the app has members that exist for their
// side effects -- the scripted commands, an Objective-C category, a
// registration a header declares and main only reaches through a factory.
// Dropping one wouldn't fail the link; it would give a window that's
// quietly missing something, which is the exact shape of breakage this
// project keeps refusing. So the app forces all three libraries and gets
// exactly the objects it linked before they were libraries, and a test
// takes them the ordinary way, where the linker pulling only what the
// test references is the point.
fn linkExecutable(b: *std.Build, name: []const u8, objects: []const std.Build.LazyPath, forced: []const std.Build.LazyPath, archives: []const std.Build.LazyPath, link_flags: []const []const u8) std.Build.LazyPath {
    const r = b.addSystemCommand(&.{cxx});
    r.setName(b.fmt("link {s}", .{name}));
    for (objects) |o| r.addFileArg(o);
    for (forced) |a| r.addPrefixedFileArg("-Wl,-force_load,", a);
    for (archives) |a| r.addFileArg(a);
    r.addArgs(link_flags);
    r.addArg("-o");
    return r.addOutputFileArg(name);
}

// Archives already asked for, by library and the exact flags that made its
// objects. Two hundred tests share one client archive between them, and the
// app and test_real share another, because they compile it the same way.
var archives_by_command: ?std.StringHashMap(std.Build.LazyPath) = null;

// How a library's sources compile: the app's way, with its preludes and the
// e2e define where that define changes the translation, or a test's way,
// with the test prelude and no graphics backend declared.
const LayerOpts = struct {
    flags: []const []const u8,
    includes: []const []const u8,
    branding_dir: std.Build.LazyPath,
    app: ?AppOpts = null,
    test_prelude: ?Prelude = null,
};

fn makeLibrary(b: *std.Build, name: []const u8, sources: []const []const u8, objc_sources: []const []const u8, arc_sources: []const []const u8, opts: LayerOpts) std.Build.LazyPath {
    if (archives_by_command == null) archives_by_command = std.StringHashMap(std.Build.LazyPath).init(b.allocator);
    const mode: []const u8 = if (opts.app) |a| (if (a.e2e) "app-e2e" else "app") else "test";
    const key = commandKey(b, &.{ "library", name, mode }, opts.flags, opts.includes);
    if (archives_by_command.?.get(key)) |a| return a;

    var objects = std.ArrayList(std.Build.LazyPath).empty;
    for ([_][]const []const u8{ sources, objc_sources, arc_sources }, [_]Lang{ .by_extension, .by_extension, .objcpp_arc }) |group, lang| {
        for (group) |src| {
            const obj = if (opts.app) |a|
                compileAppObject(b, src, opts.flags, opts.includes, a, lang)
            else
                compileObject(b, src, opts.flags, opts.includes, opts.branding_dir, lang, if (std.mem.endsWith(u8, src, ".cpp")) opts.test_prelude else null);
            objects.append(b.allocator, obj) catch @panic("oom");
        }
    }
    // The shipping e2e unit is empty on purpose; libtool doesn't need to
    // announce that on every archive.
    const r = b.addSystemCommand(&.{ "/usr/bin/libtool", "-static", "-no_warning_for_no_symbols", "-o" });
    r.setName(b.fmt("archive lib{s}.a", .{name}));
    const archive = r.addOutputFileArg(b.fmt("lib{s}.a", .{name}));
    for (objects.items) |o| r.addFileArg(o);
    archives_by_command.?.put(b.dupe(key), archive) catch @panic("oom");
    return archive;
}

fn coreLibrary(b: *std.Build, opts: LayerOpts) std.Build.LazyPath {
    return makeLibrary(b, "hanabi_core", &core_sources, &.{}, &.{}, opts);
}
fn clientLibrary(b: *std.Build, opts: LayerOpts) std.Build.LazyPath {
    return makeLibrary(b, "hanabi_client", &client_sources, &.{}, &client_arc_sources, opts);
}
fn uiLibrary(b: *std.Build, opts: LayerOpts) std.Build.LazyPath {
    return makeLibrary(b, "hanabi_ui", &ui_sources, &ui_objc_sources, &ui_arc_sources, opts);
}

fn inList(name: []const u8, list: []const []const u8) bool {
    for (list) |n| if (std.mem.eql(u8, n, name)) return true;
    return false;
}
fn isCoreSource(src: []const u8) bool {
    return inList(src, &core_sources);
}
fn isClientSource(src: []const u8) bool {
    return inList(src, &client_sources) or inList(src, &client_arc_sources);
}

// One app object, with the e2e define only where e2e_sources says it changes
// the translation. Everything else is the same command in both binaries, so
// compileObject hands back the same node and the twin links the app's object.
fn compileAppObject(b: *std.Build, src: []const u8, flags: []const []const u8, includes: []const []const u8, opts: AppOpts, lang: Lang) std.Build.LazyPath {
    var own = flags;
    var e2e = false;
    if (opts.e2e) {
        for (e2e_sources) |s| {
            if (std.mem.eql(u8, s, src)) {
                var f = std.ArrayList([]const u8).empty;
                f.appendSlice(b.allocator, flags) catch @panic("oom");
                f.append(b.allocator, "-DAFTER_HOURS_ENABLE_E2E_TESTING") catch @panic("oom");
                own = f.items;
                e2e = true;
            }
        }
    }
    const prelude = if (preludeFor(src, e2e)) |header| precompiledPrelude(b, header, own, includes, opts.branding_dir) else null;
    return compileObject(b, src, own, includes, opts.branding_dir, lang, prelude);
}

const App = struct {
    exe: std.Build.LazyPath,
    core: std.Build.LazyPath,
    client: std.Build.LazyPath,
    ui: std.Build.LazyPath,
};

fn makeApp(b: *std.Build, opts: AppOpts) App {
    const flags = appFlags(b, opts);
    const includes = appIncludes(b);
    const layer = LayerOpts{ .flags = flags, .includes = includes, .branding_dir = opts.branding_dir, .app = opts };
    const core = coreLibrary(b, layer);
    const client = clientLibrary(b, layer);
    const ui = uiLibrary(b, layer);
    var objects = std.ArrayList(std.Build.LazyPath).empty;
    for (app_sources) |src| objects.append(b.allocator, compileAppObject(b, src, flags, includes, opts, .by_extension)) catch @panic("oom");
    {
        var f = std.ArrayList([]const u8).empty;
        f.appendSlice(b.allocator, flags) catch @panic("oom");
        f.append(b.allocator, opts.stamp_define) catch @panic("oom");
        // The mode, in the same small unit and for the same reason: a gate
        // can read what this binary is without running it, and saying so
        // costs one three-line recompile rather than re-keying the tree.
        f.append(b.allocator, b.fmt("-DHANABI_BUILD_OPT_VALUE={s}", .{opts.opt_flag[2..]})) catch @panic("oom");
        f.append(b.allocator, b.fmt("-DHANABI_BUILD_SANITIZE_VALUE={d}", .{@intFromBool(opts.sanitize)})) catch @panic("oom");
        for (app_stamp_source) |src| objects.append(b.allocator, compileObject(b, src, f.items, includes, opts.branding_dir, .by_extension, null)) catch @panic("oom");
    }
    // Core last: the client and the UI both depend on it, and a linker that
    // searched the other way would still be right here only because the
    // archives are forced whole.
    const exe = linkExecutable(b, b.fmt("{s}.exe", .{opts.name}), objects.items, &.{ ui, client, core }, &.{}, appLinkFlags(b, opts.tls, opts.sanitize));
    return .{ .exe = exe, .core = core, .client = client, .ui = ui };
}

const TestOpts = struct {
    opt_flag: []const u8,
    tls: ?[]const u8,
    werror: bool,
    sanitize: bool,
    debug_flag: []const u8,
    branding_dir: std.Build.LazyPath,
};

fn makeTest(b: *std.Build, spec: TestSpec, opts: TestOpts) std.Build.LazyPath {
    // The app's own include paths, because they're the same headers either
    // way. That covers what each side of this needed separately: a test that
    // links an app source (the file-drop bridge links sokol_impl.mm for the
    // real window and view classes) finds the library's vendor directory, and
    // test_real keeps the app's exact command so the graph hands back the
    // app's objects instead of recompiling the API. Tests used to carry -I.
    // for two includes spelled from the repo root; those spellings went, so
    // the directory could too.
    const includes = appIncludes(b);
    var f = std.ArrayList([]const u8).empty;
    var link = std.ArrayList([]const u8).empty;
    // Unit/perf tests link no graphics backend. The library's config.h
    // defaults an undeclared backend to raylib now (cc889090), so the
    // backend-less shape these tests always had has to be said out loud.
    switch (spec.kind) {
        .unit => {
            f.appendSlice(b.allocator, &.{ cxx_std, "-g", "-O0", "-DAFTER_HOURS_USE_NONE" }) catch @panic("oom");
            f.appendSlice(b.allocator, &test_warnings) catch @panic("oom");
            if (opts.werror) f.append(b.allocator, "-Werror") catch @panic("oom");
        },
        .perf => {
            f.appendSlice(b.allocator, &.{ cxx_std, "-O2", "-DAFTER_HOURS_USE_NONE" }) catch @panic("oom");
            f.appendSlice(b.allocator, &test_warnings) catch @panic("oom");
            if (opts.werror) f.append(b.allocator, "-Werror") catch @panic("oom");
        },
        .app => {
            // test_real / test_journal_local: the app's own flags, TLS too.
            f.appendSlice(b.allocator, appFlags(b, .{
                .name = spec.name,
                .opt_flag = opts.opt_flag,
                .tls = opts.tls,
                .e2e = false,
                .werror = opts.werror,
                .sanitize = opts.sanitize,
                .debug_flag = opts.debug_flag,
                .branding_dir = opts.branding_dir,
                .stamp_define = "",
            })) catch @panic("oom");
            link.appendSlice(b.allocator, appLinkFlags(b, opts.tls, opts.sanitize)) catch @panic("oom");
        },
    }
    // The app kind already carries them through appFlags/appLinkFlags.
    if (opts.sanitize and spec.kind != .app) {
        f.appendSlice(b.allocator, &sanitize_flags) catch @panic("oom");
        link.appendSlice(b.allocator, &sanitize_flags) catch @panic("oom");
    }
    // ARC is a property of the Objective-C++ file, not of the test that
    // happens to link it. The make rule put -fobjc-arc across a whole link,
    // and clang ignores it entirely on a .cpp -- same predefined macros,
    // same code -- but the build graph can't know that, so disk_cache.cpp and
    // settings.cpp each compiled twice at -O0 depending on whether the test
    // beside them needed a socket. Saying it the way the app says it also
    // lets a test at the app's flags link the app's own ws_socket object.
    // The standard library, precompiled, for the C++ sources of a unit or
    // perf test (tests/test_prelude.h says why it's only that). Not for the
    // app kind: those sources have to stay the app's own commands exactly,
    // or the graph stops handing back the app's objects.
    const test_prelude = if (spec.kind != .app) precompiledPrelude(b, "tests/test_prelude.h", f.items, includes, opts.branding_dir) else null;
    // A test links the libraries below it and compiles only what's its own.
    //
    // The row still names the client sources it needs, because that's the
    // claim check_layers.py reads and it says what the test is about; the
    // graph answers it with libhanabi_client.a, and the linker pulls those
    // members and no others. Core goes into every test for the same reason
    // a test with no sources of hanabi's is still a core test. A UI test
    // that names a native bridge compiles that bridge, rather than linking
    // libhanabi_ui.a: the UI archive at a test's flags would mean compiling
    // every ECS unit with no graphics backend declared, and at the app's
    // flags it would mean a cold `zig build unit` building the whole app
    // before running a menubar test. `zig build ui` is where that archive
    // gets built and checked.
    var objects = std.ArrayList(std.Build.LazyPath).empty;
    var wants_client = inList(spec.name, &client_tests);
    for (spec.srcs) |src| {
        if (isCoreSource(src)) continue;
        if (isClientSource(src)) {
            wants_client = true;
            continue;
        }
        const lang: Lang = if (spec.arc and std.mem.endsWith(u8, src, ".mm")) .objcpp_arc else .by_extension;
        const prelude = if (std.mem.endsWith(u8, src, ".cpp")) test_prelude else null;
        objects.append(b.allocator, compileObject(b, src, f.items, includes, opts.branding_dir, lang, prelude)) catch @panic("oom");
    }
    const layer = LayerOpts{
        .flags = f.items,
        .includes = includes,
        .branding_dir = opts.branding_dir,
        // The app kind compiles its libraries the app's way, so test_real
        // links the app's own client archive instead of a second copy of it.
        .app = if (spec.kind == .app) .{
            .name = spec.name,
            .opt_flag = opts.opt_flag,
            .tls = opts.tls,
            .e2e = false,
            .werror = opts.werror,
            .sanitize = opts.sanitize,
            .debug_flag = opts.debug_flag,
            .branding_dir = opts.branding_dir,
            .stamp_define = "",
        } else null,
        .test_prelude = test_prelude,
    };
    var archives = std.ArrayList(std.Build.LazyPath).empty;
    if (wants_client) archives.append(b.allocator, clientLibrary(b, layer)) catch @panic("oom");
    archives.append(b.allocator, coreLibrary(b, layer)) catch @panic("oom");
    for (spec.frameworks) |fw| link.appendSlice(b.allocator, &.{ "-framework", fw }) catch @panic("oom");
    return linkExecutable(b, spec.name, objects.items, &.{}, archives.items, link.items);
}

// A command run from the repo root that always runs (tests and gates observe
// the machine and the tree; a cached "pass" would be a pass nobody re-earned).
fn command(b: *std.Build, argv: []const []const u8, after: ?*std.Build.Step) *std.Build.Step.Run {
    const r = b.addSystemCommand(argv);
    r.setCwd(b.path("."));
    r.has_side_effects = true;
    if (after) |a| r.step.dependOn(a);
    return r;
}

const Recipe = struct {
    name: []const u8,
    desc: []const u8,
    // One or more commands, run in order from the repo root.
    cmds: []const []const []const u8,
    // What has to be built first (the install, the uitest binary, one test).
    after: ?*std.Build.Step,
    // Whether `zig build test` runs it.
    in_test: bool = true,
};

// The recipe as its own top-level step.
fn gateStep(b: *std.Build, r: Recipe) *std.Build.Step {
    const st = b.step(r.name, r.desc);
    st.dependOn(chainRecipe(b, r, r.after));
    return st;
}

// A fresh instance of the recipe's commands, in order, after `prev`; returns
// the last one so a caller can keep chaining.
fn chainRecipe(b: *std.Build, r: Recipe, prev: ?*std.Build.Step) *std.Build.Step {
    var last: ?*std.Build.Step = prev;
    if (r.after) |a| {
        // Both the build it needs and whatever it is queued behind.
        const first = command(b, r.cmds[0], a);
        if (last) |l| first.step.dependOn(l);
        last = &first.step;
        for (r.cmds[1..]) |argv| last = &command(b, argv, last).step;
        return last.?;
    }
    for (r.cmds) |argv| last = &command(b, argv, last).step;
    return last.?;
}

fn detectOpenSsl(b: *std.Build) ?[]const u8 {
    var code: u8 = 0;
    const out = b.runAllowFail(&.{ "brew", "--prefix", "openssl@3" }, &code, .ignore) catch return null;
    if (code != 0) return null;
    const trimmed = std.mem.trim(u8, out, " \r\n\t");
    if (trimmed.len == 0) return null;
    b.build_root.handle.access(b.graph.io, b.fmt("{s}/include/openssl/ssl.h", .{trimmed}), .{}) catch return null;
    return b.dupe(trimmed);
}

fn gitShortHead(b: *std.Build) []const u8 {
    // "<commit count>-<short hash>", so the corner version moves on every
    // commit instead of sitting at a hand-bumped number for months.
    var code: u8 = 0;
    const out = b.runAllowFail(&.{ "git", "rev-parse", "--short=8", "HEAD" }, &code, .ignore) catch return "unknown";
    if (code != 0) return "unknown";
    const hash = std.mem.trim(u8, out, " \r\n\t");
    var count_code: u8 = 0;
    const count_out = b.runAllowFail(&.{ "git", "rev-list", "--count", "HEAD" }, &count_code, .ignore) catch return b.dupe(hash);
    if (count_code != 0) return b.dupe(hash);
    return b.fmt("{s}-{s}", .{ std.mem.trim(u8, count_out, " \r\n\t"), hash });
}

fn brandingField(b: *std.Build, field: []const u8) []const u8 {
    var code: u8 = 0;
    const out = b.runAllowFail(&.{ "/usr/bin/python3", "scripts/branding.py", "--config", "resources/macos/branding.json", "field", field }, &code, .ignore) catch @panic("branding.py field");
    if (code != 0) @panic("branding.py field failed");
    return b.dupe(std.mem.trim(u8, out, " \r\n\t"));
}

var app_name_override: ?[]const u8 = null;
// Read once per configure. The name is asked for by every bundle-shaped step
// (package, register, verify, open, the bundle's own description) and the
// answer cannot change within one `zig build`: it is the -Dapp-name override
// or a field of resources/macos/branding.json, which is read before any step
// runs. Twelve identical python runs were ~0.9 s of every no-op build.
var app_name_cached: ?[]const u8 = null;
fn appName(b: *std.Build) []const u8 {
    if (app_name_override) |name| return name;
    if (app_name_cached) |name| return name;
    app_name_cached = brandingField(b, "app_name");
    return app_name_cached.?;
}

fn appVersion(b: *std.Build) []const u8 {
    // src/version.h: `inline constexpr const char* kVersion = "0.1.0";`
    const text = b.build_root.handle.readFileAlloc(b.graph.io, "src/version.h", b.allocator, .limited(1 << 16)) catch @panic("read src/version.h");
    const key = "kVersion";
    const at = std.mem.indexOf(u8, text, key) orelse @panic("kVersion not in src/version.h");
    const q1 = std.mem.indexOfPos(u8, text, at, "\"") orelse @panic("kVersion has no string");
    const q2 = std.mem.indexOfPos(u8, text, q1 + 1, "\"") orelse @panic("kVersion has no closing quote");
    return text[q1 + 1 .. q2];
}
