// The sheets and cards that sit over the window. None of them is big;
// together they are about one tab bar, which is the size a unit wants to be.
//
// The systems themselves still live in their headers, unchanged. This file
// only decides which of them compile together, and hands main.cpp a system
// it can register without reading a line of them. See system_units.h.
#include "system_prelude.h"
#include "system_units.h"

#include "auth_system.h"
#include "bug_report_system.h"
#include "issue_system.h"
#include "markup_system.h"
#include "capture_helper_system.h"
#include "rename_modal_system.h"
#include "view_editor.h"
#include "navigation_overlay_system.h"
#include "new_thread.h"
#include "toast_system.h"

namespace ecs {

std::unique_ptr<afterhours::SystemBase> make_auth_system() {
    return std::make_unique<AuthSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_bug_report_system() {
    return std::make_unique<BugReportSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_issue_system() {
    return std::make_unique<IssueSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_markup_system() {
    return std::make_unique<MarkupSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_capture_helper_system() {
    return std::make_unique<CaptureHelperSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_rename_modal_system() {
    return std::make_unique<RenameModalSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_view_editor_system() {
    return std::make_unique<ViewEditorSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_new_thread_system() {
    return std::make_unique<NewThreadSystem>();
}

std::unique_ptr<afterhours::SystemBase> make_navigation_overlay_system() {
    return std::make_unique<NavigationOverlaySystem>();
}

std::unique_ptr<afterhours::SystemBase> make_toast_system() {
    return std::make_unique<ToastSystem>();
}

}  // namespace ecs
