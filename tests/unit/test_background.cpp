#include <cmath>
#include <cstdio>
#include <string>

#include "../../src/ui/background.h"

namespace bg = hanabi::background;

static int failures = 0;
#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            std::printf("  FAIL: %s (line %d)\n", #cond, __LINE__);    \
            ++failures;                                                \
        }                                                              \
    } while (0)

static bg::Uniforms sample(float t) {
    bg::Uniforms u;
    u.resolution[0] = 900.0f;
    u.resolution[1] = 600.0f;
    u.solid = {0.2f, 0.3f, 0.4f, 1.0f};
    u.photo = "wallpaper.png";
    u.time = t;
    u.mouse[0] = 300.0f;
    u.mouse[1] = 200.0f;
    u.mouse_inside = true;
    u.accent = {0.42f, 0.55f, 1.0f, 1.0f};
    u.highlight = {0.7f, 0.5f, 0.95f, 1.0f};
    u.success = {0.25f, 0.75f, 0.45f, 1.0f};
    u.bubble = {0.15f, 0.25f, 0.35f, 1.0f};
    u.foreground = {0.9f, 0.9f, 0.92f, 1.0f};
    u.background = {0.08f, 0.08f, 0.1f, 1.0f};
    u.attention = {0.95f, 0.45f, 0.10f, 1.0f};
    u.thread_hash = bg::hash_id("t2x1");
    return u;
}

static bool sane(const bg::Scene& s, float w, float h) {
    const auto ok = [](const bg::Rgba& c) {
        return c.r >= 0 && c.r <= 1 && c.g >= 0 && c.g <= 1 && c.b >= 0 && c.b <= 1 && c.a >= 0 &&
               c.a <= 1;
    };
    for (const auto& q : s.quads)
        if (!std::isfinite(q.x) || !std::isfinite(q.y) || q.w <= 0 || q.h <= 0 || !ok(q.tl) ||
            !ok(q.bl) || !ok(q.tr) || !ok(q.br))
            return false;
    for (const auto& b : s.blobs)
        if (!std::isfinite(b.x) || !std::isfinite(b.y) || b.r <= 0 || b.x < -2 * w || b.x > 3 * w ||
            b.y < -2 * h || b.y > 3 * h || !ok(b.inner) || !ok(b.outer))
            return false;
    return true;
}

static bool same(const bg::Scene& a, const bg::Scene& b) {
    if (a.quads.size() != b.quads.size() || a.blobs.size() != b.blobs.size()) return false;
    for (std::size_t i = 0; i < a.blobs.size(); ++i)
        if (a.blobs[i].x != b.blobs[i].x || a.blobs[i].y != b.blobs[i].y || a.blobs[i].r != b.blobs[i].r)
            return false;
    for (std::size_t i = 0; i < a.quads.size(); ++i)
        if (a.quads[i].tl.r != b.quads[i].tl.r || a.quads[i].br.b != b.quads[i].br.b) return false;
    return true;
}

