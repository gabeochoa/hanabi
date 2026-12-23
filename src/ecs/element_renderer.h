#pragma once

// Element cards, drawn piece by piece from the ladder's plan.
//
// One pass measures and draws: every piece returns its height, and creates
// its boxes only when it is handed a parent, so the ledger's number and the
// glyphs on screen come from the same arithmetic. The pieces follow the
// reference's geometry where the audit and the token set name it -- a card
// at radius 12, its tone at 22% or the bot surface at 50% when it has no
// tone, element spacing of 2/4/8/12/20, a 24pt
// button, a 190pt chart plot, hairlines at text secondary 20% -- and they
// pre-blend every tint over the ground they actually sit on, because the
// fill cannot alpha-blend and a callout inside a toned card is not a callout
// on the canvas.
//
// Local state survives row recycling and re-emits because it is keyed by
// session, card instance and the piece's path, never by screen position.
// The host hands in what only the transcript owns: the markdown block
// renderer, the session's address, and the row-dirty callback a height
// change needs.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "../api/disk_cache.h"
#include "../api/element_broker.h"
#include "../api/element_chart.h"
#include "../api/element_events.h"
#include "../api/element_ladder.h"
#include "../api/element_row_fill.h"
#include "../api/element_time.h"
#include "../ui/accessibility.h"
#include "../ui/edged_field.h"
#include "../ui/element_clock.h"
#include "../ui/element_formats.h"
#include "../ui/icons.h"
#include "../ui/status_glyph_draw.h"
#include "ui_clock.h"
#include "../util/clipboard.h"
#include "../util/ellipsize.h"
#include "../util/text_cache.h"
#include "../util/wrap_count.h"
#include "ui_imports.h"
#include "element_card.h"

