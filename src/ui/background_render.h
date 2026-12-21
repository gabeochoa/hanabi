#pragma once

// Rendering a backdrop field, and the workers that keep it off the frame
// thread.
//
// Per-pixel fields run in Hanabi's own shader pass now (lava_gpu.h).
// This CPU renderer remains the first-frame and refused-shader fallback,
// plus the home of primitive scenes, and it evaluates a field
// at the texel size each scene can afford (background.h texel_points) and
// the GPU bilinear-upscales it. What makes that honest at the display's
// cadence is that the frame thread never evaluates it: a small pool of
// persistent workers renders rows in parallel, the newest request wins
// over one that hasn't started, and a frame only ever uploads pixels that
// are already made. If the machine can't keep up, the texture simply
// arrives a frame or two later -- the UI's own frame never waits for a
// backdrop, and stale work is dropped rather than queued behind itself.
//
// Nothing here knows about textures, settings or the window. A job is a
// scene, a size and a clock, which is what lets the budget test render
// every scene at a real window's shape without a window.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include "background.h"
#include "smoke.h"

namespace hanabi::background {

struct FieldJob {
    Preset preset = Preset::Smoke;
    smoke::Palette palette{};
    Scene scene;
    Rgba base{};
    float scrim = 0.0f;
    float win_w = 1.0f, win_h = 1.0f;
    double time = 0.0;
    // Backing pixels per point, for the scenes the reference sizes in
    // backing pixels. The lava lamp works in points and ignores it.
    float scale = 1.0f;
    // Opaque to the renderer; the shell files its identity for the
    // request here so a field that arrives after the preset or theme
    // moved can be recognised and dropped.
    std::uint64_t identity = 0;
};

struct FieldPixels {
    std::uint64_t identity = 0;
    double time = 0.0;
    int w = 0, h = 0;
    std::vector<unsigned char> pixels;
};

// A job with its sampling grid and field inputs prepared, ready for any
// number of threads to take rows from. Rows are independent, so the
// pixels don't depend on how many threads showed up -- a headless capture
// rendered on one thread is the same picture the pool makes.
struct PreparedField {
    FieldJob job;
    FieldSize size;
    std::vector<float> xs;
    fields::Inputs inputs;
};

inline PreparedField prepare_field(FieldJob job) {
    PreparedField out;
    out.size = field_size(job.preset, job.win_w, job.win_h);
    out.xs.resize(static_cast<std::size_t>(out.size.w));
    for (int x = 0; x < out.size.w; ++x)
        out.xs[x] = static_cast<float>((x + 0.5) * job.win_w / out.size.w);
    out.inputs = field_inputs(job.scene, out.xs);
    out.job = std::move(job);
    return out;
}

inline void render_field_rows(const PreparedField& field, unsigned char* pixels,
                              int first, int last) {
    const FieldJob& job = field.job;
    const int w = field.size.w, h = field.size.h;
    const auto byte = [](float v) {
        return static_cast<unsigned char>(
            std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f));
    };
    for (int y = first; y < last; ++y) {
        const double wy = (y + 0.5) * job.win_h / h;
        for (int x = 0; x < w; ++x) {
            unsigned char r, g, b;
            if (job.preset == Preset::Smoke) {
                const auto px = theme::color::to_color(smoke::field(
                    field.xs[x], wy, job.scale, job.palette, job.time));
                r = px.r;
                g = px.g;
                b = px.b;
            } else {
                const Rgba c = sample_scene(job.scene, field.inputs, field.xs[x],
                                            static_cast<float>(wy), x, job.base,
                                            job.scrim);
                r = byte(c.r);
                g = byte(c.g);
                b = byte(c.b);
            }
            unsigned char* at = pixels + (static_cast<std::size_t>(y) * w + x) * 4;
            at[0] = r;
            at[1] = g;
            at[2] = b;
            at[3] = 255;
        }
    }
}

// The whole field on the calling thread: headless captures, the first
// texture a window draws, and the budget test's CPU reading.
inline FieldPixels render_field(FieldJob job) {
    PreparedField field = prepare_field(std::move(job));
    FieldPixels out;
    out.identity = field.job.identity;
    out.time = field.job.time;
    out.w = field.size.w;
    out.h = field.size.h;
    out.pixels.resize(static_cast<std::size_t>(out.w) * out.h * 4);
    render_field_rows(field, out.pixels.data(), 0, out.h);
    return out;
}