int main() {
    std::printf("=== test_background ===\n");
    CHECK(bg::kPresetCount == 18);
    for (const auto& e : bg::kPresets) {
        CHECK(bg::preset_from_key(e.key) == e.preset);
        CHECK(std::string(bg::key_of(e.preset)) == e.key);
        CHECK(std::string(bg::label_of(e.preset)) == e.label);
    }
    CHECK(bg::preset_from_key("nebula") == bg::Preset::Smoke);
    CHECK(bg::preset_from_key("") == bg::Preset::Smoke);
    CHECK(bg::dim_from_key("vivid") == bg::Dim::Vivid);
    CHECK(bg::dim_from_key("") == bg::Dim::Balanced);
    CHECK(bg::scrim_alpha(bg::Dim::Subtle) > bg::scrim_alpha(bg::Dim::Balanced));
    CHECK(bg::scrim_alpha(bg::Dim::Balanced) > bg::scrim_alpha(bg::Dim::Vivid));
    CHECK(bg::scrim_alpha(bg::Dim::Vivid) > 0.05f);

    CHECK(bg::hash_id("t2x1") == bg::hash_id("t2x1"));
    CHECK(bg::hash_id("t2x1") != bg::hash_id("t2x2"));

    CHECK(bg::scene_for(bg::Preset::Off, sample(3.0f)).empty());
    for (const auto& e : bg::kPresets) {
        if (e.preset == bg::Preset::Off || e.preset == bg::Preset::Smoke) continue; // smoke is a texture, not a scene
        for (float t : {0.0f, 7.5f, 1000.0f}) {
            const bg::Scene s = bg::scene_for(e.preset, sample(t));
            CHECK(!s.empty());
            CHECK(sane(s, 900.0f, 600.0f));
            CHECK(bg::primitive_count(s) <= 32);
        }
    }

    for (auto p : {bg::Preset::Gradient, bg::Preset::Aurora, bg::Preset::Embers}) {
        CHECK(!same(bg::scene_for(p, sample(0.0f)), bg::scene_for(p, sample(5.0f))));
        bg::Uniforms a = sample(0.0f), b = sample(5.0f);
        a.reduced_motion = b.reduced_motion = true;
        CHECK(same(bg::scene_for(p, a), bg::scene_for(p, b)));
        bg::Uniforms c = sample(2.0f), d = sample(9.0f);
        c.focus = d.focus = false;
        c.time_focus = d.time_focus = 2.0f;
        CHECK(same(bg::scene_for(p, c), bg::scene_for(p, d)));
    }

    // One lamp and one clock serve every thread: the hash moves nothing,
    // the scrim touches nothing, and a light ground gets the same blobs
    // in its own colours rather than a restarted field.
    {
        bg::Uniforms a = sample(37.0f), b = sample(37.0f);
        b.thread_hash = bg::hash_id("t9");
        const bg::Scene sa = bg::scene_for(bg::Preset::Lava, a);
        const bg::Scene sb = bg::scene_for(bg::Preset::Lava, b);
        CHECK(bg::lava_intensity(bg::Dim::Balanced) == 0.40f);
        for (float y = 10; y < 600; y += 43)
            for (float x = 10; x < 900; x += 43) {
                const bg::Rgba c = bg::sample_scene(sa, x, y, a.background, 0.0f);
                const bg::Rgba d = bg::sample_scene(sb, x, y, b.background, 0.62f);
                CHECK(c.r == d.r && c.g == d.g && c.b == d.b);
                // Body text keeps its contrast on every pixel the lamp
                // makes, which is the cap doing its job rather than a wash.
                const auto lum = [](bg::Rgba v) {
                    const auto lin = [](float q) {
                        return q <= 0.04045f ? q / 12.92f
                                             : std::pow((q + 0.055f) / 1.055f, 2.4f);
                    };
                    return 0.2126f * lin(v.r) + 0.7152f * lin(v.g) + 0.0722f * lin(v.b);
                };
                CHECK((lum(a.foreground) + 0.05f) / (lum(c) + 0.05f) > 4.55f);
            }
        bg::Uniforms light = sample(37.0f);
        light.background = {0.95f, 0.95f, 0.94f, 1.0f};
        light.foreground = {0.10f, 0.10f, 0.12f, 1.0f};
        light.light = true;
        const bg::Rgba pale = bg::sample_scene(bg::scene_for(bg::Preset::Lava, light),
                                               210, 320, light.background, 0.32f);
        CHECK(pale.r > 0.55f && pale.g > 0.55f);
    }

    {
        bg::Uniforms u = sample(1.0f);
        const bg::Scene at = bg::scene_for(bg::Preset::Glow, u);
        CHECK(at.blobs.size() == 2 && at.blobs[0].x == 300.0f && at.blobs[0].y == 200.0f);
        u.mouse_inside = false;
        const bg::Scene centre = bg::scene_for(bg::Preset::Glow, u);
        CHECK(centre.blobs[0].x == 450.0f);
        u.glow = 1.0f;
        CHECK(bg::scene_for(bg::Preset::Glow, u).blobs[0].r > centre.blobs[0].r);
    }

    {
        bg::Uniforms slow = sample(4.0f), fast = sample(4.0f);
        fast.stream_rate = 5.0f;
        CHECK(!same(bg::scene_for(bg::Preset::Embers, slow), bg::scene_for(bg::Preset::Embers, fast)));
        CHECK(bg::scene_for(bg::Preset::Embers, slow).additive);
        bg::Uniforms light = sample(4.0f);
        light.light = true;
        CHECK(!bg::scene_for(bg::Preset::Embers, light).additive);
    }

    {
        bg::Uniforms u = sample(1.0f);
        u.resolution[0] = 0.0f;
        CHECK(bg::scene_for(bg::Preset::Aurora, u).empty());
    }

    // The photo/solid-colour store (iss-nede, the reference's b405506ecc9d).
    {
        CHECK(bg::preset_from_key("solid") == bg::Preset::Solid);
        CHECK(bg::preset_from_key("photo") == bg::Preset::Photo);
        CHECK(bg::kColourCount == 6);
        const bg::Rgba midnight = bg::solid_rgba("midnight");
        CHECK(midnight.r == bg::rgba_from_hex("#16233F", {0, 0, 0, 1}).r);
        CHECK(bg::solid_rgba("no-such-colour").r == midnight.r);  // falls back
        const bg::Rgba bad = bg::rgba_from_hex("#12", {0.5f, 0.5f, 0.5f, 1.0f});
        CHECK(bad.r == 0.5f && bad.g == 0.5f && bad.b == 0.5f);
        const bg::Scene solid = bg::scene_for(bg::Preset::Solid, sample(1.0f));
        CHECK(solid.quads.size() == 1 && solid.blobs.empty() && solid.photo.empty());
        CHECK(solid.quads[0].w == 900.0f && solid.quads[0].h == 600.0f);
        CHECK(solid.quads[0].tl.r == 0.2f && solid.quads[0].tl.g == 0.3f &&
              solid.quads[0].tl.b == 0.4f);
        const bg::Scene photo = bg::scene_for(bg::Preset::Photo, sample(1.0f));
        CHECK(photo.photo == "wallpaper.png" && !photo.empty());
        bg::Uniforms none = sample(1.0f);
        none.photo.clear();
        CHECK(bg::scene_for(bg::Preset::Photo, none).empty());
    }

    // The shell samples scenes into its field texture. A blob lifts its
    // centre, leaves the far corner on the scrimmed base, and fades
    // between them instead of ending at a rim.
    {
        const bg::Scene lava = bg::scene_for(bg::Preset::Lava, sample(1.0f));
        const bg::Rgba base{0.07f, 0.10f, 0.14f, 1.0f};
        bool lifted = false;
        for (float y = 0; y < 600; y += 20)
            for (float x = 0; x < 900; x += 20) {
                const bg::Rgba c = bg::sample_scene(lava, x, y, base, 0.32f);
                CHECK(c.a == 1.0f && c.r >= 0 && c.r <= 1 && c.b >= 0 && c.b <= 1);
                if (c.r + c.g + c.b > base.r + base.g + base.b + 0.08f) lifted = true;
            }
        CHECK(lifted);
        bg::Scene one;
        one.additive = true;
        one.blobs.push_back(bg::Blob{100, 100, 50, {1, 1, 1, 0.5f}, {1, 1, 1, 0}});
        const float centre = bg::sample_scene(one, 100, 100, base, 0.0f).r;
        const float edge = bg::sample_scene(one, 145, 100, base, 0.0f).r;
        const float outside = bg::sample_scene(one, 200, 100, base, 0.0f).r;
        CHECK(centre > edge && edge > outside && outside == base.r);
    }

    // Every field scene paints, moves, and holds still under reduced
    // motion. Comparing sampled pixels is the point: an empty scene with
    // a preset name on it would pass a primitive count and show nothing.
    for (auto p : {bg::Preset::Lava, bg::Preset::Flock, bg::Preset::Beach, bg::Preset::Orbit,
                   bg::Preset::Northlight, bg::Preset::DeepCurrent,
                   bg::Preset::Fogline, bg::Preset::TidalReef,
                   bg::Preset::SilkLoom, bg::Preset::TestCard}) {
        const auto distance = [&](const bg::Scene& a, const bg::Scene& b) {
            double total = 0;
            for (float y = 10; y < 600; y += 17)
                for (float x = 10; x < 900; x += 17) {
                    const bg::Rgba c = bg::sample_scene(a, x, y, {0.07f, 0.10f, 0.14f, 1}, 0.32f);
                    const bg::Rgba d = bg::sample_scene(b, x, y, {0.07f, 0.10f, 0.14f, 1}, 0.32f);
                    CHECK(c.a == 1.0f && c.r >= 0 && c.r <= 1 && c.g >= 0 && c.g <= 1 &&
                          c.b >= 0 && c.b <= 1);
                    total += std::abs(c.r - d.r) + std::abs(c.g - d.g) + std::abs(c.b - d.b);
                }
            return total;
        };
        const double moved = distance(bg::scene_for(p, sample(10)), bg::scene_for(p, sample(87)));
        std::printf("%s moved %.2f\n", bg::key_of(p), moved);
        CHECK(moved > 0.5);
        bg::Uniforms r1 = sample(10), r2 = sample(900);
        r1.reduced_motion = r2.reduced_motion = true;
        CHECK(distance(bg::scene_for(p, r1), bg::scene_for(p, r2)) < 0.001);
    }
    if (failures == 0) std::printf("OK\n");
    else std::printf("%d FAILURE(S)\n", failures);
    return failures == 0 ? 0 : 1;
}