namespace ecs::element_ui {

namespace el = api::elements;
using Weight = afterhours::colors::FontWeight;
using Color = theme::Color;


// ---- state that outlives a frame
// ---------------------------------------------

struct QuerySlot {
    std::future<el::broker::Answer> future;
    std::optional<el::Json> result;
    std::string error;
    std::int64_t fetched_ms = 0;
    std::int64_t retry_at_ms = 0;
    int attempt = 0;
    bool asked = false;
};

struct State {
    el::Sends sends;
    std::map<std::string, std::future<api::Result<std::string>>> presses;
    std::map<std::string, std::string> choice;  // tabs, segments
    std::map<std::string, bool> toggled;        // toggles, disclosures
    std::map<std::string, std::vector<std::string>> selected;  // selects
    std::map<std::string, std::string> text;  // filters, drafts
    std::map<std::string, int> page;
    std::map<std::string, std::pair<int, bool>> sort;  // column, ascending
    std::map<std::string, std::string> note;           // Copied CSV and friends
    std::map<std::string, QuerySlot> queries;
    std::set<std::string> hidden;  // hideCardOnSend, by card instance
    std::uint64_t gestures = 0;
    bool seeded = false;
};

inline State& state_for(const std::string& session_in) {
    // Keyed by backend epoch as well as session: card state and parked
    // presses from one endpoint must not greet a same-named thread on another.
    const std::string session =
        std::to_string(api::disk_cache::epoch()) + ":" + session_in;
    static std::map<std::string, State> states;
    if (states.size() > 32 && !states.count(session))
        states.erase(states.begin());
    return states[session];
}

inline el::broker::Cache& broker_cache() {
    static el::broker::Cache cache;
    static std::uint64_t epoch = api::disk_cache::epoch();
    if (epoch != api::disk_cache::epoch()) {
        epoch = api::disk_cache::epoch();
        cache = {};
    }
    return cache;
}

inline std::int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// ---- tones
// --------------------------------------------------------------------
//
// Five shared tones, in the spellings the kinds use (Badge says ok/warn, a
// Card says success/warning). A tint is the tone at an opacity over the
// ground; an edge is the tone at 50%; ink on a tint moves only as far as
// 4.5:1 requires, the reference's inkOnTint.

inline Color with_alpha(Color c, float a) {
    c.a = static_cast<unsigned char>(
        std::round(std::clamp(a, 0.0f, 1.0f) * 255.0f));
    return c;
}
inline Color tint(Color c, float a, Color ground) {
    return theme::over(with_alpha(c, a), ground);
}

inline Color tone_color(std::string_view tone) {
    if (tone == "info" || tone == "accent") return theme::accent();
    if (tone == "success" || tone == "ok") return theme::status_review();
    if (tone == "warning" || tone == "warn") return theme::warning();
    if (tone == "danger") return theme::destructive();
    return theme::text_secondary();
}

// Ink that reads on a tinted ground: the tone itself where it already clears
// the bar, moved toward black or white only as far as it must.
inline Color ink_on(Color ink, Color ground) {
    if (theme::contrast_ratio(ink, ground) >= 4.5) return ink;
    const bool toward_black = theme::relative_luminance(ground) > 0.18;
    const Color end =
        toward_black ? Color{0, 0, 0, 255} : Color{255, 255, 255, 255};
    for (int i = 1; i <= 24; ++i) {
        const float t = static_cast<float>(i) / 24.0f;
        const auto ch = [t](unsigned char a, unsigned char b) {
            return static_cast<unsigned char>(std::lround(a + (b - a) * t));
        };
        const Color c{ch(ink.r, end.r), ch(ink.g, end.g), ch(ink.b, end.b),
                      255};
        if (theme::contrast_ratio(c, ground) >= 4.5) return c;
    }
    return end;
}

inline Color hairline(Color ground) {
    return tint(theme::text_secondary(), 0.20f, ground);
}

// ---- text
// ----------------------------------------------------------------------

struct TextStyle {
    float px = 13.0f;
    Color ink{};
    Weight weight = Weight::Regular;
    float line_h = 16.0f;
    TextAlignment align = TextAlignment::Left;
    int max_lines = 0;
    bool strike = false;
    bool mono = false;
};

// The face's own line, not a multiplier on the fontstash pixel height:
// rounding that height directly ran 13pt body a point loose (17, where the
// reference measures 16; 12 is 15 and 10 is 13). A ramp size recovers its
// nominal points from the scope's scale and takes the measured line for
// them, scaled by however far that scope moved the ramp off chrome -- so
// the pitch follows the text factor inside the column and holds still
// outside it. A size the table doesn't name -- a code face's, a stat's 24
// -- keeps the old answer, because its pixel height already IS its own
// face's ascender-to-descender line.
inline float line_h_for(float px) {
    const float scale = theme::type::point_scale();
    const float chrome = theme::type::chrome_point_scale();
    if (scale > 0.0f && chrome > 0.0f) {
        const float pt = px / scale;
        const float whole = std::round(pt);
        if (std::fabs(pt - whole) < 0.02f)
            if (const auto line = theme::type_scale::measured_line_height(
                    theme::type_scale::MeasuredFace::Chrome, whole))
                return std::round(*line * scale / chrome);
    }
    return std::round(px);
}

// How far the column's scope moved the ramp off chrome (1 outside it).
// Geometry that only exists to hold type -- an avatar disc, a chart's
// label band -- reads this rather than the text factor, so it can't
// disagree with the sizes the ramp actually handed out.
inline float card_scale() {
    const float chrome = theme::type::chrome_point_scale();
    return chrome > 0.0f ? theme::type::point_scale() / chrome
                         : theme::type::text_factor();
}

// A style moved into the code face at a stated point size. Mono text used
// to keep the chrome ratio it was built with, so it drew about 2.5% under
// its nominal size; it now sizes in the code face's own metrics, and its
// line follows.
inline TextStyle in_mono(TextStyle s, float pt, bool code = false) {
    s.px = code ? theme::type::code_points(pt) : theme::type::mono_points(pt);
    s.line_h = line_h_for(s.px);
    s.mono = true;
    return s;
}

// The design action's height: 24 at the default scale, and taller only
// when zoomed type needs the room. Pinning 24 clipped an 11pt label that
// had scaled with its card.
inline float action_h() {
    return std::max(24.0f, line_h_for(theme::type::DESIGN_BUTTON) + 10.0f);
}

// An input field's height, on the same terms as action_h.
inline float field_h(float floor_h) {
    return std::max(floor_h, line_h_for(theme::type::INPUT) + 11.0f);
}

// A caption line, 2 either side. Callers that reserve room for a badge
// read this rather than repeating 17 or 18, which is how a zoomed badge
// would have clipped in a row that hadn't moved.
inline float badge_h() { return line_h_for(theme::type::CAPTION) + 4.0f; }

// A design action's width: its label measured at the size and weight it
// draws, 12 either side, never under the floor the call site already had.
// The fixed widths these replace only held their labels because a raw 11
// was drawing 8.5pt.
inline float action_w(const std::string& label, float floor_w = 0.0f) {
    return std::max(floor_w,
                    std::ceil(theme::text_px(label, theme::type::DESIGN_BUTTON,
                                             Weight::Medium)) +
                        24.0f);
}

// `mono` is part of the measurement and of the cache key: code used to
// wrap in the chrome face and draw in the mono one, so the lines the
// ledger counted weren't the lines on screen. The cache drops itself
// when a face changes (text_cache.h), and px carries the zoom, so no
// entry can be served at a size it wasn't measured at.
inline const std::vector<std::string>& wrapped(const std::string& text, float w,
                                               float px, Weight weight,
                                               bool mono = false) {
    static hanabi::text::TextKeyCache<std::vector<std::string>> memo(512);
    const float sized =
        px * 10.0f + static_cast<float>(static_cast<int>(weight));
    const float key = mono ? -sized : sized;
    if (const auto* hit = memo.find(text, w, key)) return *hit;
    std::vector<std::pair<std::size_t, std::size_t>> spans;
    hanabi::text::wrapped_line_spans(
        text, std::max(24.0f, w),
        [px, weight, mono](const std::string& s) {
            return mono ? theme::text_px_mono(s, px)
                        : theme::text_px(s, px, weight);
        },
        spans);
    std::vector<std::string> lines;
    for (const auto& [a, b] : spans) lines.push_back(text.substr(a, b - a));
    if (lines.empty()) lines.push_back("");
    return memo.put(text, w, key, std::move(lines));
}

inline std::string sanitized(std::string_view s) {
    std::string out;
    for (const char c : s)
        out += (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                       (c >= '0' && c <= '9') || c == '_'
                   ? c
                   : '_';
    return out.empty() ? "x" : out;
}

struct Place {
    Entity* parent = nullptr;
    float top = 0.0f;
    float left = 0.0f;
};

class Renderer {
   public:
    Renderer(Host& host, const api::ElementFacts& facts,
             UIContext<InputAction>* ctx)
        : h_(host), facts_(facts), ctx_(ctx), st_(state_for(host.session_id)) {
        if (!st_.seeded || !host.sends.empty()) {
            st_.sends.seed(host.sends);
            st_.seeded = true;
        }
        poll();
    }

    // The whole card under its caption, door included. `parent` null measures.
    float card(const el::CardPlan& plan, float w, Place at, Color ground);
    float piece(const el::Planned& p, float w, Place at, Color ground,
                float dim = 0.0f);

   private:
    Host& h_;
    const api::ElementFacts& facts_;
    UIContext<InputAction>* ctx_;
    State& st_;
    int next_id_ = 1;
    int depth_ = 0;
    std::string row_key_;  // the Query row being drawn, for slots and payloads
    std::string row_field_;
    bool not_live_root_ = false;

    bool drawing() const { return ctx_ != nullptr; }
    std::string slot(const el::Planned& p,
                     const std::string& extra = "") const {
        return facts_.instance + "|" + p.path + "|" + p.node.instance + "|" +
               row_key_ + (extra.empty() ? "" : "|" + extra);
    }
    std::string words_of(const std::string& s) {
        if (el::time::holds_ago(s) && drawing())
            hanabi::element_clock::hold(h_.frame, false);
        return el::time::format_tokens(s, hanabi::element_clock::slow_now());
    }
    Color dimmed(Color c, Color ground, float dim) const {
        return dim > 0.0f ? tint(c, 1.0f - dim, ground) : c;
    }

    Entity* box(Place at, float w, float h, FlexDirection dir,
                const std::string& name, std::optional<Color> bg = std::nullopt,
                float radius = 0.0f, std::optional<Color> border = std::nullopt,
                float border_w = 1.0f,
                std::function<void(RectangleType)> draw = {}) {
        if (!drawing() || at.parent == nullptr) return nullptr;
        auto cfg = hanabi::ui::built_config(ComponentConfig{}
                       .with_size(ComponentSize{pixels(std::max(0.0f, w)),
                                                pixels(std::max(0.0f, h))})
                       .with_flex_direction(dir)
                       .with_flex_wrap(FlexWrap::NoWrap)
                       .with_roundness(0.0f)
                       .with_debug_name(name));
        if (at.top != 0.0f || at.left != 0.0f)
            cfg.with_margin(
                Margin{.top = pixels(at.top), .left = pixels(at.left)});
        if (bg)
            cfg.with_custom_background(*bg);
        else
            cfg.with_transparent_bg();
        if (radius > 0.0f) cfg.with_corner_radius(radius);
        if (border) cfg.with_border(*border, pixels(border_w));
        if (draw) cfg.with_on_draw_fg(std::move(draw));
        return &div(*ctx_, mk(*at.parent, next_id_++), cfg).ent();
    }

    float text_block(const std::string& raw, float w, TextStyle style, Place at,
                     const std::string& name) {
        const std::string text = words_of(raw);
        if (text.empty()) return 0.0f;
        const std::vector<std::string>& all =
            wrapped(text, w, style.px, style.weight, style.mono);
        const std::size_t count =
            style.max_lines > 0
                ? std::min<std::size_t>(all.size(), style.max_lines)
                : all.size();
        const float h = style.line_h * static_cast<float>(count);
        if (!drawing() || at.parent == nullptr) return h;
        Entity* root = box(at, w, h, FlexDirection::Column, name);
        for (std::size_t i = 0; i < count; ++i) {
            std::string line = all[i];
            const bool cut = i + 1 == count && all.size() > count;
            if (cut) line += "\xe2\x80\xa6";
            auto cfg =
                hanabi::ui::built_config(ComponentConfig{}
                    .with_label(line.empty() ? " " : line)
                    .with_size(ComponentSize{pixels(w), pixels(style.line_h)})
                    .with_line_height(pixels(style.line_h))
                    .with_text_inset(0.0f, 0.0f)
                    .with_transparent_bg()
                    .with_custom_text_color(style.ink)
                    .with_font_size(style.px)
                    .with_font_weight(style.weight)
                    .with_alignment(style.align)
                    .with_text_overflow(TextOverflow::Clip)
                    .with_roundness(0.0f)
                    .with_debug_name(name + "_line"));
            if (style.mono) cfg.with_font("mono", style.px);
            if (style.strike) {
                const Color ink = style.ink;
                const float ink_w = std::min(
                    w, style.mono ? theme::text_px_mono(line, style.px)
                                  : theme::text_px(line, style.px, style.weight));
                cfg.with_on_draw_fg([ink, ink_w](RectangleType r) {
                    afterhours::draw_line_ex(
                        afterhours::vec2{r.x, r.y + r.height * 0.55f},
                        afterhours::vec2{r.x + ink_w, r.y + r.height * 0.55f},
                        1.0f, ink);
                });
            }
            div(*ctx_, mk(*root, next_id_++), cfg);
        }
        return h;
    }

    TextStyle body(Color ground, float dim = 0.0f) const {
        return {theme::type::BODY, dimmed(theme::text_primary(), ground, dim),
                Weight::Regular, line_h_for(theme::type::BODY)};
    }
    // Chrome body, for the text an element falls back to: a projection
    // isn't a message, and at message size it read like one.
    TextStyle chrome(Color ground, float dim = 0.0f) const {
        return {theme::type::CHROME_BODY,
                dimmed(theme::text_primary(), ground, dim), Weight::Regular,
                line_h_for(theme::type::CHROME_BODY)};
    }
    TextStyle supporting(Color ground, float dim = 0.0f) const {
        return {theme::type::SM, dimmed(theme::text_secondary(), ground, dim),
                Weight::Regular, line_h_for(theme::type::SM)};
    }

    // Children in a column with a gap, words in place. Returns the height;
    // the caller has already made the box they sit in (or not, to measure).
    float column(const el::Planned& p, float w, Entity* parent, Color ground,
                 float gap, float dim = 0.0f,
                 const std::function<bool(const el::Planned&)>& admit = {}) {
        float y = 0.0f;
        bool first = true;
        const auto step = [&](float h) {
            if (h <= 0.0f) return;
            y += (first ? 0.0f : gap) + h;
            first = false;
        };
        for (std::size_t i = 0; i <= p.children.size(); ++i) {
            for (const auto& [at, words] : p.words)
                if (at == i)
                    step(text_block(words, w, body(ground, dim),
                                    {parent, first ? 0.0f : gap, 0.0f},
                                    "element_words"));
            if (i == p.children.size()) break;
            if (admit && !admit(p.children[i])) continue;
            step(piece(p.children[i], w, {parent, first ? 0.0f : gap, 0.0f},
                       ground, dim));
        }
        return y;
    }

    void poll();
    void changed() {
        if (h_.dirty) h_.dirty();
    }
    bool press(const el::Planned& p, const std::string& slot_key,
               const std::string& instance, const std::string& event,
               el::Json payload, bool repeatable = false);
    el::Press press_state(const std::string& slot_key) {
        st_.sends.expire(now_ms());
        return st_.sends.state(slot_key, facts_.revision);
    }
    float press_note(const el::Press& p, float w, Place at, Color ground) {
        const std::string words = el::press_words(p);
        if (words.empty()) return 0.0f;
        TextStyle s = supporting(ground);
        if (p.state == el::PressState::Failed)
            s.ink = ink_on(theme::destructive(), ground);
        return text_block(words, w, s, at, "element_press_note");
    }
    bool live_controls() const {
        return h_.advertised && h_.client &&
               h_.client->supports_element_events();
    }

    // The pieces, by family. Each returns its height.
    float container(const el::Planned& p, float w, Place at, Color ground,
                    float dim);
    float stack(const el::Planned& p, float w, Place at, Color ground,
                float dim);
    float text_kind(const el::Planned& p, float w, Place at, Color ground,
                    float dim);
    float status_kind(const el::Planned& p, float w, Place at, Color ground,
                      float dim);
    float small_kind(const el::Planned& p, float w, Place at, Color ground,
                     float dim);
    float table(const el::Planned& p, float w, Place at, Color ground,
                float dim);
    float chart(const el::Planned& p, float w, Place at, Color ground,
                float dim);
    float controls(const el::Planned& p, float w, Place at, Color ground,
                   float dim);
    float layout_kind(const el::Planned& p, float w, Place at, Color ground,
                      float dim);
    float list_kind(const el::Planned& p, float w, Place at, Color ground,
                    float dim);
    float live_kind(const el::Planned& p, float w, Place at, Color ground,
                    float dim);
    float button_row(const el::Planned& p, const std::vector<el::Json>& buttons,
                     float w, Place at, Color ground,
                     const std::string& event = "click");
    float badge(const std::string& label, const std::string& tone, Place at,
                Color ground, float* width_out = nullptr);
    float icon(const std::string& name, Color ink, float px, Place at);
    float link_text(const std::string& label, const std::string& href, float w,
                    Place at, Color ground, TextStyle style);
    std::optional<float> intrinsic(const el::Planned& p, Color ground);
    std::optional<el::Json> broker_result(const el::Planned& p,
                                          const el::broker::Request& r,
                                          std::string& error, bool& waiting);
};

// ---- presses and the broker, driven from the draw ---------------------------

inline void Renderer::poll() {
    bool moved = false;
    for (auto it = st_.presses.begin(); it != st_.presses.end();) {
        if (it->second.valid() && it->second.wait_for(std::chrono::seconds(
                                      0)) == std::future_status::ready) {
            const auto out = it->second.get();
            if (out.ok)
                st_.sends.settle_key(it->first);
            else
                st_.sends.fail_key(it->first, out.error);
            it = st_.presses.erase(it);
            moved = true;
        } else {
            ++it;
        }
    }
    for (auto& [key, slot] : st_.queries) {
        (void) key;
        if (slot.future.valid() && slot.future.wait_for(std::chrono::seconds(
                                       0)) == std::future_status::ready) {
            const el::broker::Answer a = slot.future.get();
            slot.asked = true;
            if (a.ok) {
                slot.result = a.result;
                slot.error.clear();
                slot.attempt = 0;
            } else {
                slot.error = a.error;
                if (const auto delay =
                        el::broker::retry_delay_ms(a, slot.attempt))
                    slot.retry_at_ms = now_ms() + *delay;
                else
                    slot.retry_at_ms = 0;
            }
            moved = true;
        }
    }
    if (st_.sends.expire(now_ms())) moved = true;
    if (moved) changed();
}

inline bool Renderer::press(const el::Planned& p, const std::string& slot_key,
                            const std::string& instance,
                            const std::string& event, el::Json payload,
                            bool repeatable) {
    (void) p;
    if (!live_controls() || instance.empty()) return false;
    if (!row_key_.empty() && !payload.contains("row"))
        payload["row"] = el::Json{{row_field_, row_key_}};
    if (repeatable) st_.sends.clear(slot_key);
    const std::string key = "el-" + std::to_string(now_ms()) + "-" +
                            std::to_string(++st_.gestures) + "-" +
                            sanitized(slot_key);
    el::Tap tap{slot_key, instance, event, payload, facts_.revision, key};
    if (!st_.sends.begin(tap, now_ms())) {
        changed();
        return false;
    }
    api::Client::ElementEventRequest request{instance, event, payload.dump(),
                                             facts_.revision, key};
    auto client = h_.client;
    const std::string session = h_.session_id;
    st_.presses[key] =
        std::async(std::launch::async, [client, session, request] {
            return client->send_element_event(session, request);
        });
    changed();
    return true;
}

inline std::optional<el::Json> Renderer::broker_result(
    const el::Planned& p, const el::broker::Request& r, std::string& error,
    bool& waiting) {
    waiting = false;
    if (r.agent_written && !h_.owner) {
        error = "only the session's owner runs an agent-written query";
        return std::nullopt;
    }
    if (const auto held = broker_cache().held(r, now_ms())) return held;
    QuerySlot& slot = st_.queries[this->slot(p, r.key())];
    const std::int64_t now = now_ms();
    const std::int64_t refresh =
        el::clamp_int(el::prop(p.node, "refreshMs"), 0, 3600000, 0);
    const bool due = !slot.asked ||
                     (slot.retry_at_ms > 0 && now >= slot.retry_at_ms) ||
                     (refresh > 0 && slot.fetched_ms > 0 &&
                      now - slot.fetched_ms >= refresh) ||
                     (slot.result && now - slot.fetched_ms >= r.ttl_ms);
    if (drawing() && due && !slot.future.valid() && h_.client &&
        h_.client->supports_web_routes()) {
        slot.attempt = slot.retry_at_ms > 0 ? slot.attempt + 1 : 1;
        slot.retry_at_ms = 0;
        slot.fetched_ms = now;
        auto client = h_.client;
        const std::string body = r.body();
        slot.future = std::async(std::launch::async, [client, body, r] {
            const auto reply =
                client->web_call("POST", el::broker::kRoute, body);
            el::broker::Answer a =
                reply.ok ? el::broker::parse_answer(reply.value.status,
                                                    reply.value.body)
                         : el::broker::parse_answer(0, "");
            if (!reply.ok) a.error = reply.error;
            return a;
        });
    }
    waiting = slot.future.valid() && !slot.result;
    error = slot.error;
    if (slot.result) {
        broker_cache().hold(
            r, el::broker::Answer{true, *slot.result, "", false, false},
            slot.fetched_ms);
        return slot.result;
    }
    return broker_cache().last_good(r);
}

// ---- shared marks
// ---------------------------------------------------------------

inline float Renderer::badge(const std::string& label, const std::string& tone,
                             Place at, Color ground, float* width_out) {
    const std::string text = words_of(label);
    const float px = theme::type::XS;
    // The reference's status pill: a 10pt shape, a 4 gap, caption
    // semibold, 7 either side, the tone at 18% and no border. It was text
    // on a tint with a border the reference doesn't have, so status read
    // by colour alone.
    const float text_w = std::ceil(theme::text_px(text, px, Weight::SemiBold));
    const float w = 7.0f + 10.0f + 4.0f + text_w + 7.0f;
    if (width_out) *width_out = w;
    const float h = badge_h();
    if (!drawing() || at.parent == nullptr) return h;
    const Color c = tone_color(tone);
    const Color fill = tint(c, 0.18f, ground);
    const Color ink = ink_on(c, fill);
    const auto shape = hanabi::status_glyph::for_badge(text, tone);
    auto cfg = hanabi::ui::built_config(ComponentConfig{}
                   .with_size(ComponentSize{pixels(w), pixels(h)})
                   .with_flex_direction(FlexDirection::Row)
                   .with_flex_wrap(FlexWrap::NoWrap)
                   .with_align_items(AlignItems::Center)
                   .with_padding(Padding{.right = pixels(7), .left = pixels(7)})
                   .with_custom_background(fill)
                   .with_roundness(1.0f)
                   .with_debug_name("element_badge_pill"));
    if (at.top || at.left)
        cfg.with_margin(
            Margin{.top = pixels(at.top), .left = pixels(at.left)});
    Entity& pill = div(*ctx_, mk(*at.parent, next_id_++), cfg).ent();
    div(*ctx_, mk(pill, 1),
        ComponentConfig{}
            .with_label(" ")
            .with_size(ComponentSize{pixels(10), pixels(10)})
            .with_margin(Margin{.right = pixels(4)})
            .with_transparent_bg()
            .with_roundness(0.0f)
            .with_on_draw_fg([shape, ink, fill](RectangleType r) {
                hanabi::status_glyph::draw(shape, r.x + r.width * 0.5f,
                                           r.y + r.height * 0.5f, 10.0f, ink,
                                           fill);
            })
            .with_debug_name(std::string("element_badge_glyph_") +
                             hanabi::status_glyph::name_of(shape)));
    div(*ctx_, mk(pill, 2),
        ComponentConfig{}
            .with_label(text)
            .with_size(ComponentSize{pixels(text_w), pixels(h)})
            .with_text_inset(0.0f, 0.0f)
            .with_transparent_bg()
            .with_custom_text_color(ink)
            .with_font_size(px)
            .with_font_weight(Weight::SemiBold)
            .with_alignment(TextAlignment::Left)
            .with_debug_name("element_badge"));
    return h;
}

// The dozen icons that carry meaning, from the atlas where Hanabi has the
// sprite and drawn where it does not. The rest of the shared set leaves its
// label to carry it, which is the audit's default rather than a glyph that
// means nothing.
inline float Renderer::icon(const std::string& name, Color ink, float px,
                            Place at) {
    if (!drawing() || at.parent == nullptr) return px;
    static const std::map<std::string, std::string> kAtlas = {
        {"archive", "archive"},
        {"clock", "clock"},
        {"close", "close"},
        {"info", "info"},
        {"search", "search"},
        {"success", "check_circle"},
        {"check", "check_circle"},
        {"network", "network"},
        {"folder", "folder_grid"},
        {"team", "subagents"},
        {"wrench", "gear"},
        {"server", "node"},
        {"message", "chat_bubbles"},
        {"todo", "checklist"},
        {"task", "checklist"},
        {"chevronDown", "chevron_down"},
    };
    auto cfg = hanabi::ui::built_config(ComponentConfig{}
                   .with_size(ComponentSize{pixels(px), pixels(px)})
                   .with_transparent_bg()
                   .with_roundness(0.0f)
                   .with_debug_name("element_icon_" + sanitized(name)));
    if (at.top || at.left)
        cfg.with_margin(
            Margin{.top = pixels(at.top), .left = pixels(at.left)});
    if (const auto it = kAtlas.find(name); it != kAtlas.end()) {
        cfg.with_on_draw_fg(
            hanabi::icons::draw_fg(it->second, "", ink, px));
    } else {
        cfg.with_on_draw_fg([name, ink](RectangleType r) {
            const float cx = r.x + r.width / 2, cy = r.y + r.height / 2,
                        s = r.width * 0.32f;
            const auto line = [ink](float x1, float y1, float x2, float y2) {
                afterhours::draw_line_ex(afterhours::vec2{x1, y1},
                                         afterhours::vec2{x2, y2}, 1.5f, ink);
            };
            if (name == "chevronRight" || name == "chevronLeft") {
                const float d = name == "chevronRight" ? 1.0f : -1.0f;
                line(cx - s * d, cy - s * 1.4f, cx + s * d, cy);
                line(cx + s * d, cy, cx - s * d, cy + s * 1.4f);
            } else if (name == "arrowUp" || name == "arrowDown") {
                const float d = name == "arrowUp" ? 1.0f : -1.0f;
                line(cx, cy + s * 1.4f * d, cx, cy - s * 1.4f * d);
                line(cx - s, cy - s * 0.4f * d, cx, cy - s * 1.4f * d);
                line(cx + s, cy - s * 0.4f * d, cx, cy - s * 1.4f * d);
            } else if (name == "externalLink") {
                line(cx - s, cy + s, cx + s, cy - s);
                line(cx - s * 0.2f, cy - s, cx + s, cy - s);
                line(cx + s, cy - s, cx + s, cy + s * 0.2f);
            } else if (name == "moreHorizontal" || name == "menu") {
                if (name == "menu") {
                    for (const float o : {-s, 0.0f, s})
                        line(cx - s * 1.3f, cy + o, cx + s * 1.3f, cy + o);
                } else {
                    for (const float o : {-s * 1.3f, 0.0f, s * 1.3f})
                        afterhours::draw_circle_v(afterhours::vec2{cx + o, cy},
                                                  1.6f, ink);
                }
            } else if (name == "copy" || name == "document") {
                afterhours::draw_rectangle_lines_ex(
                    RectangleType{cx - s, cy - s * 1.3f, s * 2, s * 2.6f}, 1.5f,
                    ink);
            } else if (name == "stop") {
                afterhours::draw_rectangle(
                    RectangleType{cx - s, cy - s, s * 2, s * 2}, ink);
            } else if (name == "target") {
                afterhours::draw_circle_lines(
                    static_cast<int>(cx), static_cast<int>(cy), s * 1.4f, ink);
                afterhours::draw_circle_v(afterhours::vec2{cx, cy}, 2.0f, ink);
            } else if (const auto drawn = hanabi::status_glyph::drawn_icon(name)) {
                using I = hanabi::status_glyph::Icon;
                const float u = s / 5.0f;
                const auto l = [&](float x1, float y1, float x2, float y2) {
                    line(cx + x1 * u, cy + y1 * u, cx + x2 * u, cy + y2 * u);
                };
                switch (*drawn) {
                    case I::Calendar:
                        afterhours::draw_rectangle_lines_ex(
                            RectangleType{cx - 6 * u, cy - 5 * u, 12 * u, 11 * u}, 1.5f, ink);
                        l(-6, -1.5f, 6, -1.5f);
                        l(-3.4f, -7, -3.4f, -3.4f);
                        l(3.4f, -7, 3.4f, -3.4f);
                        afterhours::draw_circle_v(afterhours::vec2{cx, cy + 2.4f * u}, 1.4f * u, ink);
                        break;
                    case I::Person:
                        afterhours::draw_ring_segment(cx, cy - 3.2f * u, 2.2f * u, 3.4f * u, 0, 360, 24, ink);
                        afterhours::draw_ring_segment(cx, cy + 7.0f * u, 5.2f * u, 6.4f * u, 200, 340, 24, ink);
                        break;
                    case I::Warning:
                        l(0, -6.4f, 6.4f, 5.2f);
                        l(6.4f, 5.2f, -6.4f, 5.2f);
                        l(-6.4f, 5.2f, 0, -6.4f);
                        l(0, -2.2f, 0, 1.6f);
                        afterhours::draw_circle_v(afterhours::vec2{cx, cy + 3.6f * u}, 1.0f * u, ink);
                        break;
                    case I::Error:
                        hanabi::status_glyph::draw(hanabi::status_glyph::Shape::XCircle,
                                                   cx, cy, r.width * 0.78f, ink, ink);
                        break;
                    case I::Delete:
                        l(-6, -4.6f, 6, -4.6f);
                        l(-2.2f, -6.4f, 2.2f, -6.4f);
                        l(-4.6f, -4.6f, -3.8f, 6.2f);
                        l(4.6f, -4.6f, 3.8f, 6.2f);
                        l(-3.8f, 6.2f, 3.8f, 6.2f);
                        l(-1.6f, -1.6f, -1.4f, 3.6f);
                        l(1.6f, -1.6f, 1.4f, 3.6f);
                        break;
                    case I::Edit:
                        l(-4.6f, 4.6f, 3.6f, -3.6f);
                        l(-2.4f, 6.4f, 5.8f, -1.8f);
                        l(3.6f, -3.6f, 5.8f, -1.8f);
                        l(-4.6f, 4.6f, -6.2f, 6.6f);
                        l(-6.2f, 6.6f, -2.4f, 6.4f);
                        break;
                    case I::Undo:
                    case I::Reopen: {
                        // A circular arrow. Undo turns back to the left;
                        // reopen comes round the other way.
                        const float d = *drawn == I::Undo ? -1.0f : 1.0f;
                        afterhours::draw_ring_segment(
                            cx, cy + 0.6f * u, 4.6f * u, 5.9f * u,
                            -60.0f, 240.0f, 28, ink);
                        l(d * 5.9f, -4.8f, d * 1.8f, -4.8f);
                        l(d * 5.9f, -4.8f, d * 5.9f, -0.8f);
                        break;
                    }
                }
            } else {
                afterhours::draw_circle_lines(static_cast<int>(cx),
                                              static_cast<int>(cy), s, ink);
            }
        });
    }
    div(*ctx_, mk(*at.parent, next_id_++), cfg);
    return px;
}

inline float Renderer::link_text(const std::string& label,
                                 const std::string& href, float w, Place at,
                                 Color ground, TextStyle style) {
    const std::string url = el::resolve_href(href, h_.origin, h_.session_page);
    if (url.empty()) {
        style.ink = dimmed(theme::text_secondary(), ground, 0.0f);
        return text_block(label, w, style, at, "element_link_dead");
    }
    style.ink = ink_on(theme::link(), ground);
    const float h = text_block(label, w, style, {}, "element_link");
    if (!drawing() || at.parent == nullptr) return h;
    // One line on the button itself; wrapped links keep the block inside it.
    const bool one_line = h <= style.line_h + 0.5f;
    auto cfg = hanabi::ui::built_config(ComponentConfig{}
                   .with_size(ComponentSize{pixels(w), pixels(h)})
                   .with_transparent_bg()
                   .with_custom_hover_bg(theme::hover_over(ground))
                   .with_corner_radius(4.0f)
                   .with_flex_direction(FlexDirection::Column)
                   .with_cursor(afterhours::ui::CursorType::Pointer)
                   .with_debug_name("element_link_button"));
    if (one_line)
        cfg.with_label(words_of(label))
                  .with_text_inset(0.0f, 0.0f)
                  .with_custom_text_color(style.ink)
                  .with_font_size(style.px)
                  .with_font_weight(style.weight)
                  .with_alignment(style.align == TextAlignment::Right
                                      ? TextAlignment::Right
                                      : TextAlignment::Left)
                  .with_text_overflow(TextOverflow::Ellipsis);
    // The block measured this line in the code face where the style asked
    // for it; the button used to draw it in the chrome face anyway.
    if (one_line && style.mono) cfg.with_font("mono", style.px);
    if (at.top || at.left)
        cfg.with_margin(
            Margin{.top = pixels(at.top), .left = pixels(at.left)});
    auto hit = button(*ctx_, mk(*at.parent, next_id_++), cfg);
    if (!one_line)
        text_block(label, w, style, {&hit.ent(), 0.0f, 0.0f}, "element_link");
    if (hit && h_.open_url) h_.open_url(url);
    return h;
}

// ---- containers, text and status (EL-3)
// ---------------------------------------
//
// The ⓘ mark: blank text draws none, and pressing it opens its words under
// the title rather than hiding them in a hover this transcript cannot show
// yet. Nothing a person must know lives there, by the schema's own rule.

namespace detail_ui {
inline std::string info_text(const el::Node& n) {
    const el::Json& v = el::prop(n, "info");
    std::string out =
        v.is_string() ? v.get<std::string>() : el::field_string(v, "text");
    const std::size_t first = out.find_first_not_of(" \t\n");
    return first == std::string::npos ? std::string() : out;
}
inline float gap_of(const el::Node& n, float fallback = 8.0f) {
    const std::string g = el::prop_string(n, "gap");
    return g == "sm" ? 4.0f : g == "md" ? 8.0f : g == "lg" ? 14.0f : fallback;
}
}  // namespace detail_ui

inline float Renderer::container(const el::Planned& p, float w, Place at,
                                 Color ground, float dim) {
    const std::string& t = p.node.type;
    if (t == "std/Stack") return stack(p, w, at, ground, dim);
    if (t == "std/Card" || t == "std/ClickableCard") {
        const bool clickable = t == "std/ClickableCard";
        const std::string tone = el::prop_string(p.node, "tone");
        // A toned container wears its tone at the filed 22%. A card with
        // no tone isn't a grey slab: it's the bot surface at half strength
        // over the ground, which is what the reference's card composites
        // to in both themes.
        const bool neutral = tone.empty() || tone == "neutral";
        const Color fill =
            neutral ? theme::over_opacity(theme::roles().bot, ground, 0.50)
                    : tint(tone_color(tone),
                           static_cast<float>(
                               theme::opacity::kElementContainerTone),
                           ground);
        const float pad = 12.0f;
        const float inner = std::max(40.0f, w - 2 * pad);
        const std::string title = el::prop_string(p.node, "title");
        const std::string subtitle = el::prop_string(p.node, "subtitle");
        const std::string info = detail_ui::info_text(p.node);
        const std::string info_slot = slot(p, "info");
        const bool info_open = st_.toggled[info_slot];
        const auto content = [&](Entity* parent) {
            float y = 0.0f;
            const auto step = [&](float h, float gap) {
                if (h > 0) y += (y > 0 ? gap : 0.0f) + h;
            };
            if (!title.empty()) {
                TextStyle s{theme::type::TITLE,
                            dimmed(theme::text_primary(), fill, dim),
                            Weight::SemiBold, line_h_for(theme::type::TITLE)};
                // A nested title is held to AA on the fill it sits on.
                s.ink = ink_on(s.ink, fill);
                if (parent && !info.empty()) {
                    const float th = text_block(title, inner - 22.0f, s, {},
                                                "element_card_title");
                    Entity* row =
                        box({parent, y > 0 ? 8.0f : 0.0f, 0}, inner, th,
                            FlexDirection::Row, "element_card_head");
                    text_block(title, inner - 22.0f, s, {row, 0, 0},
                               "element_card_title");
                    auto cfg =
                        hanabi::ui::built_config(ComponentConfig{}
                            .with_label("i")
                            .with_size(
                                ComponentSize{pixels(22.0f), pixels(22.0f)})
                            .with_text_inset(0.0f, 0.0f)
                            .with_transparent_bg()
                            .with_custom_hover_bg(theme::hover_over(fill))
                            .with_corner_radius(11.0f)
                            .with_custom_text_color(theme::text_secondary())
                            .with_font_size(theme::type::SM)
                            .with_alignment(TextAlignment::Center)
                            .with_cursor(afterhours::ui::CursorType::Pointer)
                            .with_debug_name("element_info"));
                    if (button(*ctx_, mk(*row, next_id_++), cfg)) {
                        st_.toggled[info_slot] = !info_open;
                        changed();
                    }
                    step(th, 8.0f);
                } else {
                    step(text_block(title, info.empty() ? inner : inner - 22.0f,
                                    s, {parent, y > 0 ? 8.0f : 0.0f, 0},
                                    "element_card_title"),
                         8.0f);
                }
            }
            if (!subtitle.empty())
                step(text_block(subtitle, inner,
                                {theme::type::CAPTION,
                                 dimmed(theme::text_secondary(), fill, dim),
                                 Weight::Regular,
                                 line_h_for(theme::type::CAPTION)},
                                {parent, y > 0 ? 2.0f : 0.0f, 0},
                                "element_card_subtitle"),
                     2.0f);
            if (info_open && !info.empty())
                step(text_block(info, inner, supporting(fill, dim),
                                {parent, y > 0 ? 4.0f : 0.0f, 0},
                                "element_info_text"),
                     4.0f);
            return y;
        };
        // Head and children are two boxes so the gap between them is exact.
        const float head_h = content(nullptr);
        // Six between the pieces, whatever the token sheet's 8 says about
        // the reference's own cards: the film's card spends 6, and at 8
        // every piece after the badges sat a little lower than the last.
        const float kids_h = column(p, inner, nullptr, fill, 6.0f, dim);
        const float note_h = not_live_root_ && p.path.empty()
                                 ? line_h_for(theme::type::CAPTION)
                                 : 0.0f;
        const float inner_h = head_h +
                              (head_h > 0 && kids_h > 0 ? 6.0f : 0.0f) +
                              kids_h + (note_h ? 4.0f + note_h : 0.0f);
        const float h = inner_h + 2 * pad;
        if (!drawing() || at.parent == nullptr) return h;
        const std::string border_style = el::prop_string(p.node, "borderStyle");
        const std::string border_weight =
            el::prop_string(p.node, "borderWeight");
        const std::string border_tone = el::prop_string(p.node, "borderTone");
        const bool ordered = !border_style.empty() || !border_weight.empty() ||
                             !border_tone.empty();
        const Color edge =
            ordered ? tint(tone_color(border_tone.empty() ? tone : border_tone),
                           0.50f, ground)
                    : hairline(ground);
        const float edge_w = border_weight == "thick"    ? 3.0f
                             : border_weight == "medium" ? 2.0f
                                                         : 1.0f;
        const bool dashed = border_style == "dashed" ||
                            border_style == "dotted" ||
                            border_style == "dash-dot";
        // Dashed [6,4], dotted [1,3], dash-dot [6,3,1,3], at the ordered
        // weight.
        std::function<void(RectangleType)> edge_draw;
        if (dashed)
            edge_draw = [border_style, edge, edge_w](RectangleType r) {
                std::vector<float> pat = border_style == "dotted"
                                             ? std::vector<float>{1, 3}
                                         : border_style == "dash-dot"
                                             ? std::vector<float>{6, 3, 1, 3}
                                             : std::vector<float>{6, 4};
                const auto run = [&](float x1, float y1, float x2, float y2) {
                    const float len = std::hypot(x2 - x1, y2 - y1);
                    float d = 0.0f;
                    std::size_t i = 0;
                    while (d < len) {
                        const float seg =
                            std::min(pat[i % pat.size()], len - d);
                        if (i % 2 == 0)
                            afterhours::draw_line_ex(
                                afterhours::vec2{x1 + (x2 - x1) * d / len,
                                                 y1 + (y2 - y1) * d / len},
                                afterhours::vec2{
                                    x1 + (x2 - x1) * (d + seg) / len,
                                    y1 + (y2 - y1) * (d + seg) / len},
                                edge_w, edge);
                        d += seg;
                        ++i;
                    }
                };
                run(r.x, r.y, r.x + r.width, r.y);
                run(r.x + r.width, r.y, r.x + r.width, r.y + r.height);
                run(r.x + r.width, r.y + r.height, r.x, r.y + r.height);
                run(r.x, r.y + r.height, r.x, r.y);
            };
        Entity* root =
            box(at, w, h, FlexDirection::Column,
                clickable ? "element_clickable_card" : "element_card", fill,
                12.0f, dashed ? std::nullopt : std::optional<Color>(edge),
                edge_w, std::move(edge_draw));
        Entity* inside = box({root, pad, pad}, inner, inner_h,
                             FlexDirection::Column, "element_card_inside");
        if (head_h > 0) {
            Entity* head = box({inside, 0, 0}, inner, head_h,
                               FlexDirection::Column, "element_card_head_box");
            content(head);
        }
        if (kids_h > 0) {
            Entity* kids =
                box({inside, head_h > 0 ? 6.0f : 0.0f, 0}, inner, kids_h,
                    FlexDirection::Column, "element_card_children");
            column(p, inner, kids, fill, 6.0f, dim);
        }
        if (note_h)
            text_block("Not live in this session.", inner,
                       {theme::type::CAPTION, theme::text_secondary(),
                        Weight::Regular, note_h},
                       {inside, 4, 0}, "element_not_live");
        if (clickable && root) {
            // Buttons inside keep their own presses because they draw after
            // this listener's box; the card acts on what is left.
            root->addComponentIfMissing<afterhours::ui::HasClickListener>(
                [](Entity&) {});
            if (root->get<afterhours::ui::HasClickListener>().down) {
                const std::string url =
                    el::resolve_href(el::prop_string(p.node, "href"), h_.origin,
                                     h_.session_page);
                if (!url.empty() && h_.open_url)
                    h_.open_url(url);
                else
                    press(p, slot(p, "card"), p.node.instance, "click",
                          el::Json::object());
            }
        }
        return h;
    }
    if (t == "std/Section") {
        const bool muted = el::prop_bool(p.node, "muted");
        const float child_dim = muted ? 0.25f : dim;
        const auto draw = [&](Entity* parent) {
            float y = 0.0f;
            if (el::prop_bool(p.node, "divider")) {
                if (parent)
                    box({parent, 0, 0}, w, 1.0f, FlexDirection::Column,
                        "element_divider", hairline(ground));
                y += 1.0f;
            }
            const std::string title = el::prop_string(p.node, "title");
            if (!title.empty()) {
                TextStyle s{theme::type::TITLE, theme::text_primary(),
                            Weight::SemiBold, line_h_for(theme::type::TITLE)};
                const float h =
                    text_block(title, w, s, {parent, y > 0 ? 8.0f : 0.0f, 0},
                               "element_section_title");
                y += (y > 0 ? 8.0f : 0.0f) + h;
            }
            const std::string sub = el::prop_string(p.node, "subtitle");
            if (!sub.empty()) {
                const float h = text_block(sub, w, supporting(ground),
                                           {parent, y > 0 ? 2.0f : 0.0f, 0},
                                           "element_section_subtitle");
                y += (y > 0 ? 2.0f : 0.0f) + h;
            }
            return y;
        };
        const float head_h = draw(nullptr);
        const float kids_h = column(p, w, nullptr, ground, 8.0f, child_dim);
        const float h =
            head_h + (head_h > 0 && kids_h > 0 ? 8.0f : 0.0f) + kids_h;
        if (!drawing() || at.parent == nullptr) return h;
        Entity* root = box(at, w, h, FlexDirection::Column, "element_section");
        if (head_h > 0)
            draw(box({root, 0, 0}, w, head_h, FlexDirection::Column,
                     "element_section_head"));
        if (kids_h > 0)
            column(p, w,
                   box({root, head_h > 0 ? 8.0f : 0.0f, 0}, w, kids_h,
                       FlexDirection::Column, "element_section_children"),
                   ground, 8.0f, child_dim);
        return h;
    }
    if (t == "std/Ask") {
        // A question and the controls that answer it, in one framed place.
        el::Planned card = p;
        card.node.type = "std/Card";
        card.node.props =
            el::Json{{"title", el::prop_string(p.node, "question")},
                     {"subtitle", el::prop_string(p.node, "detail")},
                     {"tone", "info"}};
        return container(card, w, at, ground, dim);
    }
    return column(p, w, at.parent, ground, 8.0f, dim);
}

inline std::optional<float> Renderer::intrinsic(const el::Planned& p,
                                                Color ground) {
    const std::string& t = p.node.type;
    if (p.rung != el::Rung::Native) return std::nullopt;
    if (t == "std/Badge") {
        float w = 0;
        badge(el::text_children(p.node), el::prop_string(p.node, "tone"), {},
              ground, &w);
        return w + (detail_ui::info_text(p.node).empty() ? 0.0f : 18.0f);
    }
    if (t == "std/Icon") return 18.0f;
    if (t == "std/Kbd" || t == "std/StatusDot" || t == "std/Link" ||
        t == "std/Timer" || t == "std/Text" || t == "std/Heading" ||
        t == "std/Spinner") {
        // One line at its natural width, capped by the caller.
        const std::string s =
            t == "std/Link" ? el::prop_string(p.node, "label")
            : t == "std/StatusDot" || t == "std/Timer" || t == "std/Spinner"
                ? el::prop_string(p.node, "label") + " 00000"
            : t == "std/Kbd" ? el::prop_string(p.node, "keys") + "    "
                             : el::text_children(p.node);
        if (s.find('\n') != std::string::npos) return std::nullopt;
        // In the face and at the size the piece draws, not in body text for
        // everything: a heading was allocated a 13pt width for 20pt type,
        // and code, timers and keycaps were measured proportionally.
        const std::string type = el::prop_string(p.node, "type");
        const bool mono = t == "std/Kbd" || t == "std/Timer" ||
                          (t == "std/Text" &&
                           (type == "code" || el::prop_bool(p.node, "numeric")));
        if (mono) {
            const float pt = t == "std/Kbd"    ? theme::type::KEYCAP_PT
                             : t == "std/Timer" ? theme::type::BODY_PT
                             : type == "large"  ? theme::type::HEADING_PT
                             : type == "code" || type == "label" ||
                                       type == "supporting"
                                 ? theme::type::SM_PT
                                 : theme::type::BODY_PT;
            const bool code = t == "std/Kbd" || type == "code";
            return std::ceil(theme::text_px_mono(
                       words_of(s), code ? theme::type::code_points(pt)
                                         : theme::type::mono_points(pt))) +
                   18.0f;
        }
        if (t == "std/Heading") {
            const int level = el::prop_int(p.node, "level", 1, 6, 3);
            return std::ceil(theme::text_px(
                       words_of(s), theme::type::transcript_heading(level),
                       level <= 2 ? Weight::Bold : Weight::SemiBold)) +
                   18.0f;
        }
        return std::ceil(theme::text_px(words_of(s), theme::type::BODY)) +
               18.0f;
    }
    if (t == "std/Actions" || t == "std/Menu") return std::nullopt;
    return std::nullopt;
}

inline float Renderer::stack(const el::Planned& p, float w, Place at,
                             Color ground, float dim) {
    const float gap = detail_ui::gap_of(p.node);
    // Filters hide tagged children: an enclosing Tabs or Toggle already chose
    // which pieces reach here, so a stack draws what it was given.
    if (el::prop_string(p.node, "direction") != "row") {
        const float h = column(p, w, nullptr, ground, gap, dim);
        if (!drawing() || at.parent == nullptr) return h;
        column(p, w, box(at, w, h, FlexDirection::Column, "element_stack"),
               ground, gap, dim);
        return h;
    }
    // A wrapping row. Natural widths first, the rest share what is left, and
    // a child that cannot fit starts the next line.
    const std::string justify = el::prop_string(p.node, "justify");
    const bool dots = el::prop_string(p.node, "separator") == "dot";
    std::vector<std::vector<std::pair<std::size_t, float>>> lines;
    {
        std::vector<std::pair<std::size_t, float>> line;
        float used = 0.0f;
        std::size_t flexible = 0;
        for (std::size_t i = 0; i < p.children.size(); ++i) {
            const auto natural = intrinsic(p.children[i], ground);
            float cw = natural ? std::min(*natural, w) : -1.0f;
            if (cw < 0) ++flexible;
            const float need =
                (cw < 0 ? 120.0f : cw) + (line.empty() ? 0.0f : gap);
            if (!line.empty() && used + need > w && flexible <= 1) {
                lines.push_back(line);
                line.clear();
                used = 0.0f;
                flexible = cw < 0 ? 1 : 0;
            }
            used += (cw < 0 ? 120.0f : cw) + (line.empty() ? 0.0f : gap);
            line.emplace_back(i, cw);
        }
        if (!line.empty()) lines.push_back(line);
        for (auto& l : lines) {
            float fixed = gap * static_cast<float>(l.size() - 1);
            std::size_t flex = 0;
            for (auto& [i, cw] : l) {
                (void) i;
                if (cw < 0)
                    ++flex;
                else
                    fixed += cw;
            }
            const float share =
                flex ? std::max(60.0f, (w - fixed) / static_cast<float>(flex))
                     : 0.0f;
            for (auto& [i, cw] : l) {
                (void) i;
                if (cw < 0) cw = share;
            }
        }
    }
    const auto draw = [&](Entity* parent) {
        float y = 0.0f;
        for (std::size_t li = 0; li < lines.size(); ++li) {
            float line_h = 0.0f;
            for (auto& [i, cw] : lines[li])
                line_h =
                    std::max(line_h, piece(p.children[i], cw, {}, ground, dim));
            if (parent) {
                float used = 0.0f;
                for (auto& [i, cw] : lines[li]) {
                    (void) i;
                    used += cw;
                }
                used += gap * static_cast<float>(lines[li].size() - 1);
                float lead = justify == "end" ? std::max(0.0f, w - used)
                             : justify == "center"
                                 ? std::max(0.0f, (w - used) / 2)
                                 : 0.0f;
                const float between =
                    justify == "between" && lines[li].size() > 1
                        ? std::max(gap,
                                   (w - (used - gap * (lines[li].size() - 1))) /
                                       static_cast<float>(lines[li].size() - 1))
                        : gap;
                Entity* row = box({parent, li ? gap : 0.0f, 0}, w, line_h,
                                  FlexDirection::Row, "element_stack_row");
                bool first = true;
                for (auto& [i, cw] : lines[li]) {
                    if (dots && !first)
                        text_block("\xc2\xb7", 10.0f, supporting(ground),
                                   {row, 0, between / 2}, "element_stack_dot");
                    piece(p.children[i], cw, {row, 0, first ? lead : between},
                          ground, dim);
                    first = false;
                }
            }
            y += (li ? gap : 0.0f) + line_h;
        }
        return y;
    };
    const float h = draw(nullptr);
    if (!drawing() || at.parent == nullptr) return h;
    draw(box(at, w, h, FlexDirection::Column, "element_stack"));
    return h;
}

inline float Renderer::text_kind(const el::Planned& p, float w, Place at,
                                 Color ground, float dim) {
    const std::string& t = p.node.type;
    if (t == "std/Heading") {
        const int level = el::prop_int(p.node, "level", 1, 6, 3);
        const float px = theme::type::transcript_heading(level);
        TextStyle s{px, dimmed(theme::text_primary(), ground, dim),
                    level <= 2 ? Weight::Bold : Weight::SemiBold,
                    line_h_for(px)};
        return text_block(el::text_children(p.node), w, s, at,
                          "element_heading");
    }
    if (t == "std/Text") {
        const std::string type = el::prop_string(p.node, "type");
        // Points until the face is known: code and numeric text size in the
        // code face's own metrics, so converting early would hand the mono
        // face the chrome ratio it used to draw small under.
        float pt = theme::type::BODY_PT;
        Color ink = theme::text_primary();
        Weight weight = Weight::Regular;
        bool mono = false;
        if (type == "large")
            pt = theme::type::HEADING_PT;
        else if (type == "label") {
            pt = theme::type::SM_PT;
            ink = theme::text_secondary();
            weight = Weight::Medium;
        } else if (type == "supporting") {
            pt = theme::type::SM_PT;
            ink = theme::text_secondary();
        } else if (type == "code") {
            pt = theme::type::SM_PT;
            mono = true;
        }
        const std::string color = el::prop_string(p.node, "color");
        if (color == "secondary")
            ink = theme::text_secondary();
        else if (color == "accent")
            ink = ink_on(theme::accent(), ground);
        else if (color == "primary")
            ink = theme::text_primary();
        const std::string wgt = el::prop_string(p.node, "weight");
        // An explicit normal beats a label's medium.
        if (wgt == "normal")
            weight = Weight::Regular;
        else if (wgt == "medium")
            weight = Weight::Medium;
        else if (wgt == "semibold")
            weight = Weight::SemiBold;
        else if (wgt == "bold")
            weight = Weight::Bold;
        const float px = theme::type::points(pt);
        TextStyle s{px, dimmed(ink, ground, dim), weight, line_h_for(px)};
        s.max_lines = el::prop(p.node, "maxLines").is_null()
                          ? 0
                          : el::prop_int(p.node, "maxLines", 1, 10, 0);
        s.strike = el::prop_bool(p.node, "strike");
        if (mono || el::prop_bool(p.node, "numeric")) s = in_mono(s, pt, mono);
        return text_block(el::text_children(p.node), w, s, at, "element_text");
    }
    if (t == "std/Markdown") {
        const std::string text = words_of(el::text_children(p.node));
        if (text.empty() || !h_.markdown_h)
            return text_block(text, w, body(ground, dim), at,
                              "element_markdown");
        const float h = h_.markdown_h(text, w);
        if (drawing() && at.parent) {
            Entity* root =
                box(at, w, h, FlexDirection::Column, "element_markdown");
            h_.markdown(*ctx_, *root, text, w);
        }
        return h;
    }
    if (t == "std/Callout") {
        const Color c = tone_color(el::prop_string(p.node, "tone"));
        const Color fill = tint(c, 0.12f, ground);
        const float pad = 10.0f, bar = 3.0f;
        const float inner = std::max(40.0f, w - bar - 2 * pad);
        const std::string title = el::prop_string(p.node, "title");
        const std::string words = el::text_children(p.node);
        const el::Json& action = el::prop(p.node, "action");
        const auto draw = [&](Entity* parent) {
            float y = 0.0f;
            if (!title.empty()) {
                TextStyle s{theme::type::BODY, ink_on(c, fill),
                            Weight::SemiBold, line_h_for(theme::type::BODY)};
                y += text_block(title, inner, s, {parent, 0, 0},
                                "element_callout_title");
            }
            if (!words.empty()) {
                // No title: the words stand in its place.
                const float h = text_block(words, inner, body(fill, dim),
                                           {parent, y > 0 ? 2.0f : 0.0f, 0},
                                           "element_callout_text");
                y += (y > 0 ? 2.0f : 0.0f) + h;
            }
            if (action.is_object()) {
                el::Json b = action;
                b["id"] = "action";
                const float h = button_row(
                    p, {b}, inner, {parent, y > 0 ? 8.0f : 0.0f, 0}, fill);
                y += (y > 0 ? 8.0f : 0.0f) + h;
            }
            return y;
        };
        const float inner_h = draw(nullptr);
        const float h = inner_h + 2 * pad;
        if (!drawing() || at.parent == nullptr) return h;
        Entity* root = box(at, w, h, FlexDirection::Row, "element_callout",
                           fill, 6.0f, tint(c, 0.35f, ground));
        box({root, 0, 0}, bar, h, FlexDirection::Column, "element_callout_bar",
            c);
        draw(box({root, pad, pad}, inner, inner_h, FlexDirection::Column,
                 "element_callout_inside"));
        return h;
    }
    if (t == "std/KeyValue") {
        const el::Json& pairs = el::prop(p.node, "pairs");
        const el::Json& rows = el::prop(p.node, "rows");
        std::vector<std::pair<std::string, el::Json>> items;
        if (pairs.is_array())
            for (const el::Json& pair : pairs)
                if (pair.is_array() && pair.size() >= 2 && pair[0].is_string())
                    items.emplace_back(pair[0].get<std::string>(), pair[1]);
        float label_w = 0.0f;
        for (const auto& [label, value] : items) {
            (void) value;
            label_w = std::max(
                label_w, theme::text_px(words_of(label), theme::type::BODY));
        }
        label_w = std::min(std::ceil(label_w) + 12.0f, w * 0.45f);
        const std::string title = el::prop_string(p.node, "title");
        const auto row_for = [&](const std::string& label,
                                 std::size_t index) -> const el::Json* {
            // rows add to a label's first pair only.
            for (std::size_t i = 0; i < index; ++i)
                if (items[i].first == label) return nullptr;
            if (rows.is_array())
                for (const el::Json& r : rows)
                    if (el::field_string(r, "label") == label) return &r;
            return nullptr;
        };
        const auto draw = [&](Entity* parent) {
            float y = 0.0f;
            if (!title.empty()) {
                TextStyle s{theme::type::SM, theme::text_secondary(),
                            Weight::SemiBold, line_h_for(theme::type::SM)};
                y += text_block(title, w, s, {parent, 0, 0},
                                "element_keyvalue_title") +
                     4.0f;
            }
            for (std::size_t i = 0; i < items.size(); ++i) {
                const auto& [label, value] = items[i];
                const el::Json* extra = row_for(label, i);
                std::string shown = value.is_null() ? "\xe2\x80\x94"
                                    : value.is_boolean()
                                        ? (value.get<bool>() ? "yes" : "no")
                                        : el::string_of(value);
                const std::string detail =
                    extra ? el::field_string(*extra, "detail") : "";
                const el::Json badge_v =
                    extra ? el::field(*extra, "badge") : el::Json();
                const bool badge_is_value =
                    badge_v.is_object() &&
                    el::field_string(badge_v, "label") == shown;
                const float value_w = std::max(40.0f, w - label_w);
                TextStyle vs = body(ground, dim);
                vs.weight = Weight::Medium;
                float row_h = badge_is_value
                                  ? badge_h() + 1.0f
                                  : text_block(shown, value_w, vs, {}, "x");
                if (!detail.empty())
                    row_h +=
                        2.0f + text_block(detail, value_w,
                                          supporting(ground, dim), {}, "x");
                row_h = std::max(row_h, line_h_for(theme::type::BODY));
                if (parent) {
                    Entity* row =
                        box({parent, i || y ? 3.0f : 0.0f, 0}, w, row_h,
                            FlexDirection::Row, "element_keyvalue_row");
                    text_block(label, label_w,
                               {theme::type::BODY,
                                dimmed(theme::text_secondary(), ground, dim),
                                Weight::Regular, line_h_for(theme::type::BODY)},
                               {row, 0, 0}, "element_keyvalue_label");
                    Entity* cell =
                        box({row, 0, 0}, value_w, row_h, FlexDirection::Column,
                            "element_keyvalue_value_box");
                    const std::string href =
                        extra ? el::field_string(*extra, "href") : "";
                    const el::Json person =
                        extra ? el::field(*extra, "person") : el::Json();
                    float cy = 0.0f;
                    if (badge_is_value) {
                        badge(shown, el::field_string(badge_v, "tone"),
                              {cell, 0, 0}, ground);
                        cy = badge_h() + 1.0f;
                    } else if (person.is_object()) {
                        Entity* line =
                            box({cell, 0, 0}, value_w, 20.0f,
                                FlexDirection::Row, "element_keyvalue_person");
                        const std::string name =
                            el::field_string(person, "name");
                        box({line, 0, 0}, 20.0f, 20.0f, FlexDirection::Column,
                            "element_face",
                            tint(theme::accent(), 0.25f, ground), 10.0f);
                        text_block(shown, value_w - 26.0f, vs, {line, 0, 6.0f},
                                   "element_keyvalue_value");
                        (void) name;
                        cy = 20.0f;
                    } else if (!href.empty()) {
                        cy = link_text(shown, href, value_w, {cell, 0, 0},
                                       ground, vs);
                    } else {
                        cy = text_block(shown, value_w, vs, {cell, 0, 0},
                                        "element_keyvalue_value");
                    }
                    if (!detail.empty())
                        text_block(detail, value_w, supporting(ground, dim),
                                   {cell, 2.0f, 0}, "element_keyvalue_detail");
                    (void) cy;
                    const el::Json button_v =
                        extra ? el::field(*extra, "button") : el::Json();
                    if (button_v.is_object() && !p.node.instance.empty()) {
                        el::Json b = button_v;
                        // The row rides the payload the way the web sends it.
                        button_row(p, {b}, 120.0f, {row, 0, 8.0f}, ground,
                                   "click");
                    }
                }
                y += (i || y ? 3.0f : 0.0f) + row_h;
            }
            return y;
        };
        const float h = draw(nullptr);
        if (!drawing() || at.parent == nullptr) return h;
        draw(box(at, w, h, FlexDirection::Column, "element_keyvalue"));
        return h;
    }
    if (t == "std/List") {
        const el::Json& items = el::prop(p.node, "items");
        const bool ordered = el::prop_bool(p.node, "ordered");
        const auto draw = [&](Entity* parent) {
            float y = 0.0f;
            if (items.is_array())
                for (std::size_t i = 0; i < items.size(); ++i) {
                    const std::string item = el::string_of(items[i]);
                    const float h =
                        text_block(item, w - 14.0f, body(ground, dim), {}, "x");
                    if (parent) {
                        Entity* row =
                            box({parent, i ? 2.0f : 0.0f, 0}, w, h,
                                FlexDirection::Row, "element_list_row");
                        text_block(ordered ? std::to_string(i + 1) + "."
                                           : "\xe2\x80\xa2",
                                   14.0f, supporting(ground, dim), {row, 0, 0},
                                   "element_list_mark");
                        text_block(item, w - 14.0f, body(ground, dim),
                                   {row, 0, 0}, "element_list_item");
                    }
                    y += (i ? 2.0f : 0.0f) + h;
                }
            return y;
        };
        const float h = draw(nullptr);
        if (!drawing() || at.parent == nullptr) return h;
        draw(box(at, w, h, FlexDirection::Column, "element_list"));
        return h;
    }
    if (t == "std/Badge") {
        float bw = 0.0f;
        badge(el::text_children(p.node), el::prop_string(p.node, "tone"), {},
              ground, &bw);
        const std::string info = detail_ui::info_text(p.node);
        if (!drawing() || at.parent == nullptr) return badge_h() + 1.0f;
        Entity* row =
            box(at, std::min(w, bw + (info.empty() ? 0.0f : 20.0f)), badge_h(),
                FlexDirection::Row, "element_badge_row");
        badge(el::text_children(p.node), el::prop_string(p.node, "tone"),
              {row, 0, 0}, ground);
        if (!info.empty())
            text_block("i", 18.0f, supporting(ground), {row, 0, 2.0f},
                       "element_info");
        return badge_h() + 1.0f;
    }
    if (t == "std/Divider") {
        const std::string label = el::prop_string(p.node, "label");
        const float h = label.empty() ? 9.0f : 18.0f;
        if (!drawing() || at.parent == nullptr) return h;
        if (label.empty()) {
            box(at, w, h, FlexDirection::Column, "element_divider",
                std::nullopt, 0.0f, std::nullopt, 1.0f,
                [ground](RectangleType r) {
                    afterhours::draw_rectangle(
                        RectangleType{r.x, r.y + r.height / 2, r.width, 1.0f},
                        hairline(ground));
                });
            return h;
        }
        const float lw =
            std::ceil(theme::text_px(words_of(label), theme::type::SM)) + 16.0f;
        Entity* row = box(at, w, h, FlexDirection::Row, "element_divider");
        const float side = std::max(0.0f, (w - lw) / 2);
        const auto rule = [&](float x_w, float left) {
            box({row, h / 2, left}, x_w, 1.0f, FlexDirection::Column,
                "element_divider_rule", hairline(ground));
        };
        rule(side, 0.0f);
        TextStyle s = supporting(ground);
        s.align = TextAlignment::Center;
        text_block(label, lw, s, {row, 0, 0}, "element_divider_label");
        rule(side, 0.0f);
        return h;
    }
    if (t == "std/Link") {
        const std::string href = el::prop_string(p.node, "href");
        std::string label = el::prop_string(p.node, "label");
        if (label.empty()) label = href;
        return link_text(label, href, w, at, ground, body(ground, dim));
    }
    return text_block(p.node.own.value_or(""), w, body(ground, dim), at,
                      "element_text");
}

// ---- buttons and controls (EL-2's faces)
// -------------------------------------

namespace detail_ui {
inline std::vector<el::Json> objects(const el::Json& v, std::size_t cap = 100) {
    std::vector<el::Json> out;
    if (v.is_array())
        for (const auto& x : v) {
            if (x.is_object() && out.size() < cap) out.push_back(x);
        }
    return out;
}
inline std::string lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c += 32;
    return s;
}
}  // namespace detail_ui

inline float Renderer::button_row(const el::Planned& p,
                                  const std::vector<el::Json>& buttons, float w,
                                  Place at, Color ground,
                                  const std::string& event) {
    if (buttons.empty()) return 0;
    const std::string control_slot = slot(p, event);
    const el::Press state = press_state(control_slot);
    const bool sent = state.state == el::PressState::Sent ||
                      state.state == el::PressState::Sending;
    // Confirm dialog, held inline: same button/revision/row because slot is.
    std::string& pending = st_.choice[control_slot + "|confirm"];
    struct Item {
        el::Json b;
        float w;
    };
    std::vector<std::vector<Item>> lines;
    std::vector<Item> line;
    float used = 0;
    std::string disabled_reason;
    for (auto& b : buttons) {
        if (disabled_reason.empty() && el::field_bool(b, "disabled"))
            disabled_reason = el::field_string(b, "disabledReason");
        std::string label = el::field_bool(b, "iconOnly")
                                ? ""
                                : words_of(el::field_string(b, "label"));
        float bw =
            label.empty()
                ? 28.0f
                : std::min(
                      w,
                      std::ceil(theme::text_px(label, theme::type::DESIGN_BUTTON, Weight::Medium)) +
                          24.0f +
                          (!el::field_string(b, "icon").empty() ? 16 : 0));
        if (!line.empty() && used + 8 + bw > w) {
            lines.push_back(line);
            line.clear();
            used = 0;
        }
        used += (line.empty() ? 0 : 8) + bw;
        line.push_back({b, bw});
    }
    if (!line.empty()) lines.push_back(line);
    float h = lines.size() * action_h() + (lines.size() - 1) * 8.0f;
    const el::Json* confirm_b = nullptr;
    for (auto& b : buttons)
        if (!pending.empty() && el::field_string(b, "id") == pending &&
            el::field(b, "confirm").is_object())
            confirm_b = &b;
    float confirm_h = 0;
    if (confirm_b) {
        auto c = el::field(*confirm_b, "confirm");
        confirm_h = 8 +
                    text_block(el::field_string(c, "title").empty()
                                   ? el::field_string(c, "text")
                                   : el::field_string(c, "title") + "\n" +
                                         el::field_string(c, "text"),
                               w - 20, body(ground), {}, "x") +
                    8 + action_h() + 16;
    }
    float note_h = press_note(state, w, {}, ground);
    float reason_h =
        disabled_reason.empty()
            ? 0
            : text_block(disabled_reason, w, supporting(ground), {}, "x");
    float total = h + confirm_h + (note_h ? 4 + note_h : 0) +
                  (reason_h ? 4 + reason_h : 0);
    if (!drawing() || !at.parent) return total;
    Entity* root = box(at, w, total, FlexDirection::Column, "element_actions");
    bool first_line = true;
    auto act = [&](const el::Json& b) {
        std::string url = el::resolve_href(el::field_string(b, "href"),
                                           h_.origin, h_.session_page);
        if (!url.empty()) {
            if (h_.open_url) h_.open_url(url);
            return;
        }
        if (const auto* mapped =
                p.node.button_event(el::field_string(b, "id"))) {
            press(p, control_slot, mapped->instance, mapped->event,
                  mapped->payload);
            return;
        }
        el::Json payload = el::Json::object();
        if (p.node.type == "std/KeyValue" || event == "row_action" ||
            b.contains("_payload"))
            payload = b.value("_payload", el::Json::object());
        else if (p.node.type != "std/Callout")
            payload["id"] = el::field_string(b, "id");
        if (press(p, control_slot, p.node.instance, event, payload) &&
            el::field_bool(b, "hideCardOnSend"))
            st_.hidden.insert(facts_.instance);
    };
    for (auto& l : lines) {
        Entity* row = box({root, first_line ? 0.0f : 8.0f, 0}, w, action_h(),
                          FlexDirection::Row, "element_button_row");
        first_line = false;
        bool first = true;
        for (auto& it : l) {
            auto& b = it.b;
            std::string tone = el::field_string(b, "tone");
            // Filled for primary and danger, a ghost for everything else:
            // the reference's secondary has no fill or border at rest and
            // only washes under the pointer.
            const bool filled = tone == "primary" || tone == "danger";
            Color fill = tone == "primary"  ? theme::button_primary()
                         : tone == "danger" ? theme::destructive()
                                            : ground;
            Color ink = filled ? ink_on(Color{255, 255, 255, 255}, fill)
                               : theme::text_primary();
            bool dis = el::field_bool(b, "disabled") || sent ||
                       (!live_controls() &&
                        el::resolve_href(el::field_string(b, "href"), h_.origin,
                                         h_.session_page)
                            .empty());
            if (dis) {
                // The filed disabled opacities, applied once. The config
                // doesn't also say disabled, because the library darkens
                // disabled label text by another half and the primary
                // vanished into its own fill; the press is refused below.
                if (filled) {
                    fill = tint(fill,
                                static_cast<float>(
                                    theme::opacity::kDisabledFilledFill),
                                ground);
                    ink = tint(ink,
                               static_cast<float>(
                                   theme::opacity::kDisabledFilledLabel),
                               fill);
                } else {
                    ink = tint(ink,
                               static_cast<float>(
                                   theme::opacity::kDisabledUnfilledContent),
                               ground);
                }
            }
            std::string label = el::field_bool(b, "iconOnly")
                                    ? ""
                                    : words_of(el::field_string(b, "label"));
            auto cfg =
                hanabi::ui::built_config(ComponentConfig{}
                    .with_label(label)
                    .with_size(ComponentSize{pixels(it.w), pixels(action_h())})
                    .with_text_inset(0, 0)
                    .with_custom_background(fill)
                    .with_custom_hover_bg(dis ? fill : theme::hover_over(fill))
                    .with_corner_radius(6)
                    .with_custom_text_color(ink)
                    .with_font_size(theme::type::DESIGN_BUTTON)
                    // The design action is 11 medium filled or not; the
                    // measure above reads the same weight.
                    .with_font_weight(Weight::Medium)
                    .with_alignment(TextAlignment::Center)
                    .with_cursor(dis ? afterhours::ui::CursorType::Default
                                     : afterhours::ui::CursorType::Pointer)
                    .with_debug_name(
                        "element_button_" +
                        sanitized(el::field_string(b, "id").empty()
                                      ? label
                                      : el::field_string(b, "id"))));
            if (!first) cfg.with_margin(Margin{.left = pixels(8.0f)});
            first = false;
            auto hit = button(*ctx_, mk(*row, next_id_++), cfg);
            if (!el::field_string(b, "icon").empty() && label.empty())
                icon(el::field_string(b, "icon"), ink, 16, {&hit.ent(), 4, 6});
            if (hit && !dis) {
                if (el::field(b, "confirm").is_object()) {
                    pending = el::field_string(b, "id");
                    changed();
                } else
                    act(b);
            }
        }
    }
    if (confirm_b) {
        auto c = el::field(*confirm_b, "confirm");
        Entity* d =
            box({root, 8, 0}, w, confirm_h - 8, FlexDirection::Column,
                "element_confirm_dialog",
                tint(theme::text_primary(), .06f, ground), 8, hairline(ground));
        std::string txt = el::field_string(c, "title").empty()
                              ? el::field_string(c, "text")
                              : el::field_string(c, "title") + "\n" +
                                    el::field_string(c, "text");
        text_block(txt, w - 20, body(ground), {d, 8, 10},
                   "element_confirm_text");
        Entity* row = box({d, 8, 10}, w - 20, action_h(), FlexDirection::Row,
                          "element_confirm_row");
        auto small = [&](std::string label, bool primary, float left,
                         const char* name) {
            float bw = std::ceil(theme::text_px(
                           label, theme::type::DESIGN_BUTTON, Weight::Medium)) +
                       24;
            auto cfg =
                hanabi::ui::built_config(ComponentConfig{}
                    .with_label(label)
                    .with_size(ComponentSize{pixels(bw), pixels(action_h())})
                    .with_text_inset(0, 0)
                    .with_custom_background(primary ? theme::button_primary()
                                                    : ground)
                    .with_corner_radius(6)
                    .with_custom_text_color(primary ? Color{255, 255, 255, 255}
                                                    : theme::text_primary())
                    .with_font_size(theme::type::DESIGN_BUTTON)
                    .with_font_weight(Weight::Medium)
                    .with_alignment(TextAlignment::Center)
                    .with_cursor(afterhours::ui::CursorType::Pointer)
                    .with_debug_name(name));
            if (left) cfg.with_margin(Margin{.left = pixels(left)});
            return (bool) button(*ctx_, mk(*row, next_id_++), cfg);
        };
        if (small(el::field_string(c, "confirmLabel").empty()
                      ? "Confirm"
                      : el::field_string(c, "confirmLabel"),
                  true, 0, "element_confirm_go")) {
            auto b = *confirm_b;
            pending.clear();
            act(b);
        }
        if (small(el::field_string(c, "denyLabel").empty()
                      ? "Cancel"
                      : el::field_string(c, "denyLabel"),
                  false, 8, "element_confirm_back")) {
            pending.clear();
            changed();
        }
    }
    if (reason_h)
        text_block(disabled_reason, w, supporting(ground), {root, 4, 0},
                   "element_disabled_reason");
    if (note_h) press_note(state, w, {root, 4, 0}, ground);
    return total;
}

inline float Renderer::controls(const el::Planned& p, float w, Place at,
                                Color ground, float dim) {
    const std::string& t = p.node.type;
    if (t == "std/Actions") {
        if (el::prop_bool(p.node, "hideAfterNextSend") &&
            press_state(slot(p, "click")).state == el::PressState::Sent)
            return 0;
        return button_row(p,
                          detail_ui::objects(el::prop(p.node, "buttons"), 20),
                          w, at, ground);
    }
    if (t == "std/Confirm") {
        std::string key = slot(p);
        bool declining = st_.toggled[key + "|decline"];
        auto draw = [&](Entity* parent) {
            float y = text_block(el::prop_string(p.node, "prompt"), w,
                                 body(ground, dim), {parent, 0, 0},
                                 "element_confirm_prompt");
            if (declining) {
                if (parent) {
                    Entity* root =
                        box({parent, 8, 0}, w, field_h(28.0f), FlexDirection::Column,
                            "element_decline");
                    hanabi::ui::edged_text_input(
                        *ctx_, mk(*root, next_id_++), st_.text[key + "|reason"],
                        ComponentConfig{}
                            .with_size(ComponentSize{pixels(w), pixels(field_h(28.0f))})
                            .with_custom_background(theme::panel_bg_2())
                            .with_border(theme::border(), pixels(1))
                            .with_corner_radius(6),
                        "element_decline_reason", theme::type::INPUT, "Why not? (optional)");
                    // buttons as local/teleport via Actions-like row below in
                    // parent
                }
                y += 8 + field_h(28.0f);
                std::vector<el::Json> bs = {
                    el::Json{{"id", "_decline"},
                             {"label", "Send"},
                             {"tone", "primary"}},
                    el::Json{{"id", "_back"}, {"label", "Back"}}};
                // Intercept by local state buttons drawn manually if parent
                if (parent) {
                    Entity* row = box({parent, 8, 0}, w, action_h(),
                                      FlexDirection::Row, "element_decline_row");
                    auto mkb = [&](const char* label, bool pri, float left,
                                   const char* name) {
                        auto cfg =
                            hanabi::ui::built_config(ComponentConfig{}
                                .with_label(label)
                                .with_size(
                                    ComponentSize{pixels(action_w(label, 64.0f)),
                                                  pixels(action_h())})
                                .with_text_inset(0, 0)
                                .with_custom_background(
                                    pri ? theme::button_primary() : ground)
                                .with_corner_radius(6)
                                .with_custom_text_color(
                                    pri ? Color{255, 255, 255, 255}
                                        : theme::text_primary())
                                .with_font_size(theme::type::DESIGN_BUTTON)
                                .with_font_weight(Weight::Medium)
                                .with_alignment(TextAlignment::Center)
                                .with_debug_name(name));
                        if (left)
                            cfg.with_margin(Margin{.left = pixels(left)});
                        return (bool) button(*ctx_, mk(*row, next_id_++), cfg);
                    };
                    if (mkb("Send", true, 0, "element_decline_send")) {
                        el::Json pay = el::Json::object();
                        if (!st_.text[key + "|reason"].empty())
                            pay["reason"] = st_.text[key + "|reason"];
                        press(p, key + "|press", p.node.instance, "decline",
                              pay);
                    }
                    if (mkb("Back", false, 8, "element_decline_back")) {
                        st_.toggled[key + "|decline"] = false;
                        changed();
                    }
                }
                y += 8 + action_h();
            } else if (parent) {
                Entity* row = box({parent, 8, 0}, w, action_h(), FlexDirection::Row,
                                  "element_confirm_controls");
                auto mkb = [&](std::string label, bool pri, float left,
                               const char* name) {
                    const float bw = action_w(label);
                    bool dis =
                        !live_controls() || press_state(key + "|press").state ==
                                                el::PressState::Sent;
                    auto cfg =
                        hanabi::ui::built_config(ComponentConfig{}
                            .with_label(label)
                            .with_size(ComponentSize{pixels(bw), pixels(action_h())})
                            .with_text_inset(0, 0)
                            .with_custom_background(
                                pri ? theme::button_primary()
                                    : tint(theme::text_primary(), .08f, ground))
                            .with_corner_radius(6)
                            .with_custom_text_color(
                                pri ? Color{255, 255, 255, 255}
                                    : theme::text_primary())
                            .with_font_size(theme::type::DESIGN_BUTTON)
                            .with_font_weight(Weight::Medium)
                            .with_alignment(TextAlignment::Center)
                            .with_disabled(dis)
                            .with_debug_name(name));
                    if (left)
                        cfg.with_margin(Margin{.left = pixels(left)});
                    return (bool) button(*ctx_, mk(*row, next_id_++), cfg) &&
                           !dis;
                };
                if (mkb(el::prop_string(p.node, "confirmLabel").empty()
                            ? "Confirm"
                            : el::prop_string(p.node, "confirmLabel"),
                        true, 0, "element_button_confirm"))
                    press(p, key + "|press", p.node.instance, "confirm",
                          el::Json::object());
                if (mkb(el::prop_string(p.node, "declineLabel").empty()
                            ? "Decline"
                            : el::prop_string(p.node, "declineLabel"),
                        false, 8, "element_button_decline")) {
                    st_.toggled[key + "|decline"] = true;
                    changed();
                }
                y += 8 + action_h();
            } else
                y += 8 + action_h();
            float n = press_note(press_state(key + "|press"), w, {parent, 4, 0},
                                 ground);
            if (n) y += 4 + n;
            return y;
        };
        float h = draw(nullptr);
        if (!drawing() || !at.parent) return h;
        draw(box(at, w, h, FlexDirection::Column, "element_confirm"));
        return h;
    }
    if (t == "std/Select") {
        auto opts = detail_ui::objects(el::prop(p.node, "options"), 50);
        bool multi = el::prop_bool(p.node, "multiple");
        std::string key = slot(p);
        auto& chosen = st_.selected[key];
        auto draw = [&](Entity* parent) {
            float y = 0;
            std::string prompt = el::prop_string(p.node, "prompt");
            if (prompt.empty()) prompt = "Choose";
            y += text_block(prompt, w, body(ground, dim), {parent, 0, 0},
                            "element_select_prompt");
            for (auto& o : opts) {
                std::string id = el::field_string(o, "id");
                bool on =
                    std::find(chosen.begin(), chosen.end(), id) != chosen.end();
                float rh = std::max(
                    28.0f,
                    text_block(el::field_string(o, "label"), w - 36,
                               body(ground), {}, "x") +
                        (el::field_string(o, "description").empty()
                             ? 8
                             : 2 +
                                   text_block(
                                       el::field_string(o, "description"),
                                       w - 36, supporting(ground), {}, "x") +
                                   8));
                if (parent) {
                    auto cfg =
                        hanabi::ui::built_config(ComponentConfig{}
                            .with_size(ComponentSize{pixels(w), pixels(rh)})
                            .with_margin(Margin{.top = pixels(4.0f)})
                            .with_custom_background(
                                on ? tint(theme::accent(), .14f, ground)
                                   : ground)
                            .with_custom_hover_bg(theme::hover_over(ground))
                            .with_border(on ? tint(theme::accent(), .5f, ground)
                                            : hairline(ground),
                                         pixels(1))
                            .with_corner_radius(6)
                            .with_flex_direction(FlexDirection::Row)
                            .with_cursor(afterhours::ui::CursorType::Pointer)
                            .with_debug_name("element_option_" + sanitized(id)));
                    auto hit = button(*ctx_, mk(*parent, next_id_++), cfg);
                    box({&hit.ent(), 7, 10}, 14, 14, FlexDirection::Column,
                        "element_option_mark", on ? theme::accent() : ground,
                        multi ? 3.0f : 7.0f, hairline(ground));
                    Entity* col =
                        box({&hit.ent(), 5, 8}, w - 36, rh - 8,
                            FlexDirection::Column, "element_option_text");
                    text_block(el::field_string(o, "label"), w - 36,
                               body(ground), {col, 0, 0},
                               "element_option_label");
                    if (!el::field_string(o, "description").empty())
                        text_block(el::field_string(o, "description"), w - 36,
                                   supporting(ground), {col, 2, 0},
                                   "element_option_detail");
                    if (hit) {
                        if (multi) {
                            auto it =
                                std::find(chosen.begin(), chosen.end(), id);
                            if (it == chosen.end())
                                chosen.push_back(id);
                            else
                                chosen.erase(it);
                        } else
                            chosen = {id};
                        changed();
                    }
                }
                y += 4 + rh;
            }
            if (parent) {
                Entity* row = box({parent, 8, 0}, w, action_h(), FlexDirection::Row,
                                  "element_select_row");
                bool dis =
                    chosen.empty() || !live_controls() ||
                    press_state(key + "|press").state == el::PressState::Sent;
                auto cfg =
                    hanabi::ui::built_config(ComponentConfig{}
                        .with_label("Submit")
                        .with_size(ComponentSize{pixels(action_w("Submit", 72.0f)),
                                         pixels(action_h())})
                        .with_text_inset(0, 0)
                        .with_custom_background(theme::button_primary())
                        .with_corner_radius(6)
                        .with_custom_text_color(Color{255, 255, 255, 255})
                        .with_font_size(theme::type::DESIGN_BUTTON)
                        .with_font_weight(Weight::Medium)
                        .with_alignment(TextAlignment::Center)
                        .with_disabled(dis)
                        .with_debug_name("element_button_submit"));
                if (button(*ctx_, mk(*row, next_id_++), cfg) && !dis) {
                    el::Json ids = el::Json::array();
                    for (auto& o : opts)
                        if (std::find(chosen.begin(), chosen.end(),
                                      el::field_string(o, "id")) !=
                            chosen.end())
                            ids.push_back(el::field_string(o, "id"));
                    press(p, key + "|press", p.node.instance, "submit",
                          el::Json{{"ids", ids}});
                }
            }
            y += 8 + action_h();
            float n = press_note(press_state(key + "|press"), w, {parent, 4, 0},
                                 ground);
            if (n) y += 4 + n;
            return y;
        };
        float h = draw(nullptr);
        if (!drawing() || !at.parent) return h;
        draw(box(at, w, h, FlexDirection::Column, "element_select"));
        return h;
    }
    if (t == "std/Switch") {
        std::string key = slot(p);
        if (!st_.toggled.count(key))
            st_.toggled[key] = el::prop_bool(p.node, "on");
        bool on = st_.toggled[key];
        float h = 28 + (el::prop_string(p.node, "description").empty()
                            ? 0
                            : text_block(el::prop_string(p.node, "description"),
                                         w - 52, supporting(ground), {}, "x") +
                                  2);
        float n = press_note(press_state(key + "|press"), w, {}, ground);
        if (!drawing() || !at.parent) return h + (n ? 4 + n : 0);
        Entity* root = box(at, w, h + (n ? 4 + n : 0), FlexDirection::Column,
                           "element_switch");
        Entity* row =
            box({root, 0, 0}, w, h, FlexDirection::Row, "element_switch_row");
        Entity* col = box({row, 0, 0}, w - 52, h, FlexDirection::Column,
                          "element_switch_text");
        text_block(el::prop_string(p.node, "label"), w - 52, body(ground, dim),
                   {col, 2, 0}, "element_switch_label");
        if (!el::prop_string(p.node, "description").empty())
            text_block(el::prop_string(p.node, "description"), w - 52,
                       supporting(ground, dim), {col, 2, 0},
                       "element_switch_detail");
        bool dis = !live_controls() ||
                   press_state(key + "|press").state == el::PressState::Sending;
        auto cfg =
            hanabi::ui::built_config(ComponentConfig{}
                .with_size(ComponentSize{pixels(44.0f), pixels(26.0f)})
                .with_margin(Margin{.left = pixels(8.0f)})
                .with_transparent_bg()
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_disabled(dis)
                .with_debug_name("element_switch_button")
                .with_on_draw_fg([on, ground](RectangleType r) {
                    (void) ground;
                    Color track = on ? theme::accent()
                                     : theme::switch_off_track();
                    // Roundness is a fraction of half the short side, so
                    // a capsule is 1, not a half.
                    afterhours::draw_rectangle_rounded(r, 1.0f, 12, track);
                    afterhours::draw_circle_v(
                        afterhours::vec2{on ? r.x + r.width - 13 : r.x + 13,
                                         r.y + 13},
                        11,
                        Color{255, 255, 255, 255});
                }));
        if (button(*ctx_, mk(*row, next_id_++), cfg) && !dis) {
            st_.toggled[key] = !on;  // optimistic; poll failure noted below,
                                     // re-emit settles truth
            press(p, key + "|press", p.node.instance, "toggle",
                  el::Json{{"on", !on}}, true);
        }
        if (n) press_note(press_state(key + "|press"), w, {root, 4, 0}, ground);
        return h + (n ? 4 + n : 0);
    }
    return text_block(p.node.own.value_or(""), w, body(ground, dim), at,
                      "element_control");
}

// ---- status and small text
// ----------------------------------------------------

inline float Renderer::status_kind(const el::Planned& p, float w, Place at,
                                   Color ground, float dim) {
    const std::string& t = p.node.type;
    if (t == "std/Progress") {
        double v = el::clamp_double(el::prop(p.node, "value"), 0, 100, 0);
        std::string label = el::prop_string(p.node, "label");
        if (label.empty()) label = "Progress";
        float bar_w = w;
        float h = line_h_for(theme::type::CHROME_BODY) + 4 + 6;
        if (!drawing() || !at.parent) return h;
        Entity* root = box(at, w, h, FlexDirection::Column, "element_progress");
        Entity* row = box({root, 0, 0}, bar_w,
                          line_h_for(theme::type::CHROME_BODY),
                          FlexDirection::Row, "element_progress_head");
        // A card label is chrome, not message prose: 12, with the bar 4
        // under its line.
        text_block(label, bar_w - 56,
                   {theme::type::CHROME_BODY,
                    dimmed(theme::text_primary(), ground, dim),
                    Weight::Regular, line_h_for(theme::type::CHROME_BODY)},
                   {row, 0, 0}, "element_progress_label");
        TextStyle s{theme::type::CAPTION, theme::text_secondary(),
                    Weight::Medium, line_h_for(theme::type::CHROME_BODY)};
        s.align = TextAlignment::Right;
        text_block(std::to_string((long long) std::llround(v)) + "%", 56, s,
                   {row, 0, 0}, "element_progress_percent");
        Color c = tone_color(el::prop_string(p.node, "tone").empty()
                                 ? "info"
                                 : el::prop_string(p.node, "tone"));
        box({root, 4, 0}, bar_w, 6, FlexDirection::Column,
            "element_progress_track", tint(theme::text_primary(), .12f, ground),
            3, std::nullopt, 1, [c, v](RectangleType r) {
                if (v > 0)
                    afterhours::draw_rectangle_rounded(
                        RectangleType{r.x, r.y, r.width * (float) v / 100,
                                      r.height},
                        1.0f, 8, c);
            });
        return h;
    }
    if (t == "std/StatusDot") {
        float h =
            std::max(16.0f, text_block(el::prop_string(p.node, "label"), w - 16,
                                       body(ground, dim), {}, "x"));
        if (!drawing() || !at.parent) return h;
        Entity* row = box(at, w, h, FlexDirection::Row, "element_status_dot");
        Color c = tone_color(el::prop_string(p.node, "tone"));
        bool pulsing = el::prop_bool(p.node, "pulsing");
        if (pulsing) hanabi::element_clock::hold(h_.frame, true);
        box({row, 4, 0}, 9, 9, FlexDirection::Column, "element_dot",
            std::nullopt, 0, std::nullopt, 1, [c, pulsing](RectangleType r) {
                float a =
                    pulsing
                        ? (.65f +
                           .35f * std::sin(hanabi::element_clock::fast_now() *
                                           2.0f))
                        : 1.0f;
                (void) a;
                afterhours::draw_circle_v(
                    afterhours::vec2{r.x + 4.5f, r.y + 4.5f}, 4.5f, c);
            });
        text_block(el::prop_string(p.node, "label"), w - 16, body(ground, dim),
                   {row, 0, 7}, "element_status_label");
        return h;
    }
    if (t == "std/Timer") {
        auto start = el::time::moment_of(el::prop_string(p.node, "startedAt"));
        auto end = el::time::moment_of(el::prop_string(p.node, "endedAt"));
        if (drawing() && start && !end)
            hanabi::element_clock::hold(h_.frame, true);
        std::string clock =
            start ? el::time::elapsed_text(
                        *start, end ? *end : hanabi::element_clock::fast_now())
                  : "\xe2\x80\x94";
        std::string s = (el::prop_string(p.node, "label").empty()
                             ? ""
                             : el::prop_string(p.node, "label") + "  ") +
                        clock;
        return text_block(s, w, in_mono(body(ground, dim), theme::type::BODY_PT),
                          at, "element_timer");
    }
    if (t == "std/Steps") {
        auto steps = detail_ui::objects(el::prop(p.node, "steps"), 100);
        bool horiz = el::prop_string(p.node, "orientation") == "horizontal";
        // Horizontal only when steps move forward (no failed/cancelled)
        if (horiz)
            for (auto& s : steps)
                if (el::field_string(s, "status") == "failed" ||
                    el::field_string(s, "status") == "cancelled")
                    horiz = false;
        auto meta = [&](const el::Json& s) -> std::string {
            if (h_.session_running &&
                el::field_string(s, "status") == "in_progress" &&
                el::time::moment_of(el::field_string(s, "startedAt"))) {
                if (drawing()) hanabi::element_clock::hold(h_.frame, true);
                return el::time::elapsed_text(
                    *el::time::moment_of(el::field_string(s, "startedAt")),
                    hanabi::element_clock::fast_now());
            }
            if (!el::field_string(s, "time").empty())
                return el::time::step_time_text(
                    el::field_string(s, "time"),
                    hanabi::element_clock::slow_now());
            if (el::finite_number(el::field(s, "durationMs")))
                return el::time::duration_text(
                    *el::finite_number(el::field(s, "durationMs")));
            return "";
        };
        auto mark = [&](Entity* parent, std::string status, float top) {
            if (!h_.session_running && status == "in_progress")
                status = "pending";
            Color c = status == "completed"     ? tone_color("success")
                      : status == "failed"      ? theme::destructive()
                      : status == "in_progress" ? theme::accent()
                                                : theme::text_secondary();
            box({parent, top, 0}, 16, 16, FlexDirection::Column,
                "element_step_mark", std::nullopt, 0, std::nullopt, 1,
                [c, status, ground](RectangleType r) {
                    float cx = r.x + 8, cy = r.y + 8;
                    if (status == "completed" || status == "failed") {
                        afterhours::draw_circle_v(afterhours::vec2{cx, cy}, 7,
                                                  c);
                        Color ink = Color{255, 255, 255, 255};
                        if (status == "completed") {
                            afterhours::draw_line_ex({cx - 3.5f, cy},
                                                     {cx - 1, cy + 2.5f}, 1.6f,
                                                     ink);
                            afterhours::draw_line_ex({cx - 1, cy + 2.5f},
                                                     {cx + 3.5f, cy - 2.5f},
                                                     1.6f, ink);
                        } else {
                            afterhours::draw_line_ex(
                                {cx - 3, cy - 3}, {cx + 3, cy + 3}, 1.6f, ink);
                            afterhours::draw_line_ex(
                                {cx + 3, cy - 3}, {cx - 3, cy + 3}, 1.6f, ink);
                        }
                    } else if (status == "in_progress") {
                        afterhours::draw_circle_lines((int) cx, (int) cy, 7, c);
                        afterhours::draw_circle_v(afterhours::vec2{cx, cy}, 3,
                                                  c);
                    } else
                        afterhours::draw_circle_lines((int) cx, (int) cy, 6.5f,
                                                      tint(c, .6f, ground));
                });
        };
        if (horiz && !steps.empty()) {
            float h = 52;
            if (!drawing() || !at.parent)
                return h + (el::prop_string(p.node, "title").empty() ? 0 : 20);
            Entity* root = box(
                at, w, h + (el::prop_string(p.node, "title").empty() ? 0 : 20),
                FlexDirection::Column, "element_steps");
            if (!el::prop_string(p.node, "title").empty())
                text_block(el::prop_string(p.node, "title"), w,
                           {theme::type::TITLE, theme::text_primary(),
                            Weight::SemiBold, line_h_for(theme::type::TITLE)},
                           {root, 0, 0}, "element_steps_title");
            float cw = w / steps.size();
            Entity* row = box({root, 6, 0}, w, 46, FlexDirection::Row,
                              "element_steps_track");
            for (size_t i = 0; i < steps.size(); i++) {
                Entity* col = box({row, 0, 0}, cw, 46, FlexDirection::Column,
                                  "element_step");
                mark(col, el::field_string(steps[i], "status"), 0);
                TextStyle s = supporting(ground, dim);
                s.max_lines = 2;
                if (el::field_string(steps[i], "status") == "completed")
                    s.ink = theme::text_primary();
                text_block(el::field_string(steps[i], "label"), cw - 6, s,
                           {col, 4, 0}, "element_step_label");
            }
            return h + (el::prop_string(p.node, "title").empty() ? 0 : 20);
        }
        auto draw = [&](Entity* parent) {
            float y = 0;
            if (!el::prop_string(p.node, "title").empty())
                y += text_block(
                         el::prop_string(p.node, "title"), w,
                         {theme::type::TITLE, theme::text_primary(),
                          Weight::SemiBold, line_h_for(theme::type::TITLE)},
                         {parent, 0, 0}, "element_steps_title") +
                     6;
            for (size_t i = 0; i < steps.size(); i++) {
                auto& s = steps[i];
                std::string status = el::field_string(s, "status");
                std::string m = meta(s);
                float inner = w - 24 - (m.empty() ? 0 : 76);
                TextStyle ls = body(ground, dim);
                if (status == "in_progress") ls.weight = Weight::SemiBold;
                if (status == "pending" || status == "cancelled")
                    ls.ink = theme::text_secondary();
                ls.strike = status == "cancelled";
                float rh = text_block(el::field_string(s, "label"), inner, ls,
                                      {}, "x");
                if (!el::field_string(s, "detail").empty())
                    rh += 2 + text_block(el::field_string(s, "detail"), w - 24,
                                         supporting(ground, dim), {}, "x");
                auto sources = detail_ui::objects(el::field(s, "sources"), 10);
                rh += sources.size() * (line_h_for(theme::type::SM) + 2);
                rh = std::max(rh, 18.0f);
                if (parent) {
                    Entity* row = box({parent, i ? 8.0f : 0.0f, 0}, w, rh,
                                      FlexDirection::Row, "element_step");
                    // connector drawn in mark box extension via separate? mark
                    // 16 only; add line box behind? keep clean marks
                    mark(row, status, 1);
                    Entity* col =
                        box({row, 0, 8}, w - 24, rh, FlexDirection::Column,
                            "element_step_text");
                    Entity* head = box({col, 0, 0}, w - 24,
                                       text_block(el::field_string(s, "label"),
                                                  inner, ls, {}, "x"),
                                       FlexDirection::Row, "element_step_head");
                    text_block(el::field_string(s, "label"), inner, ls,
                               {head, 0, 0}, "element_step_label");
                    if (!m.empty()) {
                        TextStyle ms =
                            in_mono(supporting(ground, dim), theme::type::SM_PT);
                        ms.align = TextAlignment::Right;
                        text_block(m, 76, ms, {head, 0, 0},
                                   "element_step_time");
                    }
                    if (!el::field_string(s, "detail").empty())
                        text_block(el::field_string(s, "detail"), w - 24,
                                   supporting(ground, dim), {col, 2, 0},
                                   "element_step_detail");
                    for (auto& src : sources)
                        link_text(el::field_string(src, "title"),
                                  el::field_string(src, "url"), w - 24,
                                  {col, 2, 0}, ground, supporting(ground));
                }
                y += (i ? 8 : 0) + rh;
            }
            return y;
        };
        float h = draw(nullptr);
        if (!drawing() || !at.parent) return h;
        draw(box(at, w, h, FlexDirection::Column, "element_steps"));
        return h;
    }
    if (t == "std/Spinner") {
        float px = el::prop_string(p.node, "size") == "lg"   ? 24
                   : el::prop_string(p.node, "size") == "sm" ? 14
                                                             : 18;
        const bool live = h_.session_running;
        if (drawing() && live) hanabi::element_clock::hold(h_.frame, true);
        float h = px + (el::prop_string(p.node, "label").empty()
                            ? 0
                            : 4 + text_block(el::prop_string(p.node, "label"),
                                             w, supporting(ground), {}, "x"));
        if (!drawing() || !at.parent) return h;
        Entity* root = box(at, w, h, FlexDirection::Column, "element_spinner");
        box({root, 0, 0}, px, px, FlexDirection::Column,
            live ? "element_spinner_mark" : "element_spinner_settled",
            std::nullopt, 0, std::nullopt, 1, [ground, px, live](RectangleType r) {
                if (!live) {
                    // The thread settled and the card never updated.
                    // A still ring keeps the author's label without
                    // claiming work is happening now, and it stops
                    // asking the frame loop for a fast clock.
                    hanabi::status_glyph::draw(
                        hanabi::status_glyph::Shape::Ring,
                        r.x + r.width / 2, r.y + r.height / 2, px - 2.0f,
                        theme::text_secondary(), ground);
                    return;
                }
                // The shared arc, on the continuous clock. This read the
                // whole-seconds timer clock, so the dots jumped four
                // radians once a second and sat still in between.
                hanabi::status_glyph::draw_spinner(
                    r.x + r.width / 2, r.y + r.height / 2, px / 2 - 1.0f,
                    theme::accent(), ground,
                    capture_clock::anim_time(afterhours::graphics::get_time()),
                    hanabi::ui_clock::reduce_motion());
            });
        if (!el::prop_string(p.node, "label").empty())
            text_block(el::prop_string(p.node, "label"), w, supporting(ground),
                       {root, 4, 0}, "element_spinner_label");
        return h;
    }
    if (t == "std/Skeleton") {
        std::string shape = el::prop_string(p.node, "shape");
        int rows = shape == "table" ? 5 : shape == "card" ? 4 : 3;
        float h = rows * 14 + (rows - 1) * 8 + (shape == "card" ? 24 : 0);
        if (!drawing() || !at.parent) return h;
        Entity* root =
            box(at, w, h, FlexDirection::Column, "element_skeleton",
                shape == "card" ? std::optional<Color>(
                                      tint(theme::text_primary(), .05f, ground))
                                : std::nullopt,
                8,
                shape == "card" ? std::optional<Color>(hairline(ground))
                                : std::nullopt);
        float inset = shape == "card" ? 12 : 0;
        for (int i = 0; i < rows; i++) {
            float rw = (w - 2 * inset) * (i == rows - 1 ? .55f
                                          : i == 0      ? .8f
                                                        : 1.0f);
            if (shape == "table") {
                Entity* row = box({root, i ? 8.0f : 0, 0}, w, 14,
                                  FlexDirection::Row, "element_skeleton_row");
                for (int c = 0; c < 3; c++)
                    box({row, 0, c ? 12.0f : 0}, (w - 24) / 3, 12,
                        FlexDirection::Column, "element_skeleton_bar",
                        tint(theme::text_primary(), .10f, ground), 4);
            } else
                box({root, (i ? 8.0f : inset), inset}, rw, 12,
                    FlexDirection::Column, "element_skeleton_bar",
                    tint(theme::text_primary(), .10f, ground), 4);
        }
        return h;
    }
    return text_block(p.node.own.value_or(""), w, body(ground, dim), at,
                      "element_status");
}

namespace detail_ui {
inline std::vector<double> numbers(const el::Json& v) {
    std::vector<double> o;
    if (v.is_array())
        for (auto& x : v)
            if (auto n = el::finite_number(x)) o.push_back(*n);
    return o;
}
inline void spark(RectangleType r, const std::vector<double>& v, Color c) {
    if (v.size() < 2) return;
    double lo = *std::min_element(v.begin(), v.end()),
           hi = *std::max_element(v.begin(), v.end());
    if (hi == lo) hi = lo + 1;
    for (size_t i = 1; i < v.size(); i++) {
        float x1 = r.x + r.width * (i - 1) / (v.size() - 1),
              x2 = r.x + r.width * i / (v.size() - 1);
        float y1 = r.y + r.height - 2 -
                   (r.height - 4) * (float) ((v[i - 1] - lo) / (hi - lo)),
              y2 = r.y + r.height - 2 -
                   (r.height - 4) * (float) ((v[i] - lo) / (hi - lo));
        afterhours::draw_line_ex({x1, y1}, {x2, y2}, 1.6f, c);
    }
}
inline std::string initials(std::string s) {
    std::string o;
    bool start = true;
    for (char c : s) {
        if (c == ' ' || c == '_' || c == '.') {
            start = true;
            continue;
        }
        if (start && o.size() < 2) {
            o += (c >= 'a' && c <= 'z') ? c - 32 : c;
            start = false;
        }
    }
    return o.empty() ? "?" : o;
}
}  // namespace detail_ui

inline float Renderer::small_kind(const el::Planned& p, float w, Place at,
                                  Color ground, float dim) {
    const std::string& t = p.node.type;
    if (t == "std/Stat") {
        bool framed = el::prop_string(p.node, "frame") == "muted";
        float pad = framed ? 12 : 0, inner = w - 2 * pad;
        auto draw = [&](Entity* parent) {
            float y = 0;
            y += text_block(el::prop_string(p.node, "label"), inner,
                            supporting(ground, dim), {parent, 0, 0},
                            "element_stat_label");
            std::string v = el::string_of(el::prop(p.node, "value"));
            if (auto n = el::finite_number(el::prop(p.node, "value"));
                n && el::prop(p.node, "value").is_number())
                v = hanabi::element_formats::grouped(*n, 2);
            if (!el::prop_string(p.node, "unit").empty())
                v += " " + el::prop_string(p.node, "unit");
            // 24pt as points. The sheets don't name a stat's size, so the
            // nominal number the code already spelled stands -- it was
            // drawing 18.6pt raw, and its pinned 28 line wouldn't have
            // held the real thing.
            const float stat_px = theme::type::points(24.0f);
            TextStyle vs{stat_px, theme::text_primary(), Weight::SemiBold,
                         line_h_for(stat_px)};
            float vh = text_block(v, inner, vs, {}, "x");
            if (parent) {
                Entity* row = box({parent, 2, 0}, inner, vh, FlexDirection::Row,
                                  "element_stat_value_row");
                text_block(v,
                           std::min(inner, std::ceil(theme::text_px(
                                               v, stat_px, Weight::SemiBold)) +
                                               4),
                           vs, {row, 0, 0}, "element_stat_value");
                std::string delta = el::prop_string(p.node, "delta");
                if (!delta.empty()) {
                    std::string dir = el::prop_string(p.node, "direction");
                    bool hib = el::prop_bool(p.node, "higherIsBetter", true);
                    std::string tone =
                        dir == "flat"
                            ? "neutral"
                            : ((dir == "up") == hib ? "ok" : "danger");
                    badge((dir == "up"     ? "\xe2\x86\x91 "
                           : dir == "down" ? "\xe2\x86\x93 "
                                           : "") +
                              delta,
                          tone, {row, 5, 8}, ground);
                }
            }
            y += 2 + vh;
            auto spark = detail_ui::numbers(el::prop(p.node, "spark"));
            if (spark.size() >= 2) {
                if (parent)
                    box({parent, 6, 0}, std::min(inner, 180.0f), 32,
                        FlexDirection::Column, "element_stat_spark",
                        std::nullopt, 0, std::nullopt, 1,
                        [spark,
                         c = tone_color(el::prop_string(p.node, "tone").empty()
                                            ? "info"
                                            : el::prop_string(p.node, "tone"))](
                            RectangleType r) {
                            detail_ui::spark(r, spark, c);
                        });
                y += 38;
            }
            for (const char* k : {"subtitle", "comparison", "note"})
                if (!el::prop_string(p.node, k).empty())
                    y += 2 + text_block(el::prop_string(p.node, k), inner,
                                        supporting(ground, dim), {parent, 2, 0},
                                        "element_stat_note");
            if (el::prop(p.node, "badge").is_object()) {
                if (parent)
                    badge(el::field_string(el::prop(p.node, "badge"), "label"),
                          el::field_string(el::prop(p.node, "badge"), "tone"),
                          {parent, 4, 0}, ground);
                y += 5 + badge_h();
            }
            return y;
        };
        float h = draw(nullptr) + 2 * pad;
        if (!drawing() || !at.parent) return h;
        Entity* root = box(
            at, w, h, FlexDirection::Column, "element_stat",
            framed ? std::optional<Color>(
                         tint(theme::text_primary(), .05f, ground))
                   : std::nullopt,
            8, framed ? std::optional<Color>(hairline(ground)) : std::nullopt);
        draw(box({root, pad, pad}, inner, h - 2 * pad, FlexDirection::Column,
                 "element_stat_inside"));
        return h;
    }
    if (t == "std/Kbd") {
        std::string keys = el::prop_string(p.node, "keys");
        std::vector<std::string> caps;
        std::string cur;
        for (char c : keys) {
            if (c == '+') {
                if (!cur.empty()) caps.push_back(cur);
                cur.clear();
            } else
                cur += c;
        }
        if (!cur.empty()) caps.push_back(cur);
        auto cap = [&](std::string s) {
            std::string l = detail_ui::lower(s);
            return l == "mod" || l == "cmd" || l == "meta" ? "\xe2\x8c\x98"
                   : l == "shift"                          ? "\xe2\x87\xa7"
                   : l == "alt" || l == "option"           ? "\xe2\x8c\xa5"
                   : l == "ctrl" || l == "control"         ? "\xe2\x8c\x83"
                   : l == "enter"                          ? "\xe2\x8f\x8e"
                   : l == "esc"                            ? "Esc"
                   : s.size() == 1 && s[0] >= 'a' && s[0] <= 'z'
                       ? std::string(1, (char) (s[0] - 32))
                       : s;
        };
        // 12 mono, and these caps sit inside a card, so they take the
        // column's text factor with the card around them. The shared
        // keycap row doesn't -- its callers are all chrome.
        const float cap_px = theme::type::code_points(theme::type::KEYCAP_PT);
        const float cap_h = std::max(20.0f, line_h_for(cap_px) + 4.0f);
        if (!drawing() || !at.parent) return cap_h;
        Entity* row = box(at, w, cap_h, FlexDirection::Row, "element_kbd");
        bool first = true;
        for (auto& c : caps) {
            std::string s = cap(c);
            float cw =
                std::max(20.0f, std::ceil(theme::text_px_mono(s, cap_px)) + 12);
            auto cfg =
                hanabi::ui::built_config(ComponentConfig{}
                    .with_label(s)
                    .with_size(ComponentSize{pixels(cw), pixels(cap_h)})
                    .with_text_inset(0, 0)
                    .with_custom_background(
                        tint(theme::text_primary(), .12f, ground))
                    .with_border(tint(theme::text_primary(), .40f, ground),
                                 pixels(1))
                    .with_corner_radius(4)
                    .with_custom_text_color(theme::text_primary())
                    .with_font("mono", cap_px)
                    .with_alignment(TextAlignment::Center)
                    .with_debug_name("element_keycap"));
            if (!first) cfg.with_margin(Margin{.left = pixels(3.0f)});
            first = false;
            div(*ctx_, mk(*row, next_id_++), cfg);
        }
        return cap_h;
    }
    if (t == "std/Icon") {
        float px = el::prop_string(p.node, "size") == "lg"   ? 24
                   : el::prop_string(p.node, "size") == "sm" ? 14
                                                             : 18;
        if (!drawing() || !at.parent) return px;
        Entity* row = box(at, w, px, FlexDirection::Row, "element_icon_row");
        icon(el::prop_string(p.node, "name"),
             tone_color(el::prop_string(p.node, "tone")), px, {row, 0, 0});
        if (!el::prop_string(p.node, "label").empty())
            text_block(el::prop_string(p.node, "label"), w - px - 6,
                       body(ground, dim), {row, 0, 6}, "element_icon_label");
        return px;
    }
    if (t == "std/EmptyState") {
        bool compact = el::prop_bool(p.node, "compact");
        auto draw = [&](Entity* parent) {
            float y = compact ? 0 : 8;
            if (!compact) {
                if (parent) {
                    Entity* r = box({parent, y, 0}, w, 28, FlexDirection::Row,
                                    "element_empty_icon_row");
                    icon(el::prop_string(p.node, "icon").empty()
                             ? "info"
                             : el::prop_string(p.node, "icon"),
                         theme::text_secondary(), 28,
                         {r, 0, std::max(0.0f, (w - 28) / 2)});
                }
                y += 28 + 8;
            }
            TextStyle ts{theme::type::TITLE, theme::text_primary(),
                         Weight::SemiBold, line_h_for(theme::type::TITLE)};
            ts.align = TextAlignment::Center;
            y +=
                text_block(el::prop_string(p.node, "title"), w, ts,
                           {parent, parent ? (compact ? 0.0f : 0.0f) : 0.0f, 0},
                           "element_empty_title");
            if (!el::prop_string(p.node, "description").empty()) {
                TextStyle s = supporting(ground, dim);
                s.align = TextAlignment::Center;
                y += 4 + text_block(el::prop_string(p.node, "description"), w,
                                    s, {parent, 4, 0}, "element_empty_detail");
            }
            auto acts = detail_ui::objects(el::prop(p.node, "actions"), 3);
            if (!acts.empty())
                y += 10 + button_row(p, acts, w, {parent, 10, 0}, ground);
            return y + (compact ? 0 : 8);
        };
        float h = draw(nullptr);
        if (!drawing() || !at.parent) return h;
        draw(box(at, w, h, FlexDirection::Column, "element_empty_state"));
        return h;
    }
    if (t == "std/Breadcrumbs") {
        auto items = detail_ui::objects(el::prop(p.node, "items"), 8);
        float h = 18;
        if (!drawing() || !at.parent) return h;
        Entity* row = box(at, w, h, FlexDirection::Row, "element_breadcrumbs");
        for (size_t i = 0; i < items.size(); i++) {
            if (i)
                text_block("\xe2\x80\xba", 16, supporting(ground), {row, 0, 2},
                           "element_crumb_sep");
            std::string label = el::field_string(items[i], "label");
            bool last = i + 1 == items.size();
            float lw = std::ceil(theme::text_px(
                           words_of(label), theme::type::SM,
                           last ? Weight::SemiBold : Weight::Regular)) +
                       4;
            TextStyle s = supporting(ground, dim);
            if (last) {
                s.ink = theme::text_primary();
                s.weight = Weight::SemiBold;
            }
            if (!last && !el::field_string(items[i], "href").empty())
                link_text(label, el::field_string(items[i], "href"), lw,
                          {row, 0, 0}, ground, s);
            else
                text_block(label, lw, s, {row, 0, 0}, "element_crumb");
        }
        return h;
    }
    if (t == "std/Quote") {
        auto draw = [&](Entity* parent) {
            float y =
                text_block(el::text_children(p.node), w - 15, body(ground, dim),
                           {parent, 0, 0}, "element_quote_text");
            if (!el::prop_string(p.node, "cite").empty()) {
                std::string c =
                    "\xe2\x80\x94 " + el::prop_string(p.node, "cite");
                y +=
                    4 +
                    (!el::prop_string(p.node, "href").empty()
                         ? link_text(c, el::prop_string(p.node, "href"), w - 15,
                                     {parent, 4, 0}, ground, supporting(ground))
                         : text_block(c, w - 15, supporting(ground, dim),
                                      {parent, 4, 0}, "element_quote_cite"));
            }
            return y;
        };
        float h = draw(nullptr);
        if (!drawing() || !at.parent) return h;
        Entity* row = box(at, w, h, FlexDirection::Row, "element_quote");
        box({row, 0, 0}, 3, h, FlexDirection::Column, "element_quote_bar",
            theme::accent());
        draw(box({row, 0, 12}, w - 15, h, FlexDirection::Column,
                 "element_quote_inside"));
        return h;
    }
    if (t == "std/Facts" || t == "std/Tokens") {
        auto items = detail_ui::objects(el::prop(p.node, "items"), 20);
        // wrapping rows of pills / dotted facts
        std::vector<std::vector<el::Json>> lines;
        std::vector<el::Json> line;
        float used = 0;
        for (auto& i : items) {
            float iw =
                std::ceil(theme::text_px(words_of(el::field_string(i, "label")),
                                         theme::type::SM)) +
                (t == "std/Tokens" ? 20 : 26);
            if (!line.empty() && used + 8 + iw > w) {
                lines.push_back(line);
                line.clear();
                used = 0;
            }
            used += (line.empty() ? 0 : 8) + iw;
            line.push_back(i);
        }
        if (!line.empty()) lines.push_back(line);
        float rh = t == "std/Tokens"
                       ? std::max(20.0f, badge_h() + 3.0f)
                       : std::max(18.0f, line_h_for(theme::type::SM) + 3.0f),
              h = lines.size() * rh +
                  (lines.empty() ? 0 : (lines.size() - 1) * 6);
        if (!drawing() || !at.parent) return h;
        Entity* root =
            box(at, w, h, FlexDirection::Column,
                t == "std/Tokens" ? "element_tokens" : "element_facts");
        bool fl = true;
        for (auto& l : lines) {
            Entity* row = box({root, fl ? 0.0f : 6.0f, 0}, w, rh,
                              FlexDirection::Row, "element_facts_row");
            fl = false;
            bool first = true;
            for (auto& i : l) {
                std::string label = el::field_string(i, "label");
                if (t == "std/Tokens") {
                    std::string c = el::field_string(i, "color");
                    std::string tone = c == "red"                    ? "danger"
                                       : c == "green" || c == "teal" ? "ok"
                                       : c == "orange" || c == "yellow" ? "warn"
                                       : c == "blue" || c == "cyan" ||
                                               c == "purple" || c == "pink"
                                           ? "info"
                                           : "neutral";
                    badge(label, tone, {row, 1, first ? 0.0f : 8.0f}, ground);
                } else {
                    if (!first)
                        text_block("\xc2\xb7", 10, supporting(ground),
                                   {row, 0, 4}, "element_fact_dot");
                    float lw = std::ceil(theme::text_px(words_of(label),
                                                        theme::type::SM)) +
                               4;
                    if (!el::field_string(i, "icon").empty())
                        icon(el::field_string(i, "icon"),
                             theme::text_secondary(), 14,
                             {row, 2, first ? 0.0f : 4.0f});
                    if (!el::field_string(i, "href").empty())
                        link_text(label, el::field_string(i, "href"), lw,
                                  {row, 0, 4}, ground, supporting(ground));
                    else
                        text_block(label, lw, supporting(ground, dim),
                                   {row, 0, 4}, "element_fact");
                }
                first = false;
            }
        }
        return h;
    }
    if (t == "std/Code") {
        std::string md = "```" + el::prop_string(p.node, "language") + "\n" +
                         el::prop_string(p.node, "source") + "\n```";
        float th = el::prop_string(p.node, "title").empty()
                       ? 0
                       : text_block(el::prop_string(p.node, "title"), w,
                                    supporting(ground), {}, "x") +
                             4;
        float h =
            th + (h_.markdown_h ? h_.markdown_h(md, w)
                                : text_block(el::prop_string(p.node, "source"),
                                             w, body(ground), {}, "x"));
        if (!drawing() || !at.parent) return h;
        Entity* root = box(at, w, h, FlexDirection::Column, "element_code");
        if (th)
            text_block(el::prop_string(p.node, "title"), w, supporting(ground),
                       {root, 0, 0}, "element_code_title");
        Entity* bodybox = box({root, th ? 4.0f : 0, 0}, w, h - th,
                              FlexDirection::Column, "element_code_body");
        if (h_.markdown) h_.markdown(*ctx_, *bodybox, md, w);
        return h;
    }
    if (t == "std/Diff") {
        std::string patch = el::prop_string(p.node, "patch");
        std::vector<std::string> lines;
        std::string cur;
        for (char c : patch) {
            if (c == '\n') {
                lines.push_back(cur);
                cur.clear();
            } else
                cur += c;
        }
        if (!cur.empty()) lines.push_back(cur);
        size_t total = lines.size();
        if (lines.size() > 400) lines.resize(400);
        // Code at 12 in the code face's own metrics, on that face's line.
        // The pinned 16 pitch happened to match at the default scale, and
        // would have clipped every line above it.
        const float code_px = theme::type::code_points(theme::type::CODE_PT);
        const float lh = line_h_for(code_px);
        const float note = line_h_for(theme::type::SM);
        float th = el::prop_string(p.node, "title").empty() ? 0 : note + 5;
        float h = th + lines.size() * lh + (total > 400 ? note + 3 : 0) + 8;
        if (!drawing() || !at.parent) return h;
        Entity* root = box(at, w, h, FlexDirection::Column, "element_diff",
                           theme::code_bg(), 6, hairline(ground));
        if (th)
            text_block(el::prop_string(p.node, "title"), w - 16,
                       supporting(ground), {root, 4, 8}, "element_diff_title");
        for (size_t i = 0; i < lines.size(); i++) {
            auto& l = lines[i];
            Color bg = theme::code_bg();
            Color ink = theme::text_primary();
            if (l.rfind("diff ", 0) == 0 || l.rfind("---", 0) == 0 ||
                l.rfind("+++", 0) == 0 || l.rfind("@@", 0) == 0) {
                bg = tint(theme::accent(), .12f, ground);
                ink = theme::text_secondary();
            } else if (!l.empty() && l[0] == '+') {
                bg = tint(tone_color("success"), .14f, ground);
            } else if (!l.empty() && l[0] == '-') {
                bg = tint(theme::destructive(), .14f, ground);
            }
            Entity* row = box({root, i == 0 ? 4.0f : 0, 0}, w, lh,
                              FlexDirection::Row, "element_diff_line", bg);
            TextStyle s{code_px, ink, Weight::Regular, lh};
            s.mono = true;
            s.max_lines = 1;
            text_block(l.empty() ? " " : l, w - 16, s, {row, 0, 8},
                       "element_diff_text");
        }
        if (total > 400)
            text_block("+" + std::to_string(total - 400) + " more lines",
                       w - 16, supporting(ground), {root, 2, 8},
                       "element_diff_more");
        return h;
    }
    if (t == "std/Sources") {
        auto items = detail_ui::objects(el::prop(p.node, "items"), 50);
        auto draw = [&](Entity* parent) {
            float y = 0;
            if (!el::prop_string(p.node, "title").empty())
                y += text_block(el::prop_string(p.node, "title"), w,
                                {theme::type::SM, theme::text_secondary(),
                                 Weight::SemiBold, line_h_for(theme::type::SM)},
                                {parent, 0, 0}, "element_sources_title") +
                     4;
            for (size_t i = 0; i < items.size(); i++) {
                auto& s = items[i];
                std::string meta;
                std::string url = el::field_string(s, "url");
                std::string host = url;
                if (auto a = host.find("://"); a != std::string::npos)
                    host = host.substr(a + 3);
                host = host.substr(0, host.find('/'));
                meta = host;
                if (!el::field_string(s, "kind").empty())
                    meta += (meta.empty() ? "" : " \xc2\xb7 ") +
                            el::field_string(s, "kind");
                if (!el::field_string(s, "trust").empty())
                    meta += (meta.empty() ? "" : " \xc2\xb7 ") +
                            el::field_string(s, "trust");
                if (!el::field_string(s, "detail").empty())
                    meta += (meta.empty() ? "" : " \xc2\xb7 ") +
                            el::field_string(s, "detail");
                float rh = text_block(el::field_string(s, "title"), w - 28,
                                      body(ground), {}, "x");
                if (!meta.empty())
                    rh += 2 +
                          text_block(meta, w - 28, supporting(ground), {}, "x");
                if (!el::field_string(s, "snippet").empty())
                    rh += 2 + text_block(el::field_string(s, "snippet"), w - 28,
                                         supporting(ground), {}, "x");
                if (parent) {
                    Entity* row = box({parent, i ? 8.0f : 0, 0}, w, rh,
                                      FlexDirection::Row, "element_source");
                    text_block("[" + std::to_string(i + 1) + "]", 28,
                               supporting(ground), {row, 0, 0},
                               "element_source_num");
                    Entity* col =
                        box({row, 0, 0}, w - 28, rh, FlexDirection::Column,
                            "element_source_text");
                    link_text(el::field_string(s, "title"), url, w - 28,
                              {col, 0, 0}, ground, body(ground));
                    if (!meta.empty()) {
                        TextStyle ms = supporting(ground, dim);
                        if (el::field_string(s, "trust") == "canonical")
                            ms.ink = ink_on(tone_color("success"), ground);
                        text_block(meta, w - 28, ms, {col, 2, 0},
                                   "element_source_meta");
                    }
                    if (!el::field_string(s, "snippet").empty())
                        text_block(el::field_string(s, "snippet"), w - 28,
                                   supporting(ground, dim), {col, 2, 0},
                                   "element_source_snippet");
                }
                y += (i ? 8 : 0) + rh;
            }
            return y;
        };
        float h = draw(nullptr);
        if (!drawing() || !at.parent) return h;
        draw(box(at, w, h, FlexDirection::Column, "element_sources"));
        return h;
    }
    if (t == "std/Person" || t == "std/AvatarGroup") {
        // Initials keep the nominal 10 the code spelled -- the sheets don't
        // name a size for an element face -- and the disc scales with the
        // card, or zoomed initials would outgrow it.
        if (t == "std/AvatarGroup") {
            auto people = detail_ui::objects(el::prop(p.node, "people"), 50);
            int maxn = el::prop_int(p.node, "max", 1, 20, 5);
            float px = (el::prop_string(p.node, "size") == "sm" ? 20.0f
                                                              : 26.0f) *
                       card_scale();
            float h = std::max(px, 18.0f);
            if (!drawing() || !at.parent) return h;
            Entity* row = box(at, w, h, FlexDirection::Row, "element_avatars");
            size_t shown = std::min<size_t>(people.size(), maxn);
            for (size_t i = 0; i < shown; i++) {
                std::string name = el::field_string(people[i], "name");
                if (name.empty()) name = el::field_string(people[i], "unix");
                auto cfg = hanabi::ui::built_config(ComponentConfig{}
                               .with_label(detail_ui::initials(name))
                               .with_size(ComponentSize{pixels(px), pixels(px)})
                               .with_text_inset(0, 0)
                               .with_custom_background(
                                   tint(theme::accent(), .28f, ground))
                               .with_border(ground, pixels(2))
                               .with_corner_radius(px / 2)
                               .with_custom_text_color(theme::text_primary())
                               .with_font_size(theme::type::points(10.0f))
                               .with_font_weight(Weight::SemiBold)
                               .with_alignment(TextAlignment::Center)
                               .with_debug_name("element_face"));
                if (i) cfg.with_margin(Margin{.left = pixels(-7.0f)});
                div(*ctx_, mk(*row, next_id_++), cfg);
            }
            std::string rest = people.size() > shown
                                   ? "+" + std::to_string(people.size() - shown)
                                   : "";
            if (!el::prop_string(p.node, "label").empty())
                rest += (rest.empty() ? "" : "  ") +
                        el::prop_string(p.node, "label");
            if (!rest.empty())
                text_block(rest, w - 100, supporting(ground, dim), {row, 4, 8},
                           "element_avatars_label");
            return h;
        }
        std::string name = el::prop_string(p.node, "name");
        if (name.empty()) name = el::prop_string(p.node, "unix");
        bool quiet = el::prop_bool(p.node, "quiet");
        float px = (el::prop_string(p.node, "size") == "sm" ? 20.0f : 26.0f) *
                   card_scale();
        float h = std::max(
            px, text_block(name, w - px - 8, body(ground), {}, "x") +
                    (el::prop_string(p.node, "detail").empty()
                         ? 0
                         : 2 + text_block(el::prop_string(p.node, "detail"),
                                          w - px - 8, supporting(ground), {},
                                          "x")));
        if (!drawing() || !at.parent) return h;
        Entity* row = box(at, w, h, FlexDirection::Row, "element_person");
        auto cfg =
            hanabi::ui::built_config(ComponentConfig{}
                .with_label(detail_ui::initials(name))
                .with_size(ComponentSize{pixels(px), pixels(px)})
                .with_text_inset(0, 0)
                .with_custom_background(tint(theme::accent(), .28f, ground))
                .with_corner_radius(
                    el::prop_string(p.node, "shape") == "rounded" ? 6.0f
                                                                  : px / 2)
                .with_custom_text_color(theme::text_primary())
                .with_font_size(theme::type::points(10.0f))
                .with_font_weight(Weight::SemiBold)
                .with_alignment(TextAlignment::Center)
                .with_debug_name("element_face"));
        div(*ctx_, mk(*row, next_id_++), cfg);
        Entity* col = box({row, 0, 8}, w - px - 8, h, FlexDirection::Column,
                          "element_person_text");
        TextStyle ns = quiet ? supporting(ground, dim) : body(ground, dim);
        if (!quiet) ns.weight = Weight::Medium;
        if (!el::prop_string(p.node, "href").empty())
            link_text(name, el::prop_string(p.node, "href"), w - px - 8,
                      {col, 0, 0}, ground, ns);
        else
            text_block(name, w - px - 8, ns, {col, 0, 0},
                       "element_person_name");
        if (!el::prop_string(p.node, "detail").empty())
            text_block(el::prop_string(p.node, "detail"), w - px - 8,
                       supporting(ground, dim), {col, 2, 0},
                       "element_person_detail");
        return h;
    }
    return text_block(p.node.own.value_or(""), w, body(ground, dim), at,
                      "element_small");
}

// ---- local layout
// ---------------------------------------------------------------

inline float Renderer::layout_kind(const el::Planned& p, float w, Place at,
                                   Color ground, float dim) {
    const std::string& t = p.node.type;
    if (t == "std/Grid") {
        int cols = el::prop_int(p.node, "columns", 1, 4, 2);
        while (cols > 1 && (w - (cols - 1) * 8) / cols < 136) cols--;
        float cw = (w - (cols - 1) * 8) / cols;
        auto draw = [&](Entity* parent) {
            float y = 0;
            for (size_t i = 0; i < p.children.size(); i += cols) {
                float rh = 0;
                std::vector<float> hs;
                for (int c = 0; c < cols && i + c < p.children.size(); c++) {
                    float h = piece(p.children[i + c], cw, {}, ground, dim);
                    hs.push_back(h);
                    rh = std::max(rh, h);
                }
                if (parent) {
                    Entity* row = box({parent, i ? 8.0f : 0, 0}, w, rh,
                                      FlexDirection::Row, "element_grid_row");
                    for (size_t c = 0; c < hs.size(); c++)
                        piece(p.children[i + c], cw, {row, 0, c ? 8.0f : 0},
                              ground, dim);
                }
                y += (i ? 8 : 0) + rh;
            }
            return y;
        };
        float h = draw(nullptr);
        if (!drawing() || !at.parent) return h;
        draw(box(at, w, h, FlexDirection::Column, "element_grid"));
        return h;
    }
    if (t == "std/Collapsible") {
        std::string key = slot(p);
        if (!st_.toggled.count(key))
            st_.toggled[key] = el::prop_bool(p.node, "defaultOpen");
        bool open = st_.toggled[key];
        float head = 24;
        float body_h =
            open ? column(p, w - 20, nullptr, ground, 8, dim)
                 : (!el::prop_string(p.node, "summary").empty()
                        ? text_block(el::prop_string(p.node, "summary"), w - 20,
                                     supporting(ground), {}, "x")
                        : 0);
        float h = head + (body_h ? 6 + body_h : 0);
        if (!drawing() || !at.parent) return h;
        Entity* root =
            box(at, w, h, FlexDirection::Column, "element_collapsible");
        auto cfg =
            hanabi::ui::built_config(ComponentConfig{}
                .with_size(ComponentSize{pixels(w), pixels(head)})
                .with_transparent_bg()
                .with_custom_hover_bg(theme::hover_over(ground))
                .with_corner_radius(6)
                .with_flex_direction(FlexDirection::Row)
                .with_cursor(afterhours::ui::CursorType::Pointer)
                .with_debug_name("element_disclosure_" +
                                 sanitized(el::prop_string(p.node, "title"))));
        auto hit = button(*ctx_, mk(*root, next_id_++), cfg);
        icon(open ? "chevronDown" : "chevronRight", theme::text_secondary(), 16,
             {&hit.ent(), 4, 2});
        TextStyle ts = body(ground, dim);
        ts.weight = Weight::Medium;
        text_block(el::prop_string(p.node, "title"), w - 24, ts,
                   {&hit.ent(), 3, 4}, "element_collapsible_title");
        if (hit) {
            st_.toggled[key] = !open;
            changed();
        }
        if (body_h) {
            Entity* b = box({root, 6, 20}, w - 20, body_h,
                            FlexDirection::Column, "element_collapsible_body");
            if (open)
                column(p, w - 20, b, ground, 8, dim);
            else
                text_block(el::prop_string(p.node, "summary"), w - 20,
                           supporting(ground, dim), {b, 0, 0},
                           "element_collapsible_summary");
        }
        return h;
    }
    if (t == "std/Tabs" || t == "std/Toggle") {
        std::string key = slot(p);
        std::vector<std::pair<std::string, std::string>> opts;  // id,label
        std::string current;
        bool counts = el::prop_bool(p.node, "counts");
        if (t == "std/Tabs") {
            for (auto& o : detail_ui::objects(el::prop(p.node, "options"), 12))
                opts.emplace_back(el::field_string(o, "id"),
                                  el::field_string(o, "label"));
            current = st_.choice.count(key)
                          ? st_.choice[key]
                          : el::prop_string(p.node, "default");
            if (current.empty() && !opts.empty()) current = opts[0].first;
        } else {
            if (!st_.toggled.count(key))
                st_.toggled[key] = el::prop_bool(p.node, "pressed");
        }
        auto admits = [&](const el::Planned& c) {
            auto tags = el::tags_of(c.node);
            if (t == "std/Tabs")
                return tags.empty() || el::has_tag(c.node, current);
            bool tagged = el::has_tag(c.node, el::prop_string(p.node, "shows"));
            return tags.empty() || (st_.toggled[key] ? tagged : !tagged);
        };
        // Untagged always show? Reference filters tagged pieces; keep untagged.
        float body_h = column(p, w, nullptr, ground, 8, dim, admits);
        // The shared control label: 11 medium, as the reference's code
        // preview segments wear. The track is the segment plus its inset,
        // so zoomed labels don't clip against a pinned 28.
        const float seg_h =
            std::max(22.0f, line_h_for(theme::type::DESIGN_BUTTON) + 8.0f);
        float h = seg_h + 6 + (body_h ? 8 + body_h : 0);
        if (!drawing() || !at.parent) return h;
        Entity* root = box(at, w, h, FlexDirection::Column,
                           t == "std/Tabs" ? "element_tabs" : "element_toggle");
        Entity* seg =
            box({root, 0, 0}, w, seg_h + 6, FlexDirection::Row, "element_segments",
                tint(theme::text_primary(), .06f, ground), 7);
        auto segbtn = [&](std::string label, bool on, float left,
                          std::string name) {
            float bw = std::ceil(theme::text_px(
                           label, theme::type::DESIGN_BUTTON, Weight::Medium)) +
                       20;
            auto cfg = hanabi::ui::built_config(ComponentConfig{}
                           .with_label(label)
                           .with_size(ComponentSize{pixels(bw), pixels(seg_h)})
                           .with_text_inset(0, 0)
                           .with_margin(Margin{.top = pixels(3.0f),
                                               .left = pixels(left)})
                           .with_custom_background(
                               on ? theme::panel_bg_2()
                                  : tint(theme::text_primary(), .06f, ground))
                           .with_custom_hover_bg(theme::hover_over(ground))
                           .with_corner_radius(5)
                           .with_custom_text_color(on ? theme::text_primary()
                                                      : theme::text_secondary())
                           .with_font_size(theme::type::DESIGN_BUTTON)
                           .with_font_weight(Weight::Medium)
                           .with_alignment(TextAlignment::Center)
                           .with_cursor(afterhours::ui::CursorType::Pointer)
                           .with_debug_name(name));
            if (on) cfg.with_border(hairline(ground), pixels(1));
            return (bool) button(*ctx_, mk(*seg, next_id_++), cfg);
        };
        if (t == "std/Tabs") {
            bool first = true;
            for (auto& [id, label] : opts) {
                int n = 0;
                for (auto& c : p.children)
                    if (el::has_tag(c.node, id)) n++;
                std::string shown =
                    label + (counts ? " " + std::to_string(n) : "");
                if (segbtn(shown, id == current, first ? 3.0f : 2.0f,
                           "element_tab_" + sanitized(id))) {
                    st_.choice[key] = id;
                    changed();
                }
                first = false;
            }
        } else {
            int n = 0;
            for (auto& c : p.children)
                if (el::has_tag(c.node, el::prop_string(p.node, "shows"))) n++;
            std::string label =
                st_.toggled[key] &&
                        !el::prop_string(p.node, "pressedLabel").empty()
                    ? el::prop_string(p.node, "pressedLabel")
                    : el::prop_string(p.node, "label");
            if (counts) label += " " + std::to_string(n);
            if (segbtn(label, st_.toggled[key], 3, "element_toggle_button")) {
                st_.toggled[key] = !st_.toggled[key];
                changed();
            }
        }
        if (body_h)
            column(p, w,
                   box({root, 8, 0}, w, body_h, FlexDirection::Column,
                       "element_tabs_body"),
                   ground, 8, dim, admits);
        return h;
    }
    if (t == "std/Toolbar") {
        float title_h = el::prop_string(p.node, "title").empty() ? 0 : 20;
        float kids = column(p, w, nullptr, ground, 8, dim);
        float h = title_h +
                  (el::prop_string(p.node, "subtitle").empty() ? 0 : 16) +
                  (kids ? 6 + kids : 0);
        if (!drawing() || !at.parent) return h;
        Entity* root = box(at, w, h, FlexDirection::Column, "element_toolbar");
        if (title_h)
            text_block(el::prop_string(p.node, "title"), w,
                       {theme::type::TITLE, theme::text_primary(),
                        Weight::SemiBold, line_h_for(theme::type::TITLE)},
                       {root, 0, 0}, "element_toolbar_title");
        if (!el::prop_string(p.node, "subtitle").empty())
            text_block(el::prop_string(p.node, "subtitle"), w,
                       supporting(ground), {root, 0, 0},
                       "element_toolbar_subtitle");
        if (kids)
            column(p, w,
                   box({root, 6, 0}, w, kids, FlexDirection::Column,
                       "element_toolbar_children"),
                   ground, 8, dim);
        return h;
    }
    return column(p, w, at.parent, ground, 8, dim);
}

inline float Renderer::list_kind(const el::Planned& p, float w, Place at,
                                 Color ground, float dim) {
    auto items = detail_ui::objects(el::prop(p.node, "items"), 50);
    std::string key = slot(p);
    bool all = st_.toggled[key + "|all"];
    int show_first = el::prop_int(p.node, "showFirst", 0, 50, 0);
    size_t shown = (!all && show_first > 0)
                       ? std::min<size_t>(items.size(), show_first)
                       : items.size();
    bool compact = el::prop_string(p.node, "density") == "compact";
    float pad = compact ? 4 : 7;
    auto draw = [&](Entity* parent) {
        float y = 0;
        if (!el::prop_string(p.node, "title").empty())
            y += text_block(el::prop_string(p.node, "title"), w,
                            {theme::type::TITLE, theme::text_primary(),
                             Weight::SemiBold, line_h_for(theme::type::TITLE)},
                            {parent, 0, 0}, "element_itemlist_title") +
                 6;
        for (size_t i = 0; i < shown; i++) {
            auto& it = items[i];
            bool lead = !el::field_string(it, "icon").empty() ||
                        el::field(it, "person").is_object() ||
                        el::prop_bool(p.node, "numbered") ||
                        el::prop_bool(p.node, "checkable");
            const float face = 26.0f * card_scale();
            const float lead_w = lead ? std::max(34.0f, face + 8.0f) : 0.0f;
            float inner = w - lead_w - 90;  // reserve meta/badge
            TextStyle ts = body(ground, dim);
            ts.weight = Weight::Medium;
            ts.max_lines = el::prop_int(p.node, "lines", 0, 6, 0);
            float rh =
                text_block(el::field_string(it, "title"), inner, ts, {}, "x");
            if (!el::field_string(it, "description").empty()) {
                TextStyle s = supporting(ground, dim);
                s.max_lines = el::prop_int(p.node, "lines", 0, 6, 0);
                rh += 2 + text_block(el::field_string(it, "description"), inner,
                                     s, {}, "x");
            }
            rh = std::max({rh + 2 * pad, compact ? 30.0f : 38.0f,
                           lead ? face + pad : 0.0f});
            if (parent) {
                if (i && el::prop_bool(p.node, "dividers", true))
                    box({parent, 0, 0}, w, 1, FlexDirection::Column,
                        "element_item_divider", hairline(ground));
                Entity* row = box({parent, 0, 0}, w, rh, FlexDirection::Row,
                                  "element_item");
                if (lead) {
                    Entity* l = box({row, pad, 0}, lead_w, face, FlexDirection::Row,
                                    "element_item_lead");
                    if (el::prop_bool(p.node, "numbered"))
                        text_block(std::to_string(i + 1) + ".", 30,
                                   supporting(ground), {l, 0, 0},
                                   "element_item_num");
                    else if (el::prop_bool(p.node, "checkable") ||
                             it.contains("checked"))
                        box({l, 2, 0}, 16, 16, FlexDirection::Column,
                            "element_item_check",
                            el::field_bool(it, "checked") ? theme::accent()
                                                          : ground,
                            4, hairline(ground));
                    else if (el::field(it, "person").is_object()) {
                        std::string name =
                            el::field_string(el::field(it, "person"), "name");
                        if (name.empty())
                            name = el::field_string(el::field(it, "person"),
                                                    "unix");
                        auto cfg =
                            hanabi::ui::built_config(ComponentConfig{}
                                .with_label(detail_ui::initials(name))
                                .with_size(
                                    ComponentSize{pixels(face), pixels(face)})
                                .with_text_inset(0, 0)
                                .with_custom_background(
                                    tint(theme::accent(), .28f, ground))
                                .with_corner_radius(face / 2)
                                .with_custom_text_color(theme::text_primary())
                                .with_font_size(theme::type::points(10.0f))
                                .with_alignment(TextAlignment::Center)
                                .with_debug_name("element_face"));
                        div(*ctx_, mk(*l, next_id_++), cfg);
                    } else
                        icon(el::field_string(it, "icon"),
                             tone_color(el::field_string(it, "iconTone")), 18,
                             {l, 2, 0});
                }
                Entity* col = box({row, pad, 0}, inner, rh - 2 * pad,
                                  FlexDirection::Column, "element_item_text");
                if (!el::field_string(it, "href").empty())
                    link_text(el::field_string(it, "title"),
                              el::field_string(it, "href"), inner, {col, 0, 0},
                              ground, ts);
                else
                    text_block(el::field_string(it, "title"), inner, ts,
                               {col, 0, 0}, "element_item_title");
                if (!el::field_string(it, "description").empty()) {
                    TextStyle s = supporting(ground, dim);
                    s.max_lines = el::prop_int(p.node, "lines", 0, 6, 0);
                    text_block(el::field_string(it, "description"), inner, s,
                               {col, 2, 0}, "element_item_detail");
                }
                Entity* side = box({row, pad, 8}, 82, rh - 2 * pad,
                                   FlexDirection::Column, "element_item_side");
                std::string meta = el::field_string(it, "meta");
                if (it.contains("time")) {
                    if (auto n = el::finite_number(el::field(it, "time")))
                        meta = el::time::age_text(
                            (std::int64_t) *n,
                            hanabi::element_clock::slow_now());
                    else if (auto m = el::time::moment_of(
                                 el::field_string(it, "time")))
                        meta = el::time::age_text(
                            *m, hanabi::element_clock::slow_now());
                }
                if (el::field(it, "badge").is_object())
                    badge(el::field_string(el::field(it, "badge"), "label"),
                          el::field_string(el::field(it, "badge"), "tone"),
                          {side, 0, 0}, ground);
                else if (el::field(it, "figure").is_object())
                    text_block(el::string_of(
                                   el::field(el::field(it, "figure"), "value")),
                               82, body(ground), {side, 0, 0},
                               "element_item_figure");
                else if (!meta.empty()) {
                    TextStyle s = supporting(ground, dim);
                    s.align = TextAlignment::Right;
                    text_block(meta, 82, s, {side, 0, 0}, "element_item_meta");
                }
                auto trend = detail_ui::numbers(el::field(it, "trend"));
                if (trend.size() >= 2)
                    box({side, 4, 0}, 70, 18, FlexDirection::Column,
                        "element_item_trend", std::nullopt, 0, std::nullopt, 1,
                        [trend](RectangleType r) {
                            detail_ui::spark(r, trend, theme::accent());
                        });
            }
            y += (i && el::prop_bool(p.node, "dividers", true) ? 1 : 0) + rh;
        }
        if (shown < items.size()) {
            if (parent) {
                const std::string label =
                    "Show all " + std::to_string(items.size());
                auto cfg =
                    hanabi::ui::built_config(ComponentConfig{}
                        .with_label(label)
                        .with_size(ComponentSize{pixels(action_w(label, 110.0f)),
                                                 pixels(action_h())})
                        .with_text_inset(0, 0)
                        .with_margin(Margin{.top = pixels(6.0f)})
                        .with_transparent_bg()
                        .with_custom_hover_bg(theme::hover_over(ground))
                        .with_corner_radius(6)
                        .with_custom_text_color(ink_on(theme::link(), ground))
                        .with_font_size(theme::type::DESIGN_BUTTON)
                        .with_font_weight(Weight::Medium)
                        .with_debug_name("element_show_all"));
                if (button(*ctx_, mk(*parent, next_id_++), cfg)) {
                    st_.toggled[key + "|all"] = true;
                    changed();
                }
            }
            y += 6 + action_h();
        }
        return y;
    };
    float h = draw(nullptr);
    if (!drawing() || !at.parent) return h;
    draw(box(at, w, h, FlexDirection::Column, "element_itemlist"));
    return h;
}

// ---- table (EL-4)
// ---------------------------------------------------------------

inline float Renderer::table(const el::Planned& p, float w, Place at,
                             Color ground, float dim) {
    namespace fmt = hanabi::element_formats;
    std::vector<std::string> cols;
    if (el::prop(p.node, "cols").is_array())
        for (auto& c : el::prop(p.node, "cols"))
            if (cols.size() < 40) cols.push_back(el::string_of(c));
    std::vector<el::Json> rows;
    if (el::prop(p.node, "rows").is_array())
        for (auto& r : el::prop(p.node, "rows"))
            if (r.is_array() && rows.size() < 500) rows.push_back(r);
    size_t ncols = cols.size();
    for (auto& r : rows)
        ncols = std::max(ncols, std::min<size_t>(r.size(), 40));
    if (ncols == 0)
        return text_block(p.node.own.value_or(""), w, body(ground, dim), at,
                          "element_table");
    cols.resize(ncols);
    auto str_at = [&](const char* k, size_t i) {
        auto& v = el::prop(p.node, k);
        return v.is_array() && i < v.size() && v[i].is_string()
                   ? v[i].get<std::string>()
                   : std::string();
    };
    std::vector<std::string> formats(ncols), aligns(ncols), units(ncols);
    for (size_t i = 0; i < ncols; i++) {
        formats[i] = str_at("formats", i);
        if (formats[i].empty()) formats[i] = "text";
        aligns[i] = str_at("align", i);
        units[i] = str_at("units", i);
        if (aligns[i].empty())
            aligns[i] = fmt::is_figure(formats[i]) ? "right" : "left";
    }
    std::string key = slot(p);
    // The card's own props, or the reader's standing ask for tools on every
    // table. One answer per tool, decided here because measure and draw are
    // this same pass. A filter or sort the reader set while the setting was
    // on stops applying when it goes off, rather than narrowing a table
    // that no longer shows the control that could undo it; the state itself
    // stays, so turning the setting back on finds it.
    const bool filter_on = h_.table_tools || el::prop_bool(p.node, "filter");
    const bool copy_on = h_.table_tools || el::prop_bool(p.node, "copy");
    const bool sortable_on =
        h_.table_tools || el::prop_bool(p.node, "sortable");
    std::string query =
        filter_on ? detail_ui::lower(st_.text[key + "|filter"]) : std::string();
    std::vector<size_t> order;
    for (size_t i = 0; i < rows.size(); i++) {
        if (!query.empty()) {
            bool hit = false;
            for (size_t c = 0; c < ncols && c < rows[i].size(); c++)
                if (detail_ui::lower(
                        fmt::cell_text(rows[i][c], formats[c], units[c]))
                        .find(query) != std::string::npos)
                    hit = true;
            if (!hit) continue;
        }
        order.push_back(i);
    }
    if (sortable_on && st_.sort.count(key)) {
        auto [col, asc] = st_.sort[key];
        std::vector<el::Json> subset;
        for (auto i : order) subset.push_back(rows[i]);
        auto sorted = fmt::sorted_rows(subset, col, asc);
        std::vector<size_t> next;
        for (auto i : sorted) next.push_back(order[i]);
        order = next;
    }
    int max_rows = el::prop_int(p.node, "maxRows", 0, 500, 0);
    int page_size = el::prop_int(p.node, "pageSize", 0, 500, 0);
    size_t total_shown = order.size();
    size_t hidden = 0;
    if (max_rows > 0 && order.size() > (size_t) max_rows && page_size == 0) {
        hidden = order.size() - max_rows;
        order.resize(max_rows);
    }
    int pages = 1, page = 0;
    if (page_size > 0) {
        pages = std::max(1, (int) ((order.size() + page_size - 1) / page_size));
        page = std::clamp(st_.page[key], 0, pages - 1);
        std::vector<size_t> slice;
        for (size_t i = page * page_size;
             i < std::min(order.size(), (size_t) (page + 1) * page_size); i++)
            slice.push_back(order[i]);
        order = slice;
    }
    bool has_action =
        el::prop(p.node, "rowAction").is_object() && !p.node.instance.empty();
    float row_action_w = has_action ? 92 : 0;
    // column widths: natural capped, short columns hold one line
    float avail = w - row_action_w;
    std::vector<float> widths(ncols, 60);
    std::vector<bool> short_col(ncols, true);
    for (size_t c = 0; c < ncols; c++) {
        float nat =
            theme::text_px(words_of(cols[c]), theme::type::TABLE_HEADER, Weight::SemiBold) + 18;
        for (auto& i : order) {
            if (c >= rows[i].size()) continue;
            std::string s =
                words_of(fmt::cell_text(rows[i][c], formats[c], units[c]));
            if (s.size() > 24) short_col[c] = false;
            nat = std::max(nat, std::min(280.0f, (float) theme::text_px(
                                                     s, theme::type::BODY) +
                                                     18));
        }
        if (formats[c] == "sparkline") nat = 90;
        widths[c] = std::clamp(nat, 52.0f, 300.0f);
    }
    float sum = 0;
    for (auto x : widths) sum += x;
    if (sum > avail) {  // shrink long columns first
        float excess = sum - avail;
        for (int pass = 0; pass < 2 && excess > 0; pass++)
            for (size_t c = 0; c < ncols && excess > 0; c++) {
                if (pass == 0 && short_col[c]) continue;
                float take = std::min(excess, widths[c] - 52);
                if (take > 0) {
                    widths[c] -= take;
                    excess -= take;
                }
            }
    } else if (sum < avail && ncols) {  // slack spreads the way the reference's
                                        // grid spreads it
        for (auto& x : widths) x += (avail - sum) / ncols;
    }
    // Off keeps the heuristic -- short columns on one line, long ones
    // wrapped -- so nothing truncates by default. On wraps everything,
    // headers included, and the rows grow by what they took.
    const bool wrap_on = st_.toggled[key + "|wrap"];
    auto cell_style = [&](size_t c, bool head = false) {
        TextStyle s =
            head ? TextStyle{theme::type::TABLE_HEADER,
                             theme::text_primary(), Weight::SemiBold,
                             line_h_for(theme::type::TABLE_HEADER)}
                 : body(ground, dim);
        s.align = aligns[c] == "right"    ? TextAlignment::Right
                  : aligns[c] == "center" ? TextAlignment::Center
                                          : TextAlignment::Left;
        if (fmt::is_figure(formats[c]) && !head) s.mono = false;
        return s;
    };
    auto cell_h = [&](const el::Json& v, size_t c) {
        if (formats[c] == "sparkline" || (v.is_array() && formats[c] != "ci"))
            return 22.0f;
        std::string s = fmt::cell_text(v, formats[c], units[c]);
        TextStyle st = cell_style(c);
        if (short_col[c] && !wrap_on) st.max_lines = 1;
        float h = s.empty() ? 16 : text_block(s, widths[c] - 16, st, {}, "x");
        if (v.is_object() && !el::field_string(v, "description").empty())
            h += 2 + text_block(el::field_string(v, "description"),
                                widths[c] - 16, supporting(ground), {}, "x");
        if (v.is_object() && v.contains("badge")) h = std::max(h, badge_h() + 1.0f);
        return h;
    };
    const bool tools = filter_on || copy_on;
    auto groups = detail_ui::objects(el::prop(p.node, "groups"), 20);
    auto draw = [&](Entity* parent) {
        float y = 0;
        if (!el::prop_string(p.node, "caption").empty())
            y += text_block(el::prop_string(p.node, "caption"), w,
                            supporting(ground, dim), {parent, 0, 0},
                            "element_table_caption") +
                 6;
        if (tools) {
            const float tools_h = std::max({28.0f, field_h(26.0f) + 2.0f,
                                            action_h() + 4.0f});
            if (parent) {
                Entity* row = box({parent, y ? 0.0f : 0, 0}, w, tools_h,
                                  FlexDirection::Row, "element_table_tools");
                if (filter_on) {
                    std::string before = st_.text[key + "|filter"];
                    hanabi::ui::edged_text_input(
                        *ctx_, mk(*row, next_id_++), st_.text[key + "|filter"],
                        ComponentConfig{}
                            .with_size(
                                ComponentSize{pixels(180.0f), pixels(field_h(26.0f))})
                            .with_custom_background(theme::panel_bg_2())
                            .with_border(theme::border(), pixels(1))
                            .with_corner_radius(6),
                        "element_table_filter", theme::type::INPUT, "Filter rows");
                    if (st_.text[key + "|filter"] != before) {
                        st_.page[key] = 0;
                        changed();
                    }
                }
                if (copy_on) {
                    auto copybtn = [&](const char* label, std::string data,
                                       std::string note, const char* name) {
                        auto cfg =
                            hanabi::ui::built_config(ComponentConfig{}
                                .with_label(label)
                                .with_size(ComponentSize{
                                    pixels(action_w(label, 104.0f)),
                                    pixels(action_h())})
                                .with_text_inset(0, 0)
                                .with_margin(Margin{.left = pixels(8.0f),
                                                    .top = pixels(1.0f)})
                                .with_transparent_bg()
                                .with_custom_hover_bg(theme::hover_over(ground))
                                .with_border(hairline(ground), pixels(1))
                                .with_corner_radius(6)
                                .with_custom_text_color(theme::text_secondary())
                                .with_font_size(theme::type::DESIGN_BUTTON)
                                .with_font_weight(Weight::Medium)
                                .with_alignment(TextAlignment::Center)
                                .with_debug_name(name));
                        if (button(*ctx_, mk(*row, next_id_++), cfg)) {
                            hanabi::clipboard::set_text(data);
                            st_.note[key] = note;
                            changed();
                        }
                    };
                    std::vector<el::Json> shown;
                    for (auto i : order) shown.push_back(rows[i]);
                    copybtn("Copy CSV", fmt::table_csv(cols, shown),
                            "Copied CSV", "element_copy_csv");
                    std::vector<std::vector<std::string>> md;
                    for (auto i : order) {
                        std::vector<std::string> r;
                        for (size_t c = 0; c < ncols; c++)
                            r.push_back(
                                c < rows[i].size()
                                    ? words_of(fmt::cell_text(
                                          rows[i][c], formats[c], units[c]))
                                    : "");
                        md.push_back(r);
                    }
                    copybtn("Copy Markdown", fmt::table_markdown(cols, md),
                            "Copied Markdown", "element_copy_markdown");
                }
                if (!st_.note[key].empty())
                    text_block(st_.note[key], 120, supporting(ground),
                               {row, 5, 8}, "element_table_note");
            }
            y += tools_h + 6;
        }
        {
            if (parent) {
                Entity* row = box({parent, 0, 0}, w, 24, FlexDirection::Row,
                                  "element_table_wrap_row");
                // Indented with the table's own cells, not flush with the
                // card: the label belongs to the table under it.
                text_block("Wrap", std::max(40.0f, w - 58), body(ground, dim),
                           {row, 3, 8}, "element_table_wrap_label");
                auto cfg =
                    hanabi::ui::built_config(ComponentConfig{}
                        .with_size(ComponentSize{pixels(38.0f), pixels(24.0f)})
                        .with_margin(Margin{.left = pixels(8.0f)})
                        .with_transparent_bg()
                        .with_cursor(afterhours::ui::CursorType::Pointer)
                        .with_debug_name("element_table_wrap")
                        .with_on_draw_fg([wrap_on](RectangleType r) {
                            afterhours::draw_rectangle_rounded(
                                r, 1.0f, 12,
                                wrap_on ? theme::accent()
                                        : theme::switch_off_track());
                            afterhours::draw_circle_v(
                                afterhours::vec2{
                                    wrap_on ? r.x + r.width - 12 : r.x + 12,
                                    r.y + 12},
                                10,
                                // White either way. The filed switch-off
                                // knob is black at night, but this is the
                                // element switch the film shows, and its
                                // knob is white on the same stamp track.
                                Color{255, 255, 255, 255});
                        }));
                if (button(*ctx_, mk(*row, next_id_++), cfg)) {
                    st_.toggled[key + "|wrap"] = !wrap_on;
                    changed();
                }
            }
            // The row itself, no more. Counting 30 for a 24pt box left
            // 6pt of blank under every table, because flex lays out the
            // boxes and the ledger believes this number.
            y += 24;
        }
        if (!groups.empty()) {
            if (parent) {
                Entity* row = box({parent, 0, 0}, w, 20, FlexDirection::Row,
                                  "element_table_groups");
                size_t c = 0;
                for (auto& g : groups) {
                    int span = std::clamp(
                        (int) el::clamp_int(el::field(g, "span"), 1, 40, 1), 1,
                        40);
                    float gw = 0;
                    for (int i = 0; i < span && c < ncols; i++, c++)
                        gw += widths[c];
                    TextStyle s{theme::type::CAPTION,
                                theme::text_secondary(), Weight::SemiBold,
                                line_h_for(theme::type::CAPTION)};
                    s.align = TextAlignment::Center;
                    text_block(el::field_string(g, "label"), gw, s, {row, 2, 0},
                               "element_table_group");
                }
            }
            y += 20;
        }
        // Header: 31 plus its rule, or whatever wrapped labels took.
        float hh = 31;
        if (wrap_on)
            for (size_t c = 0; c < ncols; c++)
                hh = std::max(hh, text_block(cols[c], widths[c] - 16,
                                             cell_style(c, true), {}, "x") +
                                      12);
        if (parent) {
            Entity* head = box({parent, 0, 0}, w, hh, FlexDirection::Row,
                               "element_table_head");
            for (size_t c = 0; c < ncols; c++) {
                std::string label = cols[c];
                if (sortable_on && st_.sort.count(key) && st_.sort[key].first == (int) c)
                    label += st_.sort[key].second ? " \xe2\x86\x91"
                                                  : " \xe2\x86\x93";
                TextStyle s = cell_style(c, true);
                if (!wrap_on) s.max_lines = 1;
                if (sortable_on) {
                    auto cfg =
                        hanabi::ui::built_config(ComponentConfig{}
                            .with_size(
                                ComponentSize{pixels(widths[c]), pixels(hh)})
                            .with_transparent_bg()
                            .with_custom_hover_bg(theme::hover_over(ground))
                            .with_cursor(afterhours::ui::CursorType::Pointer)
                            .with_debug_name("element_table_sort_" +
                                             std::to_string(c)));
                    auto hit = button(*ctx_, mk(*head, next_id_++), cfg);
                    text_block(label, widths[c] - 16, s, {&hit.ent(), 5, 8},
                               "element_table_header");
                    if (hit) {
                        bool asc = !(st_.sort.count(key) &&
                                     st_.sort[key].first == (int) c &&
                                     st_.sort[key].second);
                        st_.sort[key] = {(int) c, asc};
                        changed();
                    }
                } else {
                    Entity* cell =
                        box({head, 0, 0}, widths[c], hh, FlexDirection::Column,
                            "element_table_head_cell");
                    text_block(label, widths[c] - 16, s, {cell, 5, 8},
                               "element_table_header");
                }
            }
        }
        y += hh;
        if (parent)
            box({parent, 0, 0}, w, 1, FlexDirection::Column,
                "element_table_rule", hairline(ground));
        y += 1;
        auto draw_row = [&](const std::vector<el::Json>& cells, bool total,
                            size_t src_index) {
            float rh = 31;
            for (size_t c = 0; c < ncols && c < cells.size(); c++)
                rh = std::max(rh, cell_h(cells[c], c) + 12);
            if (parent) {
                Entity* row =
                    box({parent, 0, 0}, w, rh, FlexDirection::Row,
                        total ? "element_table_total" : "element_table_row",
                        total ? std::optional<Color>(
                                    tint(theme::text_primary(), .05f, ground))
                              : std::nullopt);
                for (size_t c = 0; c < ncols; c++) {
                    el::Json v = c < cells.size() ? cells[c] : el::Json();
                    Entity* cell =
                        box({row, 0, 0}, widths[c], rh, FlexDirection::Column,
                            "element_table_cell");
                    TextStyle s = cell_style(c);
                    if (short_col[c] && !wrap_on) s.max_lines = 1;
                    if (total) s.weight = Weight::SemiBold;
                    // delta tone against higherIsBetter
                    if (formats[c] == "delta" && el::finite_number(v)) {
                        double n = *el::finite_number(v);
                        bool hib = true;
                        auto& hb = el::prop(p.node, "higherIsBetter");
                        if (hb.is_array() && c < hb.size() &&
                            hb[c].is_boolean())
                            hib = hb[c].get<bool>();
                        if (n != 0)
                            s.ink =
                                ink_on((n > 0) == hib ? tone_color("success")
                                                      : theme::destructive(),
                                       ground);
                    }
                    std::string text = fmt::cell_text(v, formats[c], units[c]);
                    if (formats[c] == "sparkline" ||
                        (v.is_array() && formats[c] != "ci")) {
                        auto vals = detail_ui::numbers(v);
                        box({cell, 6, 8}, widths[c] - 16, 20,
                            FlexDirection::Column, "element_table_spark",
                            std::nullopt, 0, std::nullopt, 1,
                            [vals](RectangleType r) {
                                detail_ui::spark(r, vals, theme::accent());
                            });
                    } else if (v.is_object() && v.contains("badge")) {
                        Entity* r =
                            box({cell, 6, 8}, widths[c] - 16, badge_h() + 1.0f,
                                FlexDirection::Row, "element_table_badge_row");
                        badge(text, el::field_string(v, "badge"),
                              {r, 0,
                               aligns[c] == "right"
                                   ? std::max(0.0f, widths[c] - 90)
                                   : 0.0f},
                              ground);
                    } else if (v.is_object() &&
                               el::field(v, "person").is_object()) {
                        Entity* r =
                            box({cell, 5, 8}, widths[c] - 16, 22,
                                FlexDirection::Row, "element_table_person");
                        box({r, 0, 0}, 20, 20, FlexDirection::Column,
                            "element_face", tint(theme::accent(), .28f, ground),
                            10);
                        text_block(text, widths[c] - 42, s, {r, 2, 6},
                                   "element_table_text");
                    } else {
                        std::string href =
                            v.is_object() ? el::field_string(v, "href") : "";
                        // bare D123 / T123 links
                        if (href.empty() && v.is_string() && text.size() > 1 &&
                            (text[0] == 'D' || text[0] == 'T') &&
                            std::all_of(
                                text.begin() + 1, text.end(),
                                [](char ch) { return ch >= '0' && ch <= '9'; }))
                            href = h_.tracker_base.empty()
                                       ? ""
                                       : h_.tracker_base +
                                             (h_.tracker_base.back() == '/' ? "" : "/") + text;
                        if (!href.empty())
                            link_text(text, href, widths[c] - 16, {cell, 6, 8},
                                      ground, s);
                        else if (!text.empty())
                            text_block(text, widths[c] - 16, s, {cell, 6, 8},
                                       "element_table_text");
                        if (v.is_object() &&
                            !el::field_string(v, "description").empty()) {
                            // below first line: cell is column, next child
                            // flows
                            text_block(el::field_string(v, "description"),
                                       widths[c] - 16, supporting(ground, dim),
                                       {cell, 2, 8}, "element_table_detail");
                        }
                    }
                }
                if (has_action && !total) {
                    auto action = el::prop(p.node, "rowAction");
                    el::Json per = action;
                    auto& pr = el::field(action, "perRow");
                    if (pr.is_array() && src_index < pr.size() &&
                        pr[src_index].is_object())
                        per = pr[src_index];
                    el::Json b = per;
                    el::Json cells_json = el::Json::array();
                    for (auto& v : rows[src_index])
                        cells_json.push_back(
                            v.is_object()
                                ? el::Json(el::field_string(v, "text"))
                            : v.is_array() ? el::Json()
                                           : v);
                    b["_payload"] =
                        el::Json{{"id", el::field_string(per, "id")},
                                 {"index", src_index},
                                 {"cells", cells_json}};
                    // per-row slot via row_key_ temporary
                    std::string saved = row_key_;
                    row_key_ = "table" + std::to_string(src_index);
                    button_row(p, {b}, row_action_w - 8, {row, 4, 4}, ground,
                               "row_action");
                    row_key_ = saved;
                }
            }
            return rh;
        };
        for (size_t ri = 0; ri < order.size(); ri++) {
            std::vector<el::Json> cells;
            for (auto& v : rows[order[ri]]) cells.push_back(v);
            y += draw_row(cells, false, order[ri]);
            // Every row keeps its rule, the last one included: a table
            // that just stops reads as though more rows were cut off.
            if (parent)
                box({parent, 0, 0}, w, 1, FlexDirection::Column,
                    "element_table_rule",
                    tint(theme::text_secondary(), .12f, ground));
            y += 1;
        }
        // totals
        auto& totals = el::prop(p.node, "totals");
        if (totals.is_array() || (totals.is_boolean() && totals.get<bool>())) {
            std::vector<el::Json> cells(ncols);
            if (totals.is_array())
                for (size_t c = 0; c < ncols && c < totals.size(); c++)
                    cells[c] = totals[c];
            else {
                cells[0] = hidden || pages > 1 || !query.empty() ? "Total shown"
                                                                 : "Total";
                for (size_t c = 1; c < ncols; c++)
                    if (fmt::sums(formats[c])) {
                        double s = 0;
                        bool any = false;
                        for (auto i : order)
                            if (c < rows[i].size() &&
                                el::finite_number(rows[i][c])) {
                                s += *el::finite_number(rows[i][c]);
                                any = true;
                            }
                        if (any) cells[c] = s;
                    }
            }
            if (order.empty()) {
                if (parent)
                    box({parent, 0, 0}, w, 1, FlexDirection::Column,
                        "element_table_rule", hairline(ground));
                y += 1;
            }
            y += draw_row(cells, true, 0);
            if (parent)
                box({parent, 0, 0}, w, 1, FlexDirection::Column,
                    "element_table_rule", hairline(ground));
            y += 1;
        }
        if (hidden)
            y += 4 + text_block("(+" + std::to_string(hidden) + " more rows)",
                                w, supporting(ground, dim), {parent, 4, 0},
                                "element_table_more");
        if (pages > 1) {
            if (parent) {
                Entity* row = box({parent, 6, 0}, w, action_h(), FlexDirection::Row,
                                  "element_table_pager");
                auto pg = [&](const char* label, bool dis, float left,
                              const char* name) {
                    auto cfg =
                        hanabi::ui::built_config(ComponentConfig{}
                            .with_label(label)
                            .with_size(
                                ComponentSize{pixels(action_w(label, 76.0f)),
                                              pixels(action_h())})
                            .with_text_inset(0, 0)
                            .with_margin(Margin{.left = pixels(left)})
                            .with_transparent_bg()
                            .with_custom_hover_bg(theme::hover_over(ground))
                            .with_border(hairline(ground), pixels(1))
                            .with_corner_radius(6)
                            .with_custom_text_color(
                                dis ? theme::text_faint()
                                    : theme::text_secondary())
                            .with_font_size(theme::type::DESIGN_BUTTON)
                            .with_font_weight(Weight::Medium)
                            .with_alignment(TextAlignment::Center)
                            .with_disabled(dis)
                            .with_debug_name(name));
                    return (bool) button(*ctx_, mk(*row, next_id_++), cfg) &&
                           !dis;
                };
                if (pg("Previous", page == 0, 0, "element_table_prev")) {
                    st_.page[key] = page - 1;
                    changed();
                }
                const std::string page_label = "Page " +
                                               std::to_string(page + 1) +
                                               " of " + std::to_string(pages);
                text_block(page_label,
                           std::max(110.0f,
                                    std::ceil(theme::text_px(page_label,
                                                             theme::type::SM)) +
                                        4.0f),
                           supporting(ground), {row, 5, 8},
                           "element_table_page");
                if (pg("Next", page + 1 >= pages, 8, "element_table_next")) {
                    st_.page[key] = page + 1;
                    changed();
                }
            }
            y += 6 + action_h();
        }
        if (order.empty())
            y += text_block(
                     query.empty() ? "No rows." : "No rows match the filter.",
                     w, supporting(ground, dim), {parent, 8, 8},
                     "element_table_empty") +
                 8;
        (void) total_shown;
        return y;
    };
    float h = draw(nullptr);
    if (!drawing() || !at.parent) return h;
    draw(box(at, w, h, FlexDirection::Column, "element_table"));
    return h;
}

// ---- chart (EL-7)
// ---------------------------------------------------------------
//
// Own marks at a 190pt plot: bar/line/area (stacked, percent, horizontal,
// references, annotations as notes), pie/donut, scatter with trend, histogram,
// box, slope, funnel, and sankey as proportional bands. Hover values are not
// attempted -- hit testing inside a scrolling immediate-mode row needs the
// transcript's pointer, which this renderer does not own -- but quiet notes
// say what could not draw, and a click on the plot sends `select` for the
// nearest category where an instance exists.

namespace detail_ui {
inline Color series_color(size_t i, const std::string& tone) {
    if (!tone.empty() && tone != "neutral") return tone_color(tone);
    static const Color k[] = {{88, 166, 255, 255},  {63, 185, 80, 255},
                              {210, 153, 34, 255},  {248, 81, 73, 255},
                              {163, 113, 247, 255}, {57, 197, 207, 255},
                              {240, 136, 62, 255},  {121, 192, 255, 255}};
    return k[i % 8];
}
inline std::string figure(double v) {
    return hanabi::element_formats::compact(v);
}
}  // namespace detail_ui

inline float Renderer::chart(const el::Planned& p, float w, Place at,
                             Color ground, float dim) {
    std::string kind = el::prop_string(p.node, "kind");
    if (kind.empty()) kind = "bar";
    auto converted = el::element_chart_from_props(p.node.props);
    std::vector<std::string> notes;
    if (!el::prop(p.node, "renderer").is_null())
        notes.push_back(
            "Drawn with Hanabi's marks; the named renderer is not used here.");
    if (el::prop_string(p.node, "yScale") == "log")
        notes.push_back(
            "A log scale cannot place zero or below; those values are not "
            "drawn.");
    if (kind == "slope" && converted && converted->categories.size() > 2)
        notes.push_back(
            "A slope chart draws its first two categories; the rest are not "
            "shown.");
    if (el::prop(p.node, "band").is_object())
        notes.push_back("The band is drawn behind its series.");
    if (el::prop(p.node, "facets").is_array())
        notes.push_back("Facets are drawn as one plot with every series.");
    bool special = kind == "scatter" || kind == "histogram" || kind == "box" ||
                   kind == "sankey";
    if (!special && (!converted || converted->series.empty())) {
        float h =
            text_block(el::prop_string(p.node, "title"), w,
                       {theme::type::TITLE, theme::text_primary(),
                        Weight::SemiBold, line_h_for(theme::type::TITLE)},
                       {}, "x") +
            6 +
            text_block("No series to draw.", w, supporting(ground), {}, "x");
        if (!drawing() || !at.parent) return h;
        Entity* root = box(at, w, h, FlexDirection::Column, "element_chart");
        text_block(el::prop_string(p.node, "title"), w,
                   {theme::type::TITLE, theme::text_primary(), Weight::SemiBold,
                    line_h_for(theme::type::TITLE)},
                   {root, 0, 0}, "element_chart_title");
        text_block("No series to draw.", w, supporting(ground, dim),
                   {root, 6, 0}, "element_chart_note");
        return h;
    }
    float title_h =
        el::prop_string(p.node, "title").empty()
            ? 0
            : text_block(el::prop_string(p.node, "title"), w,
                         {theme::type::TITLE, theme::text_primary(),
                          Weight::SemiBold, line_h_for(theme::type::TITLE)},
                         {}, "x") +
                  6;
    // legend names
    std::vector<std::pair<std::string, std::string>> legend;
    if (converted && (kind == "pie" || kind == "donut" || kind == "funnel")) {
        for (auto& c : converted->categories) legend.emplace_back(c, "");
    } else if (converted)
        for (auto& s : converted->series) legend.emplace_back(s.name, "");
    else if (kind == "scatter") {
        std::set<std::string> seen;
        for (auto& pt : detail_ui::objects(el::prop(p.node, "points"), 5000)) {
            std::string s = el::field_string(pt, "series");
            if (!s.empty() && seen.insert(s).second) legend.emplace_back(s, "");
        }
    }
    float legend_h = legend.size() > 1 || kind == "pie" || kind == "donut"
                         ? std::max(20.0f, line_h_for(theme::type::SM) + 5.0f)
                         : 0;
    float axis_h = (!el::prop_string(p.node, "xLabel").empty() ||
                    !el::prop_string(p.node, "yLabel").empty())
                       ? std::max(18.0f, line_h_for(theme::type::SM) + 3.0f)
                       : 0;
    // Chart labels keep the nominal 10 and 10.5 the code already spelled:
    // the sheets name no size for them, and inventing one wouldn't be a
    // fix. They're read here, while the column's scope is still open, and
    // captured below -- the draw callback runs long after it closed, so a
    // points() call inside it would size every label as though the reader
    // had never zoomed.
    const float label_px = theme::type::points(10.0f);
    const float big_label_px = theme::type::points(10.5f);
    const float label_line = line_h_for(label_px);
    float notes_h = 0;
    for (auto& n : notes)
        notes_h += text_block(n, w, supporting(ground), {}, "x") + 2;
    auto annotations = detail_ui::objects(el::prop(p.node, "annotations"), 20);
    for (auto& a : annotations)
        notes_h += text_block(el::field_string(a, "at") + " \xc2\xb7 " +
                                  el::field_string(a, "label"),
                              w, supporting(ground), {}, "x") +
                   2;
    float plot_h = 190;
    const float labels_h = std::max(22.0f, label_line + 9.0f);
    float h = title_h + plot_h + labels_h + axis_h + legend_h + notes_h;
    if (!drawing() || !at.parent) return h;
    Entity* root = box(at, w, h, FlexDirection::Column, "element_chart");
    if (title_h)
        text_block(el::prop_string(p.node, "title"), w,
                   {theme::type::TITLE, theme::text_primary(), Weight::SemiBold,
                    line_h_for(theme::type::TITLE)},
                   {root, 0, 0}, "element_chart_title");
    // capture data for draw callback
    el::Json props = p.node.props;
    std::string orientation = el::prop_string(p.node, "orientation");
    std::string stack = el::prop_string(p.node, "stack");
    bool zero = el::prop_bool(p.node, "zero", kind == "bar");
    bool logscale = el::prop_string(p.node, "yScale") == "log";
    auto conv = converted;
    box({root, title_h ? 6.0f : 0, 0}, w, plot_h + labels_h, FlexDirection::Column,
        "element_chart_plot", std::nullopt, 0, std::nullopt, 1,
        [conv, props, kind, ground, orientation, stack, zero, logscale, dim,
         label_px, big_label_px, label_line](RectangleType r) {
            Color grid = tint(theme::text_secondary(), .18f, ground);
            Color axis = tint(theme::text_secondary(), .45f, ground);
            float left = r.x + 44, right = r.x + r.width - 8, top = r.y + 8,
                  bottom = r.y + 190 - 8;
            auto text = [&](std::string s, float x, float y, float px,
                            Color c) {
                afterhours::draw_text(s.c_str(), x, y, px, c);
            };
            // A label cut to the room it actually has, measured at the size
            // it draws. Real points are about three tenths wider than the
            // raw numbers these gutters were tuned against.
            auto fit = [](const std::string& s, float max_w, float px) {
                return hanabi::text::fit_to_width(
                    s, max_w,
                    [px](const char* c) { return theme::text_px(c, px); });
            };
            auto gridlines = [&](double lo, double hi) {
                for (int i = 0; i <= 4; i++) {
                    float y = bottom - (bottom - top) * i / 4;
                    afterhours::draw_line_ex({left, y}, {right, y}, 1,
                                             i == 0 ? axis : grid);
                    double v = logscale
                                   ? std::exp(std::log(std::max(lo, 1e-9)) +
                                              (std::log(hi) -
                                               std::log(std::max(lo, 1e-9))) *
                                                  i / 4)
                                   : lo + (hi - lo) * i / 4;
                    std::string s = detail_ui::figure(v);
                    text(s, left - 6 - theme::text_px(s, label_px),
                         y - label_line / 2, label_px,
                         theme::text_secondary());
                }
            };
            auto y_of = [&](double v, double lo, double hi) {
                double t =
                    logscale ? (std::log(std::max(v, 1e-9)) -
                                std::log(std::max(lo, 1e-9))) /
                                   (std::log(hi) - std::log(std::max(lo, 1e-9)))
                             : (v - lo) / (hi - lo);
                return bottom -
                       (bottom - top) * (float) std::clamp(t, 0.0, 1.0);
            };
            if (kind == "pie" || kind == "donut") {
                if (!conv || conv->series.empty()) return;
                double total = 0;
                for (auto& pt : conv->series[0].points)
                    if (pt.second && *pt.second > 0) total += *pt.second;
                if (total <= 0) return;
                float cx = r.x + r.width / 2, cy = top + (bottom - top) / 2,
                      rad = std::min(bottom - top, r.width) / 2 - 6;
                double a = -1.5708;
                for (size_t i = 0; i < conv->series[0].points.size(); i++) {
                    auto& pt = conv->series[0].points[i];
                    if (!pt.second || *pt.second <= 0) continue;
                    double sweep = 6.28318 * (*pt.second / total);
                    int steps = std::max(2, (int) (sweep * 24));
                    Color c = detail_ui::series_color(i, "");
                    for (int s2 = 0; s2 < steps; s2++) {
                        double a1 = a + sweep * s2 / steps,
                               a2 = a + sweep * (s2 + 1) / steps;
                        afterhours::draw_triangle(
                            afterhours::vec2{cx, cy},
                            afterhours::vec2{cx + rad * (float) std::cos(a1),
                                             cy + rad * (float) std::sin(a1)},
                            afterhours::vec2{cx + rad * (float) std::cos(a2),
                                             cy + rad * (float) std::sin(a2)},
                            c);
                    }
                    double mid = a + sweep / 2;
                    std::string pct = std::to_string((long long) std::llround(
                                          *pt.second / total * 100)) +
                                      "%";
                    if (sweep > .35)
                        text(pct,
                             cx + (rad * .72f) * (float) std::cos(mid) -
                                 theme::text_px(pct, big_label_px) / 2,
                             cy + (rad * .72f) * (float) std::sin(mid) -
                                 label_line / 2,
                             big_label_px, Color{255, 255, 255, 255});
                    a += sweep;
                }
                if (kind == "donut")
                    afterhours::draw_circle_v(afterhours::vec2{cx, cy},
                                              rad * .55f, ground);
                return;
            }
            if (kind == "scatter") {
                auto pts = detail_ui::objects(el::field(props, "points"), 5000);
                if (pts.empty()) return;
                double xlo = 1e300, xhi = -1e300, ylo = 1e300, yhi = -1e300;
                std::map<std::string, size_t> groups;
                for (auto& pt : pts) {
                    double
                        x = el::finite_number(el::field(pt, "x")).value_or(0),
                        y = el::finite_number(el::field(pt, "y")).value_or(0);
                    xlo = std::min(xlo, x);
                    xhi = std::max(xhi, x);
                    ylo = std::min(ylo, y);
                    yhi = std::max(yhi, y);
                    if (!groups.count(el::field_string(pt, "series")))
                        groups[el::field_string(pt, "series")] = groups.size();
                }
                if (xhi == xlo) xhi = xlo + 1;
                if (yhi == ylo) yhi = ylo + 1;
                double xpad = (xhi - xlo) * .06, ypad = (yhi - ylo) * .08;
                xlo -= xpad;
                xhi += xpad;
                ylo -= ypad;
                yhi += ypad;
                gridlines(ylo, yhi);
                for (int i = 0; i <= 4; i++) {
                    double v = xlo + (xhi - xlo) * i / 4;
                    std::string s = detail_ui::figure(v);
                    text(s,
                         left + (right - left) * i / 4 -
                             theme::text_px(s, label_px) / 2,
                         bottom + 6, label_px,
                         theme::text_secondary());
                }
                if (el::field_bool(props, "trendline") && pts.size() >= 2) {
                    double sx = 0, sy = 0, sxx = 0, sxy = 0;
                    int n = pts.size();
                    for (auto& pt : pts) {
                        double x = el::finite_number(el::field(pt, "x"))
                                       .value_or(0),
                               y = el::finite_number(el::field(pt, "y"))
                                       .value_or(0);
                        sx += x;
                        sy += y;
                        sxx += x * x;
                        sxy += x * y;
                    }
                    double den = n * sxx - sx * sx;
                    if (den != 0) {
                        double m = (n * sxy - sx * sy) / den,
                               b = (sy - m * sx) / n;
                        afterhours::draw_line_ex(
                            {left, y_of(m * xlo + b, ylo, yhi)},
                            {right, y_of(m * xhi + b, ylo, yhi)}, 1.6f,
                            tint(theme::text_secondary(), .7f, ground));
                    }
                }
                for (auto& pt : pts) {
                    double
                        x = el::finite_number(el::field(pt, "x")).value_or(0),
                        y = el::finite_number(el::field(pt, "y")).value_or(0);
                    float px = left + (right - left) *
                                          (float) ((x - xlo) / (xhi - xlo));
                    afterhours::draw_circle_v(
                        afterhours::vec2{px, y_of(y, ylo, yhi)}, 3.5f,
                        detail_ui::series_color(
                            groups[el::field_string(pt, "series")], ""));
                }
                return;
            }
            if (kind == "histogram" || kind == "box") {
                if (kind == "histogram") {
                    auto bins =
                        detail_ui::objects(el::field(props, "bins"), 200);
                    if (bins.empty()) return;
                    double hi = 0;
                    for (auto& b : bins)
                        hi = std::max(hi,
                                      el::finite_number(el::field(b, "count"))
                                          .value_or(0));
                    if (hi <= 0) hi = 1;
                    gridlines(0, hi);
                    float bw = (right - left) / bins.size();
                    for (size_t i = 0; i < bins.size(); i++) {
                        double v =
                            el::finite_number(el::field(bins[i], "count"))
                                .value_or(0);
                        afterhours::draw_rectangle_rounded(
                            RectangleType{left + i * bw + 1, y_of(v, 0, hi),
                                          bw - 2, bottom - y_of(v, 0, hi)},
                            .12f, 6, detail_ui::series_color(0, ""));
                        if (bins.size() <= 12 || i % 3 == 0)
                            text(detail_ui::figure(
                                     el::finite_number(
                                         el::field(bins[i], "start"))
                                         .value_or(0)),
                                 left + i * bw, bottom + 6, label_px,
                                 theme::text_secondary());
                    }
                } else {
                    auto boxes =
                        detail_ui::objects(el::field(props, "boxes"), 40);
                    if (boxes.empty()) return;
                    double lo = 1e300, hi = -1e300;
                    for (auto& b : boxes) {
                        lo = std::min(
                            lo,
                            el::finite_number(el::field(b, "min")).value_or(0));
                        hi = std::max(
                            hi,
                            el::finite_number(el::field(b, "max")).value_or(0));
                    }
                    if (hi == lo) hi = lo + 1;
                    gridlines(lo, hi);
                    float bw = (right - left) / boxes.size();
                    for (size_t i = 0; i < boxes.size(); i++) {
                        auto& b = boxes[i];
                        float cx = left + bw * (i + .5f),
                              half = std::min(26.0f, bw * .3f);
                        auto Y = [&](const char* k) {
                            return y_of(
                                el::finite_number(el::field(b, k)).value_or(0),
                                lo, hi);
                        };
                        afterhours::draw_line_ex({cx, Y("min")}, {cx, Y("max")},
                                                 1.5f, axis);
                        afterhours::draw_rectangle(
                            RectangleType{cx - half, Y("q3"), half * 2,
                                          Y("q1") - Y("q3")},
                            tint(theme::accent(), .35f, ground));
                        afterhours::draw_rectangle_lines_ex(
                            RectangleType{cx - half, Y("q3"), half * 2,
                                          Y("q1") - Y("q3")},
                            1.5f, theme::accent());
                        afterhours::draw_line_ex({cx - half, Y("median")},
                                                 {cx + half, Y("median")}, 2,
                                                 theme::accent());
                        for (auto o :
                             detail_ui::numbers(el::field(b, "outliers")))
                            afterhours::draw_circle_v(
                                afterhours::vec2{cx, y_of(o, lo, hi)}, 2.5f,
                                theme::destructive());
                        std::string s =
                            fit(el::field_string(b, "label"),
                                std::max(24.0f, bw - 4.0f), label_px);
                        text(s, cx - theme::text_px(s, label_px) / 2, bottom + 6,
                             label_px,
                             theme::text_secondary());
                    }
                }
                return;
            }
            if (kind == "sankey") {
                auto flows = detail_ui::objects(el::field(props, "flows"), 200);
                if (flows.empty()) return;
                std::map<std::string, double> in, out;
                std::vector<std::string> ls, rs;
                for (auto& f : flows) {
                    double v = std::max(
                        0.0,
                        el::finite_number(el::field(f, "value")).value_or(0));
                    if (!out.count(el::field_string(f, "from")))
                        ls.push_back(el::field_string(f, "from"));
                    if (!in.count(el::field_string(f, "to")))
                        rs.push_back(el::field_string(f, "to"));
                    out[el::field_string(f, "from")] += v;
                    in[el::field_string(f, "to")] += v;
                }
                double total = 0;
                for (auto& [k, v] : out) total += v;
                if (total <= 0) return;
                float x1 = r.x + 110, x2 = r.x + r.width - 110;
                std::map<std::string, float> ly, ry;
                float y = top;
                for (auto& s : ls) {
                    ly[s] = y;
                    y += (bottom - top) * (float) (out[s] / total);
                }
                y = top;
                for (auto& s : rs) {
                    ry[s] = y;
                    y += (bottom - top) * (float) (in[s] / total);
                }
                std::map<std::string, float> loff = ly, roff = ry;
                size_t idx = 0;
                for (auto& f : flows) {
                    double v = std::max(
                        0.0,
                        el::finite_number(el::field(f, "value")).value_or(0));
                    float th = (bottom - top) * (float) (v / total);
                    float y1 = loff[el::field_string(f, "from")],
                          y2 = roff[el::field_string(f, "to")];
                    loff[el::field_string(f, "from")] += th;
                    roff[el::field_string(f, "to")] += th;
                    Color c =
                        tint(detail_ui::series_color(idx++, ""), .45f, ground);
                    // band as stepped quads along a smoothstep
                    for (int s2 = 0; s2 < 20; s2++) {
                        float t1 = s2 / 20.0f, t2 = (s2 + 1) / 20.0f;
                        auto sm = [](float t) { return t * t * (3 - 2 * t); };
                        float yy1 = y1 + (y2 - y1) * sm(t1),
                              yy2 = y1 + (y2 - y1) * sm(t2);
                        afterhours::draw_triangle(
                            {x1 + (x2 - x1) * t1, yy1},
                            {x1 + (x2 - x1) * t1, yy1 + th},
                            {x1 + (x2 - x1) * t2, yy2 + th}, c);
                        afterhours::draw_triangle(
                            {x1 + (x2 - x1) * t1, yy1},
                            {x1 + (x2 - x1) * t2, yy2 + th},
                            {x1 + (x2 - x1) * t2, yy2}, c);
                    }
                }
                for (auto& s : ls) {
                    const std::string shown = fit(s, x1 - r.x - 8, big_label_px);
                    text(shown, x1 - 8 - theme::text_px(shown, big_label_px),
                         ly[s] + 4, big_label_px, theme::text_primary());
                }
                for (auto& s : rs)
                    text(fit(s, r.x + r.width - x2 - 8, big_label_px), x2 + 8,
                         ry[s] + 4, big_label_px, theme::text_primary());
                return;
            }
            if (!conv) return;
            size_t ncats = kind == "slope"
                               ? std::min<size_t>(2, conv->categories.size())
                               : conv->categories.size();
            if (ncats == 0) return;
            // range (stacked sums, percent 100)
            double lo = zero ? 0 : 1e300, hi = -1e300;
            if (stack == "percent") {
                lo = 0;
                hi = 100;
            } else if (!stack.empty()) {
                lo = 0;
                for (size_t c = 0; c < ncats; c++) {
                    double s = 0;
                    for (auto& se : conv->series)
                        if (c < se.points.size() && se.points[c].second)
                            s += std::max(0.0, *se.points[c].second);
                    hi = std::max(hi, s);
                }
            } else
                for (auto& se : conv->series)
                    for (auto& pt : se.points)
                        if (pt.second) {
                            if (logscale && *pt.second <= 0) continue;
                            lo = std::min(lo, *pt.second);
                            hi = std::max(hi, *pt.second);
                        }
            for (auto& ref :
                 detail_ui::objects(el::field(props, "references"), 10))
                if (auto v = el::finite_number(el::field(ref, "value"))) {
                    lo = std::min(lo, *v);
                    hi = std::max(hi, *v);
                }
            if (hi <= lo) hi = lo + 1;
            if (!zero && stack.empty()) {
                double pad = (hi - lo) * .08;
                lo -= pad;
                hi += pad;
            }
            bool horiz = orientation == "horizontal" &&
                         (kind == "bar" || kind == "funnel");
            if (kind == "funnel" && !horiz) horiz = true;
            if (horiz) {
                float lab = 104;
                left = r.x + lab;
                size_t n = ncats * conv->series.size();
                float rh = (bottom - top) / std::max<size_t>(1, ncats);
                for (int i = 0; i <= 4; i++) {
                    float x = left + (right - left) * i / 4;
                    afterhours::draw_line_ex({x, top}, {x, bottom}, 1, grid);
                    const std::string s = detail_ui::figure(lo + (hi - lo) * i / 4);
                    text(s, x - theme::text_px(s, label_px) / 2, bottom + 6,
                         label_px, theme::text_secondary());
                }
                (void) n;
                for (size_t c = 0; c < ncats; c++) {
                    const std::string cat =
                        fit(conv->categories[c], lab - 8, big_label_px);
                    text(cat, left - 8 - theme::text_px(cat, big_label_px),
                         top + rh * c + rh / 2 - label_line / 2, big_label_px,
                         theme::text_secondary());
                    if (!stack.empty()) {
                        double base = 0, total = 0;
                        for (auto& se : conv->series)
                            if (c < se.points.size() && se.points[c].second)
                                total += std::max(0.0, *se.points[c].second);
                        for (size_t s2 = 0; s2 < conv->series.size(); s2++) {
                            double v = c < conv->series[s2].points.size()
                                           ? conv->series[s2]
                                                 .points[c]
                                                 .second.value_or(0)
                                           : 0;
                            v = std::max(0.0, v);
                            double vv = stack == "percent" && total > 0
                                            ? v / total * 100
                                            : v;
                            float x1 = left +
                                       (right - left) *
                                           (float) ((base - lo) / (hi - lo)),
                                  x2 = left + (right - left) *
                                                  (float) ((base + vv - lo) /
                                                           (hi - lo));
                            base += vv;
                            afterhours::draw_rectangle(
                                RectangleType{x1, top + rh * c + 3,
                                              std::max(0.0f, x2 - x1), rh - 6},
                                detail_ui::series_color(s2, ""));
                        }
                    } else
                        for (size_t s2 = 0; s2 < conv->series.size(); s2++) {
                            double v = c < conv->series[s2].points.size()
                                           ? conv->series[s2]
                                                 .points[c]
                                                 .second.value_or(0)
                                           : 0;
                            float bh = (rh - 6) / conv->series.size();
                            float x0 = left +
                                       (right - left) *
                                           (float) ((std::min(0.0, v) - lo) /
                                                    (hi - lo)),
                                  x1 = left +
                                       (right - left) *
                                           (float) ((std::max(0.0, v) - lo) /
                                                    (hi - lo));
                            afterhours::draw_rectangle_rounded(
                                RectangleType{x0, top + rh * c + 3 + s2 * bh,
                                              std::max(2.0f, x1 - x0), bh - 2},
                                .18f, 6,
                                detail_ui::series_color(
                                    kind == "funnel" ? c : s2, ""));
                            text(detail_ui::figure(v), x1 + 5,
                                 top + rh * c + 3 + s2 * bh, label_px,
                                 theme::text_secondary());
                        }
                }
                return;
            }
            gridlines(lo, hi);
            // references
            for (auto& ref :
                 detail_ui::objects(el::field(props, "references"), 10)) {
                auto v = el::finite_number(el::field(ref, "value"));
                if (!v) continue;
                float y = y_of(*v, lo, hi);
                for (float x = left; x < right; x += 8)
                    afterhours::draw_line_ex(
                        {x, y}, {std::min(right, x + 5), y}, 1.4f,
                        tone_color(el::field_string(ref, "tone").empty()
                                       ? "warning"
                                       : el::field_string(ref, "tone")));
                if (!el::field_string(ref, "label").empty()) {
                    const std::string s =
                        fit(el::field_string(ref, "label"), right - left, label_px);
                    text(s, right - theme::text_px(s, label_px),
                         y - label_line - 1, label_px, theme::text_secondary());
                }
            }
            float step = (right - left) / ncats;
            // category labels: at most ~8, never overlapping
            size_t every = std::max<size_t>(1, (ncats + 7) / 8);
            for (size_t c = 0; c < ncats; c += every) {
                // The room between drawn labels, not a byte count: 16 bytes
                // of the old 7.8pt fitted a step that 10pt doesn't.
                std::string s = fit(conv->categories[c],
                                    std::max(24.0f, step * every - 4.0f), label_px);
                text(s, left + step * (c + .5f) - theme::text_px(s, label_px) / 2,
                     bottom + 6, label_px, theme::text_secondary());
            }
            if (kind == "bar") {
                for (size_t c = 0; c < ncats; c++) {
                    if (!stack.empty()) {
                        double base = 0, total = 0;
                        for (auto& se : conv->series)
                            if (c < se.points.size() && se.points[c].second)
                                total += std::max(0.0, *se.points[c].second);
                        float bw = std::min(46.0f, step * .62f);
                        for (size_t s2 = 0; s2 < conv->series.size(); s2++) {
                            double v =
                                c < conv->series[s2].points.size()
                                    ? std::max(0.0, conv->series[s2]
                                                        .points[c]
                                                        .second.value_or(0))
                                    : 0;
                            double vv = stack == "percent" && total > 0
                                            ? v / total * 100
                                            : v;
                            afterhours::draw_rectangle(
                                RectangleType{left + step * (c + .5f) - bw / 2,
                                              y_of(base + vv, lo, hi), bw,
                                              y_of(base, lo, hi) -
                                                  y_of(base + vv, lo, hi)},
                                detail_ui::series_color(s2, ""));
                            base += vv;
                        }
                    } else {
                        float bw =
                            std::min(38.0f, step * .7f / conv->series.size());
                        for (size_t s2 = 0; s2 < conv->series.size(); s2++) {
                            if (c >= conv->series[s2].points.size() ||
                                !conv->series[s2].points[c].second)
                                continue;
                            double v = *conv->series[s2].points[c].second;
                            if (logscale && v <= 0) continue;
                            float x = left + step * (c + .5f) -
                                      bw * conv->series.size() / 2 + s2 * bw;
                            float y1 = y_of(std::max(v, lo > 0 ? lo : 0.0), lo,
                                            hi),
                                  y0 = y_of(std::min(v, 0.0) >= lo
                                                ? std::min(v, 0.0)
                                                : lo,
                                            lo, hi);
                            if (v < 0) {
                                y1 = y_of(0, lo, hi);
                                y0 = y_of(v, lo, hi);
                            }
                            afterhours::draw_rectangle_rounded(
                                RectangleType{x + 1, y1, bw - 2,
                                              std::max(2.0f, y0 - y1)},
                                .14f, 6, detail_ui::series_color(s2, ""));
                        }
                    }
                }
                return;
            }
            // line / area / slope; band and errors behind
            if (el::field(props, "band").is_object()) {
                auto b = el::field(props, "band");
                auto lower = el::field(b, "lower"),
                     upper = el::field(b, "upper");
                if (lower.is_array() && upper.is_array())
                    for (size_t c = 1;
                         c < ncats && c < lower.size() && c < upper.size();
                         c++) {
                        auto l0 = el::finite_number(lower[c - 1]),
                             u0 = el::finite_number(upper[c - 1]),
                             l1 = el::finite_number(lower[c]),
                             u1 = el::finite_number(upper[c]);
                        if (!l0 || !u0 || !l1 || !u1) continue;
                        float x0 = left + step * (c - .5f),
                              x1 = left + step * (c + .5f);
                        Color c2 = tint(theme::accent(), .16f, ground);
                        afterhours::draw_triangle({x0, y_of(*u0, lo, hi)},
                                                  {x0, y_of(*l0, lo, hi)},
                                                  {x1, y_of(*l1, lo, hi)}, c2);
                        afterhours::draw_triangle({x0, y_of(*u0, lo, hi)},
                                                  {x1, y_of(*l1, lo, hi)},
                                                  {x1, y_of(*u1, lo, hi)}, c2);
                    }
            }
            for (size_t s2 = 0; s2 < conv->series.size(); s2++) {
                Color c = detail_ui::series_color(s2, "");
                auto& se = conv->series[s2];
                std::optional<std::pair<float, float>> prev;
                for (size_t c2 = 0; c2 < ncats; c2++) {
                    if (c2 >= se.points.size() || !se.points[c2].second ||
                        (logscale && *se.points[c2].second <= 0)) {
                        prev.reset();
                        continue;
                    }
                    float x = kind == "slope"
                                  ? (c2 == 0 ? left + 50 : right - 50)
                                  : left + step * (c2 + .5f);
                    float y = y_of(*se.points[c2].second, lo, hi);
                    if (prev) {
                        if (kind == "area") {
                            Color f = tint(c, .20f, ground);
                            afterhours::draw_triangle(
                                {prev->first, prev->second},
                                {prev->first, bottom}, {x, bottom}, f);
                            afterhours::draw_triangle(
                                {prev->first, prev->second}, {x, bottom},
                                {x, y}, f);
                        }
                        // later series dashed, as fence plotter does
                        if (s2 % 2 == 1) {
                            float len =
                                std::hypot(x - prev->first, y - prev->second);
                            for (float d = 0; d < len; d += 9) {
                                float e = std::min(len, d + 5);
                                afterhours::draw_line_ex(
                                    {prev->first + (x - prev->first) * d / len,
                                     prev->second +
                                         (y - prev->second) * d / len},
                                    {prev->first + (x - prev->first) * e / len,
                                     prev->second +
                                         (y - prev->second) * e / len},
                                    2, c);
                            }
                        } else
                            afterhours::draw_line_ex(
                                {prev->first, prev->second}, {x, y}, 2, c);
                    }
                    if (s2 % 2 == 1)
                        afterhours::draw_rectangle(
                            RectangleType{x - 3, y - 3, 6, 6}, c);
                    else
                        afterhours::draw_circle_v(afterhours::vec2{x, y}, 3.2f,
                                                  c);
                    if (kind == "slope") {
                        const std::string s =
                            detail_ui::figure(*se.points[c2].second);
                        text(s,
                             c2 == 0 ? x - 8 - theme::text_px(s, big_label_px)
                                     : x + 8,
                             y - label_line / 2, big_label_px,
                             theme::text_secondary());
                    }
                    prev = {{x, y}};
                }
            }
            (void) dim;
        });
    if (axis_h) {
        std::string s = el::prop_string(p.node, "yLabel");
        if (!el::prop_string(p.node, "xLabel").empty())
            s += (s.empty() ? "" : "  \xc2\xb7  ") +
                 el::prop_string(p.node, "xLabel");
        if (!el::prop_string(p.node, "unit").empty())
            s += " (" + el::prop_string(p.node, "unit") + ")";
        TextStyle st = supporting(ground, dim);
        st.align = TextAlignment::Center;
        text_block(s, w, st, {root, 0, 0}, "element_chart_axis");
    }
    if (legend_h) {
        Entity* row = box({root, 2, 0}, w, legend_h - 2, FlexDirection::Row,
                          "element_chart_legend");
        bool first = true;
        for (size_t i = 0; i < legend.size(); i++) {
            box({row, 5, first ? 0.0f : 14.0f}, 10, 10, FlexDirection::Column,
                "element_chart_swatch",
                detail_ui::series_color(i, legend[i].second), 2);
            float lw =
                std::ceil(theme::text_px(legend[i].first, theme::type::SM)) + 6;
            text_block(legend[i].first, lw, supporting(ground, dim),
                       {row, 0, 5}, "element_chart_legend_label");
            first = false;
        }
    }
    for (auto& a : annotations)
        text_block(el::field_string(a, "at") + " \xc2\xb7 " +
                       el::field_string(a, "label"),
                   w, supporting(ground, dim), {root, 2, 0},
                   "element_chart_annotation");
    for (auto& n : notes)
        text_block(n, w, supporting(ground, dim), {root, 2, 0},
                   "element_chart_note");
    return h;
}

// ---- live pieces (EL-6)
// -----------------------------------------------------------

inline float Renderer::live_kind(const el::Planned& p, float w, Place at,
                                 Color ground, float dim) {
    if (p.node.type == "std/Query") {
        auto source = el::broker::query_source(p.node);
        if (!source.request)
            return text_block(source.reason, w, supporting(ground, dim), at,
                              "element_query_note");
        std::string error;
        bool waiting = false;
        auto result = broker_result(p, *source.request, error, waiting);
        if (!result) {
            std::string s = !error.empty() ? "Couldn't load live data: " + error
                                           : "Loading live data\xe2\x80\xa6";
            // Own text first when the broker cannot answer and the server
            // stamped it
            if (!error.empty() && p.node.own && !p.node.own->empty())
                s = *p.node.own;
            return text_block(s, w, supporting(ground, dim), at,
                              "element_query_note");
        }
        auto rows = el::rows::rows_of(*result, p.node);
        if (rows.empty()) {
            std::string s = el::prop_string(p.node, "empty");
            if (s.empty()) s = "Nothing here.";
            return text_block(s, w, supporting(ground, dim), at,
                              "element_query_empty");
        }
        // Template children from original node (planner left them unplanned)
        std::vector<el::Node> templ;
        for (auto& c : p.node.children)
            if (c.node) templ.push_back(*c.node);
        if (templ.empty()) {
            // broker's stamped text
            return text_block(p.node.own.value_or(""), w, body(ground, dim), at,
                              "element_query_text");
        }
        el::Capabilities caps{true, h_.owner};
        struct RowPlan {
            std::string key;
            std::vector<el::Planned> pieces;
        };
        std::vector<RowPlan> plans;
        std::string key_field = el::prop_string(p.node, "key");
        for (auto& row : rows) {
            RowPlan rp;
            rp.key = el::rows::key_of(row, key_field);
            for (size_t i = 0; i < templ.size(); i++) {
                el::Node filled = el::rows::fill_node(templ[i], row);
                auto card = el::plan_card(filled, filled.instance, caps);
                // path rooted at query so slots stay stable
                std::function<void(el::Planned&, const std::string&)> repath =
                    [&](el::Planned& q, const std::string& prefix) {
                        q.path = prefix + (q.path.empty() ? "" : "/" + q.path);
                        // children already have own paths relative root; only
                        // fix once by recursion with original? simpler: prefix
                        // each
                    };
                (void) repath;
                card.root.path = p.path + "/q" + std::to_string(i);
                rp.pieces.push_back(std::move(card.root));
            }
            plans.push_back(std::move(rp));
        }
        auto draw = [&](Entity* parent) {
            float y = 0;
            bool first = true;
            for (auto& rp : plans) {
                std::string saved_key = row_key_, saved_field = row_field_;
                row_key_ = rp.key;
                row_field_ = key_field;
                for (auto& piece_plan : rp.pieces) {
                    float h =
                        piece(piece_plan, w, {parent, first ? 0.0f : 8.0f, 0},
                              ground, dim);
                    if (h > 0) {
                        y += (first ? 0 : 8) + h;
                        first = false;
                    }
                }
                row_key_ = saved_key;
                row_field_ = saved_field;
            }
            if (!error.empty())
                y += 6 + text_block("Couldn't refresh: " + error, w,
                                    supporting(ground, dim), {parent, 6, 0},
                                    "element_query_note");
            return y;
        };
        float h = draw(nullptr);
        if (!drawing() || !at.parent) return h;
        draw(box(at, w, h, FlexDirection::Column, "element_query"));
        return h;
    }
    // Entity cards: one face, broker answer over agent props
    el::Json fields = p.node.props;
    std::string error;
    bool waiting = false;
    if (auto req = el::broker::meta_request(p.node)) {
        if (h_.client && h_.client->supports_web_routes()) {
            if (auto result = broker_result(p, *req, error, waiting);
                result && result->is_object()) {
                // answer may nest under a named key
                el::Json ans = *result;
                for (const char* k :
                     {"diff", "task", "session", "person", "artifact", "data"})
                    if (ans.contains(k) && ans[k].is_object()) ans = ans[k];
                for (auto& [k, v] : ans.items())
                    if (!v.is_null()) fields[k] = v;
            }
        }
    }
    auto get = [&](std::initializer_list<const char*> keys) -> std::string {
        for (auto k : keys) {
            std::string s = el::field_string(fields, k);
            if (!s.empty()) return s;
            if (el::field(fields, k).is_number())
                return el::string_of(el::field(fields, k));
        }
        return "";
    };
    std::string type = p.node.type.substr(5);
    std::string id = get({"id", "number", "handle"});
    if (type == "Diff" && !id.empty() && id[0] >= '0' && id[0] <= '9')
        id = "D" + id;
    if (type == "Task" && !id.empty() && id[0] >= '0' && id[0] <= '9')
        id = "T" + id;
    std::string title = get({"title", "name", "summary"});
    std::string status = get({"status", "state", "statusLabel"});
    // human status words
    static const std::map<std::string, std::pair<std::string, std::string>>
        kStatus = {{"draft", {"Unpublished", "neutral"}},
                   {"needs_review", {"Needs Review", "warn"}},
                   {"accepted", {"Accepted", "ok"}},
                   {"needs_revision", {"Waiting For Author", "danger"}},
                   {"changes_planned", {"Changes Planned", "neutral"}},
                   {"landed", {"Committed", "ok"}},
                   {"abandoned", {"Abandoned", "neutral"}},
                   {"closed", {"Closed", "neutral"}},
                   {"open", {"Open", "info"}},
                   {"in_progress", {"In Progress", "info"}},
                   {"resolved", {"Resolved", "ok"}},
                   {"running", {"Running", "info"}},
                   {"idle", {"Idle", "neutral"}},
                   {"waiting", {"Waiting", "warn"}},
                   {"blocked", {"Blocked", "danger"}},
                   {"done", {"Done", "ok"}},
                   {"failed", {"Failed", "danger"}}};
    std::string status_label = status, tone = "neutral";
    if (auto it = kStatus.find(status); it != kStatus.end()) {
        status_label = it->second.first;
        tone = it->second.second;
    }
    std::string url = get({"url", "href", "permalink"});
    if (url.empty()) {
        if ((type == "Diff" || type == "Task") && !h_.tracker_base.empty() && !id.empty())
            url = h_.tracker_base + (h_.tracker_base.back() == '/' ? "" : "/") + id;
        else if (type == "Session" && !h_.origin.empty())
            url = h_.origin + "/" + el::field_string(fields, "id");
        else if (type == "Artifact")
            url = get({"artifact_url"});
    }
    std::vector<std::pair<std::string, std::string>> facts;
    {
        const std::pair<const char*, std::vector<const char*>> rows[] = {
            {"Author", {"author", "authorName"}},
            {"Owner", {"owner", "ownerName", "assignee"}},
            {"Priority", {"priority"}},
            {"Team", {"team"}},
            {"Manager", {"manager"}}};
        for (auto& [label, keys] : rows) {
            std::string v;
            for (auto k : keys) {
                v = el::field_string(fields, k);
                if (!v.empty()) break;
            }
            if (!v.empty()) facts.emplace_back(label, v);
        }
    }
    if (type == "Person") {
        std::string job = get({"jobTitle", "role", "title"});
        if (!job.empty() && job != title)
            facts.insert(facts.begin(), {"Role", job});
    }
    std::string summary = get({"summary", "description", "detail"});
    if (summary == title) summary.clear();
    if (type == "Session")
        summary = get({"status"}), status_label = get({"state"});
    if (type == "Session" && kStatus.count(status_label)) {
        auto it = kStatus.find(status_label);
        tone = it->second.second;
        status_label = it->second.first;
    }
    float fill_pad = 12, inner = w - 2 * fill_pad;
    Color fill = tint(theme::text_secondary(), .10f, ground);
    auto draw = [&](Entity* parent) {
        // The id keeps its nominal 11 semibold; the sheets don't name it.
        const float ident_px = theme::type::points(11.0f);
        const float head_h =
            std::max({18.0f, badge_h() + 1.0f, line_h_for(ident_px) + 4.0f});
        float y = head_h;  // id/badge row
        if (parent) {
            Entity* row = box({parent, 0, 0}, inner, head_h, FlexDirection::Row,
                              "element_meta_head");
            std::string ident = type + (id.empty() ? "" : "  " + id);
            float iw =
                std::ceil(theme::text_px(ident, ident_px, Weight::SemiBold)) + 8;
            TextStyle s{ident_px, theme::text_secondary(), Weight::SemiBold,
                        line_h_for(ident_px)};
            if (!url.empty())
                link_text(ident, url, iw, {row, 2, 0}, fill, s);
            else
                text_block(ident, iw, s, {row, 2, 0}, "element_meta_id");
            if (!status_label.empty())
                badge(status_label, tone, {row, 0, 8}, fill);
            if (waiting)
                text_block("Loading\xe2\x80\xa6", 80, supporting(fill),
                           {row, 2, 8}, "element_meta_loading");
        }
        if (!title.empty()) {
            TextStyle s{theme::type::TITLE, theme::text_primary(),
                        Weight::SemiBold, line_h_for(theme::type::TITLE)};
            s.max_lines = 2;
            y += 6 + text_block(title, inner, s, {parent, 6, 0},
                                "element_meta_title");
        }
        if (!summary.empty()) {
            TextStyle s = body(fill, dim);
            s.max_lines = 3;
            y += 4 + text_block(summary, inner, s, {parent, 4, 0},
                                "element_meta_summary");
        }
        for (auto& [label, v] : facts) {
            float rh =
                std::max(16.0f, text_block(v, inner - 90, body(fill), {}, "x"));
            if (parent) {
                Entity* row = box({parent, 3, 0}, inner, rh, FlexDirection::Row,
                                  "element_meta_fact");
                text_block(label, 90, supporting(fill), {row, 0, 0},
                           "element_meta_fact_label");
                text_block(v, inner - 90, body(fill, dim), {row, 0, 0},
                           "element_meta_fact_value");
            }
            y += 3 + rh;
        }
        return y;
    };
    float h = draw(nullptr) + 2 * fill_pad;
    if (!drawing() || !at.parent) return h;
    Entity* root =
        box(at, w, h, FlexDirection::Column, "element_meta_" + sanitized(type),
            fill, 8, hairline(ground));
    draw(box({root, fill_pad, fill_pad}, inner, h - 2 * fill_pad,
             FlexDirection::Column, "element_meta_inside"));
    return h;
}

// ---- dispatch and the card
// ---------------------------------------------------------

inline float Renderer::piece(const el::Planned& p, float w, Place at,
                             Color ground, float dim) {
    if (depth_ > 32) return 0;
    ++depth_;
    struct Guard {
        int& d;
        ~Guard() { --d; }
    } guard{depth_};
    if (p.rung == el::Rung::Layout) {
        auto draw = [&](Entity* parent) {
            float y = 0;
            bool first = true;
            for (auto& c : p.children) {
                float h =
                    piece(c, w, {parent, first ? 0.0f : 8.0f, 0}, ground, dim);
                if (h > 0) {
                    y += (first ? 0 : 8) + h;
                    first = false;
                }
            }
            return y;
        };
        float h = draw(nullptr);
        if (!drawing() || !at.parent) return h;
        draw(box(at, w, h, FlexDirection::Column, "element_layout"));
        return h;
    }
    if (p.rung == el::Rung::Text) {
        std::string own = p.node.own.value_or("");
        if (own.empty() && p.children.empty()) own = el::text_children(p.node);
        auto draw = [&](Entity* parent) {
            float y = 0;
            if (!own.empty())
                y += text_block(own, w, chrome(ground, dim), {parent, 0, 0},
                                "element_own_text");
            return y;
        };
        float own_h =
            own.empty() ? 0 : text_block(own, w, chrome(ground, dim), {}, "x");
        float kids_h = column(p, w, nullptr, ground, 8, dim);
        float h = own_h + (own_h && kids_h ? 8 : 0) + kids_h;
        if (!drawing() || !at.parent || h == 0) return h;
        Entity* root =
            box(at, w, h, FlexDirection::Column, "element_text_rung");
        if (own_h)
            draw(box({root, 0, 0}, w, own_h, FlexDirection::Column,
                     "element_own_box"));
        if (kids_h)
            column(p, w,
                   box({root, own_h ? 8.0f : 0, 0}, w, kids_h,
                       FlexDirection::Column, "element_text_children"),
                   ground, 8, dim);
        return h;
    }
    const std::string& t = p.node.type;
    if (t == "std/Card" || t == "std/ClickableCard" || t == "std/Stack" ||
        t == "std/Section" || t == "std/Ask")
        return container(p, w, at, ground, dim);
    if (t == "std/Heading" || t == "std/Text" || t == "std/Markdown" ||
        t == "std/Callout" || t == "std/KeyValue" || t == "std/List" ||
        t == "std/Badge" || t == "std/Divider" || t == "std/Link")
        return text_kind(p, w, at, ground, dim);
    if (t == "std/Progress" || t == "std/Steps" || t == "std/StatusDot" ||
        t == "std/Timer" || t == "std/Spinner" || t == "std/Skeleton")
        return status_kind(p, w, at, ground, dim);
    if (t == "std/Table") return table(p, w, at, ground, dim);
    if (t == "std/Chart") return chart(p, w, at, ground, dim);
    if (t == "std/Actions" || t == "std/Confirm" || t == "std/Select" ||
        t == "std/Switch")
        return controls(p, w, at, ground, dim);
    if (t == "std/Grid" || t == "std/Collapsible" || t == "std/Tabs" ||
        t == "std/Toggle" || t == "std/Toolbar")
        return layout_kind(p, w, at, ground, dim);
    if (t == "std/ItemList") return list_kind(p, w, at, ground, dim);
    if (t == "std/Query" || t.rfind("app/", 0) == 0)
        return live_kind(p, w, at, ground, dim);
    return small_kind(p, w, at, ground, dim);
}

inline float Renderer::card(const el::CardPlan& plan, float w, Place at,
                            Color ground) {
    if (st_.hidden.count(facts_.instance)) return 0;
    // The caption is content, not a debug annotation: chrome body in the
    // primary ink, qualified where the collection isn't Hanabi's.
    const std::string caption =
        el::caption(plan.root.node.type, facts_.instance);
    const float cap_h = line_h_for(theme::type::CHROME_BODY);
    // Controls that can't act say so once, under the card, rather than
    // leaving a person pressing a button that was never going to answer.
    const auto needs_live = [](const el::Planned& p, auto&& self) -> bool {
        const std::string& t = p.node.type;
        if (t == "std/Actions") {
            for (const auto& b :
                 detail_ui::objects(el::prop(p.node, "buttons"), 20))
                if (el::field_string(b, "href").empty()) return true;
        } else if (t == "std/Confirm" || t == "std/Select" ||
                   t == "std/Switch" || t == "std/Ask") {
            return true;
        }
        for (const auto& c : p.children)
            if (self(c, self)) return true;
        return false;
    };
    const bool not_live =
        !live_controls() && needs_live(plan.root, needs_live);
    const bool root_card = plan.root.node.type == "std/Card" ||
                           plan.root.node.type == "std/ClickableCard";
    not_live_root_ = not_live && root_card;
    const float note_h = not_live && !root_card
                             ? line_h_for(theme::type::CAPTION)
                             : 0.0f;
    float body_h = piece(plan.root, w, {}, ground);
    float door_h = 0;
    std::string url = plan.door
                          ? el::door_url(facts_.placement, facts_.instance,
                                         h_.session_page, facts_.artifact_url)
                          : "";
    if (plan.door && !url.empty()) door_h = 20;
    // The caption's line is the gap: another 4 under it and 6 over the
    // door spread a three-line fallback into three separate messages.
    float h = cap_h + body_h + (note_h ? 4 + note_h : 0) +
              (door_h ? 2 + door_h : 0);
    if (!drawing() || !at.parent) return h;
    Entity* root = box(at, w, h, FlexDirection::Column, "element_card_root");
    TextStyle cs{theme::type::CHROME_BODY, theme::text_primary(),
                 Weight::Regular, cap_h};
    text_block(caption, w, cs, {root, 0, 0}, "element_caption");
    piece(plan.root, w, {root, 0, 0}, ground);
    if (note_h)
        text_block("Not live in this session.", w,
                   {theme::type::CAPTION, theme::text_secondary(),
                    Weight::Regular, note_h},
                   {root, 4, 0}, "element_not_live");
    if (door_h) {
        Entity* row =
            box({root, 2, 0}, w, 20, FlexDirection::Row, "element_door_row");
        std::string label =
            std::string(el::door_label(plan.door_answers)) + " \xe2\x86\x97";
        float bw = std::ceil(theme::text_px(label, theme::type::CAPTION, Weight::Regular)) + 4;
        auto cfg = hanabi::ui::built_config(ComponentConfig{}
                       .with_label(label)
                       .with_size(ComponentSize{pixels(bw), pixels(20.0f)})
                       .with_text_inset(0, 0)
                       .with_transparent_bg()
                       .with_custom_hover_bg(theme::hover_over(ground))
                       .with_corner_radius(6)
                       .with_custom_text_color(ink_on(theme::accent(), ground))
                       .with_font_size(theme::type::CAPTION)
                       .with_alignment(TextAlignment::Left)
                       .with_cursor(afterhours::ui::CursorType::Pointer)
                       .with_debug_name("element_door"));
        if (button(*ctx_, mk(*row, next_id_++), cfg) && h_.open_url)
            h_.open_url(url);
    }
    return h;
}

}  // namespace ecs::element_ui