class FieldWorker {
  public:
    explicit FieldWorker(int threads = 4) {
        for (int i = 0; i < std::max(1, threads); ++i)
            threads_.emplace_back([this] { run(); });
    }
    ~FieldWorker() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
            pending_.clear();
        }
        wake_.notify_all();
        for (std::thread& t : threads_) t.join();
    }
    FieldWorker(const FieldWorker&) = delete;
    FieldWorker& operator=(const FieldWorker&) = delete;

    // Ask for a field. A themed window holds one field per palette in
    // use, so the waiting slot is per identity: a request replaces the
    // waiting field of its own palette and no palette starves behind
    // another, while the pool stays one field per palette behind the
    // clock however slow the machine gets.
    void request(FieldJob job) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (current_) {
                for (FieldJob& waiting : pending_)
                    if (waiting.identity == job.identity) {
                        waiting = std::move(job);
                        return;
                    }
                pending_.push_back(std::move(job));
                return;
            }
            start_locked(std::move(job));
        }
        wake_.notify_all();
    }

    // The oldest finished field not yet collected, if one has landed.
    // A frame drains this until it's empty, so every palette that
    // finished reaches its texture in the same frame.
    std::optional<FieldPixels> take() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (done_.empty()) return std::nullopt;
        std::optional<FieldPixels> out = std::move(done_.front());
        done_.erase(done_.begin());
        return out;
    }

    // Hand an uploaded buffer back, so a field a frame isn't a fresh
    // allocation a frame.
    void recycle(std::vector<unsigned char> buffer) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (free_.size() < 8) free_.push_back(std::move(buffer));
    }

    bool busy() {
        std::lock_guard<std::mutex> lock(mutex_);
        return current_.has_value() || !pending_.empty();
    }

  private:
    void start_locked(FieldJob job) {
        current_ = prepare_field(std::move(job));
        pixels_ = FieldPixels{current_->job.identity, current_->job.time,
                              current_->size.w, current_->size.h, {}};
        if (!free_.empty()) {
            pixels_.pixels = std::move(free_.back());
            free_.pop_back();
        }
        pixels_.pixels.resize(static_cast<std::size_t>(pixels_.w) * pixels_.h * 4);
        next_row_.store(0);
        finished_ = 0;
        ++generation_;
    }

    void run() {
        std::uint64_t seen = 0;
        while (true) {
            const PreparedField* field = nullptr;
            unsigned char* pixels = nullptr;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wake_.wait(lock, [&] {
                    return stopping_ || (current_ && generation_ != seen);
                });
                if (stopping_ && !current_) return;
                if (!current_) continue;
                seen = generation_;
                field = &*current_;
                pixels = pixels_.pixels.data();
            }
            // Rows in small bands: a sky row and a shoreline row don't
            // cost the same, so a static split would leave one worker
            // holding the frame.
            while (true) {
                const int first = next_row_.fetch_add(4);
                if (first >= field->size.h) break;
                render_field_rows(*field, pixels, first,
                                  std::min(field->size.h, first + 4));
            }
            std::lock_guard<std::mutex> lock(mutex_);
            if (++finished_ < static_cast<int>(threads_.size())) continue;
            done_.push_back(std::move(pixels_));
            pixels_ = FieldPixels{};
            current_.reset();
            if (!pending_.empty() && !stopping_) {
                start_locked(std::move(pending_.front()));
                pending_.erase(pending_.begin());
                wake_.notify_all();
            }
        }
    }

    std::vector<std::thread> threads_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::optional<PreparedField> current_;
    std::vector<FieldJob> pending_;
    std::vector<FieldPixels> done_;
    std::vector<std::vector<unsigned char>> free_;
    FieldPixels pixels_;
    std::atomic<int> next_row_{0};
    std::uint64_t generation_ = 0;
    int finished_ = 0;
    bool stopping_ = false;
};

}  // namespace hanabi::background
