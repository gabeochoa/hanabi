#include "preload.h"
#include <branding.h>

#include <afterhours/src/plugins/files.h>
#include <afterhours/src/plugins/ui/theme.h>

#include <cassert>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <vector>

#ifdef __APPLE__
#include <mach-o/dyld.h>
#elif defined(_WIN32)
#include <windows.h>
#endif

#include "input_mapping.h"
#include <afterhours/src/plugins/ui/text_input/component.h>

// The names the library gates its editing features on, asserted rather than
// remembered (afterhours_gaps.md #255): upstream 7208d0c exposes
// has_editing_action so the opt-in can be stated, and the first focused frame
// names whatever resolved to nothing. These four are the ones hanabi ships
// and binds below; the rest of the library's optional set (undo/redo, the
// clipboard verbs, select-by-word) is deliberately not in this enum -- hanabi
// routes those through its own chords (text_edit_chords_system.h) -- and the
// library now says so in the log instead of silently compiling them out.
static_assert(afterhours::text_input::has_editing_action<InputAction>("TextWordLeft"));
static_assert(afterhours::text_input::has_editing_action<InputAction>("TextWordRight"));
static_assert(afterhours::text_input::has_editing_action<InputAction>("TextDeleteWordBack"));
static_assert(afterhours::text_input::has_editing_action<InputAction>("TextDeleteWordForward"));

#include "ui/font_system.h"
#include "ui/focus_visible.h"
#include "ui/theme_config.h"
#include "util/atlas_guard.h"
#include "rl.h"

#include <afterhours/src/core/key_codes.h>

using namespace afterhours;

namespace {

std::filesystem::path get_exe_dir() {
#ifdef __APPLE__
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string buf(size, '\0');
    if (_NSGetExecutablePath(buf.data(), &size) == 0) {
        return std::filesystem::canonical(buf).parent_path();
    }
#elif defined(__linux__)
    return std::filesystem::read_symlink("/proc/self/exe").parent_path();
#elif defined(_WIN32)
    char buf[MAX_PATH];
    GetModuleFileNameA(nullptr, buf, MAX_PATH);
    return std::filesystem::path(buf).parent_path();
#endif
    return std::filesystem::current_path();
}

std::string resolve_resource_root() {
    auto exe_dir = get_exe_dir();

    // 1. Next to the executable (output/resources/)
    auto candidate = exe_dir / "resources";
    if (std::filesystem::is_directory(candidate))
        return candidate.string();

    // 2. macOS .app bundle (Contents/MacOS/../Resources)
    candidate = exe_dir / ".." / "Resources";
    if (std::filesystem::is_directory(candidate))
        return std::filesystem::canonical(candidate).string();

    // 3. Fallback: relative to CWD (current behavior, for dev workflow)
    return "resources";
}

} // namespace

Preload::Preload() {}

Preload& Preload::init(const char* /*title*/) {
    files::init(product_branding::kStorageName, resolve_resource_root());
    afterhours::graphics::set_exit_key(0);

    return *this;
}

