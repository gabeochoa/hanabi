// Who gets a keystroke, where the caret is, and what the pointer did.
// Small systems that share the focus and pointer state, so they share a
// unit; the accessibility publisher rides along because it reads the same
// finished tree these settle.
//
// The systems themselves still live in their headers, unchanged. This file
// only decides which of them compile together, and hands main.cpp a system
// it can register without reading a line of them. See system_units.h.
#include "system_prelude.h"
#include "system_units.h"

#include "escape_system.h"
#include "pane_zoom_system.h"
#include "arrow_system.h"
#include "activate_system.h"
#include "focus_visible_system.h"
#include "focus_routing_system.h"
#include "text_edit_chords_system.h"
#include "attachment_intake_system.h"
#include "scrollbar_occlusion_system.h"
#include "scroll_snap_system.h"
#include "pointer_state_system.h"
#include "tooltip_system.h"
#include "widget_retire_system.h"
#include "publish_accessibility_system.h"
#include "screen_reader_system.h"
#include "transcript_document_system.h"

namespace ecs {

std::unique_ptr<afterhours::SystemBase> make_escape_system() {
    return std::make_unique<EscapeSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_pane_zoom_system() {
    return std::make_unique<PaneZoomSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_arrow_system() {
    return std::make_unique<ArrowSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_activate_system() {
    return std::make_unique<ActivateSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_focus_visible_system() {
    return std::make_unique<FocusVisibleSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_focus_routing_system() {
    return std::make_unique<FocusRoutingSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_char_backlog_system() {
    return std::make_unique<CharBacklogSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_keyboard_claim_system() {
    return std::make_unique<KeyboardClaimSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_text_edit_chords_system() {
    return std::make_unique<TextEditChordsSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_attachment_intake_system() {
    return std::make_unique<AttachmentIntakeSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_scrollbar_occlusion_reset_system() {
    return std::make_unique<ScrollbarOcclusionResetSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_scrollbar_occlusion_system() {
    return std::make_unique<ScrollbarOcclusionSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_scroll_snap_system() {
    return std::make_unique<ScrollSnapSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_pointer_state_system() {
    return std::make_unique<PointerStateSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_tooltip_system() {
    return std::make_unique<TooltipSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_widget_retire_system() {
    return std::make_unique<WidgetRetireSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_screen_reader_system() {
    return std::make_unique<ScreenReaderSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_transcript_document_system() {
    return std::make_unique<TranscriptDocumentSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_publish_accessibility_system() {
    return std::make_unique<PublishAccessibilitySystem>();
}

std::unique_ptr<afterhours::SystemBase> make_accessibility_action_system() {
    return std::make_unique<AccessibilityActionSystem>();
}

}  // namespace ecs
