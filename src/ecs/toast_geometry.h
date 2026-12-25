#pragma once

// How big the toast is and where it stands, decided once for the two systems
// that need the answer.
//
// The mount pass runs before the toast draws, and it's the only system that
// can give a native view up when no placement fits. If it measured the bar
// its own way, the two would disagree the first time a held notice wrapped
// differently, so both ask here: the mount pass hands over every native rect
// it is about to stand in the main window, and the toast later hands over
// the rects that survived.

#include <cmath>
#include <vector>

#include "../ui/secondary_surface.h"
#include "ui_imports.h"

namespace ecs {

struct ToastGeometry {
    hanabi::surface::ToastPlacement placement;
    float messageW = 0.0f;
    float messageH = 28.0f;
    float closeW = 28.0f;
    bool copyable = false;
    bool undoable = false;
};

inline ToastGeometry toast_geometry(const AppComponent& app,
                                    const LayoutComponent* layout,
                                    const std::vector<hanabi::surface::Rect>& native) {
    const float sw = hanabi::viewport::width();
    const float sh = hanabi::viewport::height();
    ToastGeometry out;
    out.copyable = app.toastUndoKind == AppComponent::ToastUndo::CopyText;
    out.undoable = !app.toastUndoSessionId.empty();
    const float barW = hanabi::surface::toast_width(
        sw, app.toastMessage.size(), out.undoable || out.copyable);
    // Copy is an action like Undo is, and the bar has to price it. It
    // didn't, so the message took Copy's room as well as its own and
    // both buttons painted past the bar's edge.
    const float actionW = out.undoable || out.copyable ? 76.0f : 0.0f;
    out.messageW = std::max(72.0f, barW - actionW - out.closeW - 28.0f);
    // A held notice wraps, and the bar grows to the lines it needs. The
    // blocked-unsent sentence is 103 characters explaining that a
    // message was never sent and is kept -- the one toast that exists to
    // explain something -- and a capped width with a one-line height
    // clipped it to whatever fit. A toast that fits on one line keeps
    // the 50 it always had, held or not.
    float barH = 50.0f;
    if (app.toastHolds) {
        const auto wrapped = afterhours::ui::measure_text_wrapped(
            app.toastMessage,
            std::max(24.0f, out.messageW - 2.0f * afterhours::ui::kTextInset),
            afterhours::ui::UIComponent::DEFAULT_FONT, theme::type::ROW);
        if (wrapped.line_count > 1) {
            out.messageH = std::ceil(wrapped.height);
            barH = std::max(50.0f, out.messageH + 16.0f);
        }
    }
    const float desiredY = layout == nullptr
        ? sh - barH - 44.0f
        : layout->composer.y - barH - 12.0f;
    const float y =
        std::clamp(desiredY, 12.0f, std::max(12.0f, sh - barH - 12.0f));
    out.placement = hanabi::surface::place_toast(
        sw, sh, {(sw - barW) * 0.5f, y, barW, barH}, native);
    return out;
}

inline std::vector<hanabi::surface::Rect> native_view_rects(const AppComponent& app) {
    std::vector<hanabi::surface::Rect> out;
    for (const AppComponent::NativeViewRect& rect : app.nativeViewRects)
        out.push_back({rect.x, rect.y, rect.w, rect.h});
    return out;
}

}  // namespace ecs
