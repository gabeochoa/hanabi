#include "../../src/ui/secondary_surface_geometry.h"

#include <cassert>
#include <iostream>

int main() {
    using hanabi::surface::centered;
    using hanabi::surface::top_centered;

    const auto ordinary = centered(1100.0f, 760.0f, 720.0f, 640.0f);
    assert(ordinary.x == 190.0f);
    assert(ordinary.y == 60.0f);
    assert(ordinary.width == 720.0f);
    assert(ordinary.height == 640.0f);

    const auto shortWindow = centered(520.0f, 260.0f, 720.0f, 640.0f);
    assert(shortWindow.x == 24.0f);
    assert(shortWindow.y == 24.0f);
    assert(shortWindow.width == 472.0f);
    assert(shortWindow.height == 212.0f);

    const auto top = top_centered(800.0f, 300.0f, 520.0f, 260.0f);
    assert(top.x == 140.0f);
    assert(top.y == 24.0f);
    assert(top.width == 520.0f);
    assert(top.height == 252.0f);

    assert(hanabi::surface::toast_width(1100.0f, 12, false) == 280.0f);
    assert(hanabi::surface::toast_width(1100.0f, 40, true) == 436.0f);
    assert(hanabi::surface::toast_width(320.0f, 80, true) == 272.0f);

    using hanabi::surface::place_toast;
    using hanabi::surface::Rect;

    // No view, and a background tab at zero size, both leave the bar alone.
    const Rect ordinaryToast{560.0f, 750.0f, 280.0f, 50.0f};
    const auto alone = place_toast(1400.0f, 852.0f, ordinaryToast, {{0.0f, 852.0f, 0.0f, 0.0f}});
    assert(alone.clear && alone.rect.x == 560.0f && alone.rect.y == 750.0f);

    // A page in one split: the bar slides along the bottom into the
    // conversation beside it rather than jumping somewhere new.
    const auto beside = place_toast(1400.0f, 852.0f, ordinaryToast,
                                    {{700.0f, 87.0f, 692.0f, 757.0f}});
    assert(beside.clear && beside.rect.x == 420.0f && beside.rect.y == 750.0f);

    // Pages in every pane, and a short bar fits over the sidebar at the
    // same height it always had.
    const auto sidebar = place_toast(
        1400.0f, 852.0f, ordinaryToast,
        {{296.0f, 87.0f, 544.0f, 757.0f}, {848.0f, 87.0f, 544.0f, 757.0f}});
    assert(sidebar.clear && sidebar.rect.x == 16.0f && sidebar.rect.y == 750.0f);
    assert(sidebar.rect.width == 280.0f && sidebar.rect.height == 50.0f);

    // A wider bar hasn't got the sidebar, so it takes the band of strips
    // above the pages. It doesn't shrink its message into the gap.
    const auto band = place_toast(
        1400.0f, 852.0f, {482.0f, 750.0f, 436.0f, 50.0f},
        {{296.0f, 87.0f, 544.0f, 757.0f}, {848.0f, 87.0f, 544.0f, 757.0f}});
    assert(band.clear && band.rect.x == 482.0f && band.rect.y == 37.0f);
    assert(band.rect.width == 436.0f);

    // Room that's exactly the bar's size is room. Candidates with air
    // around them would miss it.
    const auto exact = place_toast(
        800.0f, 600.0f, {100.0f, 530.0f, 200.0f, 50.0f},
        {{0.0f, 0.0f, 300.0f, 600.0f},
         {500.0f, 0.0f, 300.0f, 600.0f},
         {300.0f, 0.0f, 200.0f, 500.0f}});
    assert(exact.clear && exact.rect.x == 300.0f && exact.rect.y == 530.0f);

    // A held notice taller than the strip band, a folded sidebar and pages
    // in every pane. Nothing fits, so the bar keeps its ordinary place and
    // says so; the caller gives up the views under it, not the notice.
    const Rect held{482.0f, 700.0f, 436.0f, 100.0f};
    const auto nowhere =
        place_toast(1400.0f, 852.0f, held, {{42.0f, 87.0f, 1350.0f, 757.0f}});
    assert(!nowhere.clear && nowhere.rect.x == held.x && nowhere.rect.y == held.y);

    std::cout << "secondary surface geometry: ok\n";
    return 0;
}