Preload& Preload::make_singleton() {
    auto& sophie = EntityHelper::createEntity();
    {
        {
            // The chords themselves live in input_mapping.h, next to the
            // enum they are keyed by: the two only work as a pair, and a unit
            // test asserts the same table this line installs.
            input::add_singleton_components(sophie, hanabi::input::key_mapping());
        }
        {
            window_manager::add_singleton_components(sophie, 200);
        }
        {
            ui::init_ui_plugin<InputAction>();
            // Nothing is focused until the reader, or a surface, claims
            // it. The library otherwise parks focus on the frame's first
            // focusable widget -- New Chat in the brand row -- so a bare
            // Enter meant for a list cursor, a menu or an ask card also
            // presses that button and throws the thread away. With the
            // grab off, focus stays at ROOT; the first Tab takes the first
            // control explicitly, clicks still focus what they land on,
            // and the app's own claims (composer, palette, settings) are
            // unchanged. Arrows weren't moving this focus anyway.
            EntityHelper::get_singleton_cmp_enforce<
                ui::UIContext<InputAction>>()
                .grab_initial_focus = false;
        }
    }

    auto& fontMgr =
        EntityHelper::get_singleton_cmp_enforce<ui::FontManager>();
    hanabi::fonts::preload(fontMgr);

    // From here a zero-width measurement is a FAULT, not a not-ready. Before
    // this line measure_text legitimately returns 0 (no font context,
    // no active face) for the whole of launch, and counting that would drown
    // the signal src/util/atlas_guard.h exists to raise.
    hanabi::atlas::arm();

    // Dark theme setup
    {
        // The library's colours come from hanabi's tokens, and
        // FocusVisibleSystem re-syncs them every frame so a theme change
        // reaches a focused field's edge (ui/theme_config.h).
        hanabi::ui::apply_tokens(ui::imm::ThemeDefaults::get().theme);

        // The library's four tiers are the reference's four chrome steps.
        // font_system.cpp restates them at the selected face's point scale
        // when a family is applied.
        auto& theme = ui::imm::ThemeDefaults::get().theme;
        theme.font_sizing.small = ::theme::type_scale::kCaption;
        theme.font_sizing.medium = ::theme::type_scale::kBody;
        theme.font_sizing.large = ::theme::type_scale::kTitle;
        theme.font_sizing.xl = ::theme::type_scale::kLargeTitle;

        // Focus ring: ONE hairline, flush with the element. The default draws
        // an outline plus `thickness` concentric rounded-line rects, each with
        // the same roundness FRACTION — and radius = min(w,h) * 0.5 * roundness,
        // so every ring out from the element has a larger corner radius than the
        // one inside it. On a 34px-tall rounded field the four rings fan apart
        // at the corners and read as bracket marks hanging off each end
        // (afterhours_gaps.md #46). One ring at offset 0 has nothing to diverge
        // from, and it is the desktop convention anyway.
        theme.focus_ring_thickness = 1.0f;
        theme.focus_ring_offset = 0.0f;

        // Square by default, which is what this app is: 220 widgets pass
        // with_roundness(0.0f) and afterhours defaults to 0.5, half the short
        // side. The default only ever reached a widget that states no
        // roundness of its own — a transparent chip, a bare label — and those
        // are exactly the widgets with no visible shape for a rounded ring to
        // agree with. See ui/focus_visible.h kRingRoundness for why zero also
        // stops the ring's three concentric outlines fanning at the corners.
        // Both frozen parity captures are byte-identical across this change.
        theme.roundness = hanabi::ui::focus_visible::kRingRoundness;
        // afterhours d90db15 (c6345e2) moved its default from a 0.5 fraction
        // to an 8 px corner_radius, and a pixel radius wins over the fraction
        // wherever a widget states neither. hanabi's shape is the square
        // above; every rounded widget here asks for its own corners
        // (theme::layout::ROUNDNESS_*, with_corner_radius), so the theme
        // carries no pixel default either.
        theme.corner_radius.reset();

        // Arrows stay hanabi's. theme.arrows_tab defaults true, which makes
        // process_tabbing treat Up/Down as Tab/Shift+Tab — and hanabi already
        // owns the arrow keys twice over: ArrowSystem walks the sidebar's list
        // cursor with them and text_input walks the caret with them. Left as
        // true, binding Tab above would also have handed afterhours every
        // arrow keystroke in the app, so a caret move would jump focus.
        theme.arrows_tab = false;

        // afterhours keeps this frame's theme and the app's own in separate
        // slots and restores the first from the second at the top of every
        // frame (upstream b6af466), so everything configured above would be
        // gone by frame one without this. See ui/theme_config.h.
        hanabi::ui::publish_app_theme();

        // afterhours_gaps.md #71 — the snap unit is round(4 * window_height /
        // 720) and it quantizes child POSITIONS, not just sizes, so a 32px row
        // pitch becomes 30 at a 949-tall window and drifts 2px per row.
        // skip_grid_snap opts a widget's SIZE out; nothing opts a position out.
        ui::imm::UIStylingDefaults::get().set_grid_snapping(false);
    }

    return *this;
}

Preload::~Preload() {
    if (afterhours::graphics::is_window_ready()) {
        afterhours::graphics::close_window();
    }
}
