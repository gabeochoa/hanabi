// sokol_impl.mm
// Objective-C++ file that compiles the Sokol implementations for Metal on macOS.
// This must be compiled as a single translation unit with SOKOL_IMPL defined.

#define SOKOL_IMPL
#define SOKOL_METAL
#define SOKOL_NO_ENTRY

// Hanabi sizes its own graphics buffers, because nothing underneath it
// will. The library fixes Sokol's immediate-mode buffers at 262,144
// vertices and 65,536 commands (afterhours_gaps.md #652), Sokol
// defaults its uniform ring to 4 MB a frame in flight, and MTKView
// makes a Depth32Float_Stencil8 texture the size of the drawable and
// keeps three drawables -- none of which a two-dimensional window can
// reach through any run config. This file already compiles Sokol, so
// the three setup calls arrive here first, get Hanabi's numbers, and
// then run Sokol's own implementations under the renamed symbols.
// Nothing in vendor/ changes, and a pin that renames or resizes one of
// these breaks the build here rather than silently restoring the
// defaults. The census below (metal_graphics_census) is how the numbers
// were measured and how anyone checks them again.
#define sg_setup hanabi_sg_setup_impl
#define sgl_setup hanabi_sgl_setup_impl
#define sgl_make_context hanabi_sgl_make_context_impl
#define sglue_swapchain hanabi_sglue_swapchain_impl

#include <sokol/sokol_app.h>
#include <sokol/sokol_gfx.h>
#include <sokol/sokol_glue.h>
#include <sokol/sokol_time.h>
#include <sokol/sokol_log.h>

// 2D drawing and text rendering
#define SOKOL_GL_IMPL
#include <sokol/sokol_gl.h>

#define FONTSTASH_IMPLEMENTATION
#include <fontstash/stb_truetype.h>
#include <fontstash/fontstash.h>

#define SOKOL_FONTSTASH_IMPL
#include <sokol/sokol_fontstash.h>

// Image decoding (stb_image) rides along with this SOKOL_IMPL TU, and this also
// defines the afterhours sokol-impl sentinel that graphics::run() references.
#include <afterhours/src/backends/sokol/image_decode.h>

// Metal device creation + frame capture (extern "C" symbols called from the
// header-only backend). Must be included from the SOKOL_IMPL .mm after the
// sokol headers.
#include <afterhours/src/backends/sokol/capture_impl.h>

#undef sg_setup
#undef sgl_setup
#undef sgl_make_context
#undef sglue_swapchain

#include "util/draw_budget.h"
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <vector>

#import <AppKit/AppKit.h>
#import <MetalKit/MetalKit.h>
#import <QuartzCore/QuartzCore.h>

static std::atomic<bool> g_hanabi_window_resize{true};
static std::atomic<bool> g_hanabi_window_exposure{true};
static id g_hanabi_window_activity_observer = nil;

@interface HanabiWindowActivityObserver : NSObject
@end

static std::atomic<bool> g_hanabi_in_frame{false};
static std::atomic<unsigned> g_hanabi_nested_frames_refused{0};
static std::atomic<unsigned> g_hanabi_sync_draws{0};

// The same-step live-resize draw used to live here. The library installs
// its own now (backends/sokol/window_macos.h, gap #595 closed at cc889090),
// and running both drew every resize step twice, so the observer below only
// records activity and metal_sync_draw_count() reports the library's count.

// Panels in the same transaction as the window (docs/perf/RESIZE.md).
//
// Layout was never stale: a real corner drag measured the viewport, the UI
// resolution, the workspace, the root and the panel cards all exact against
// the window on every live frame. What lagged was the drawable. With
// presentsWithTransaction off, AppKit moves the window frame in its own Core
// Animation transaction while Metal presents asynchronously a refresh or
// two later -- 23 ms p50, a whole 10 pt step behind at 10 pt a step, 55 of
// 56 drawables showing a size the window had already left. The person sees
// the window resize and the panels follow, however fast the frame is.
//
// During a live resize only, the layer presents with the transaction and
// the frame runs Apple's sequence whole: begin the transaction before
// taking a drawable, draw, let sokol present and commit its command buffer,
// wait until that buffer is scheduled, then commit the transaction. Every
// part matters. The flag alone, or the sequence without
// waitUntilScheduled, wedges the drag in one-second stalls on sokol's
// in-flight semaphore, because no command buffer completes until a
// transaction nobody commits does. Outside a live resize nothing changes:
// ordinary frames keep asynchronous presentation and its pipelining.
//
// The command buffer is read from sokol's state in this translation unit
// because neither sokol nor afterhours exposes it (afterhours_gaps.md #635).
// That read is the brittle part, and it fails at compile time if upstream
// moves it, which is the right way for it to break.
static bool g_hanabi_resize_tx = false;
static id<MTLCommandBuffer> g_hanabi_resize_cmd = nil;

static NSWindow* hanabi_metal_window() {
    NSWindow* win = [NSApp mainWindow];
    if (win == nil) win = [NSApp keyWindow];
    if (win == nil)
        for (NSWindow* c in [NSApp windows])
            if ([c isVisible]) { win = c; break; }
    return win;
}

// Every graphics allocation, named, because the totals don't attribute.
//
// The idle diagnostic already prints the device's allocated bytes and the
// system's graphics ledger, and for two rounds of catalog work those two
// numbers were all anyone had: the ledger was most of the footprint and
// nobody could say which part was a drawable, which was a fixed buffer
// and which was the driver charging the process for existing. Sokol has
// no way to list its pools from outside, so this reads them in the one
// translation unit that compiles sokol -- the same bargain the resize
// transaction above makes, and it breaks at compile time if upstream
// moves a field.
//
// `allocated` is Metal's own allocatedSize for the resource, so a texture
// the driver holds as a tile or a buffer it rounded up says what it
// really costs rather than what its dimensions suggest. The window's own
// textures come last: the drawable the last frame presented (the layer
// holds up to maximumDrawableCount of them) and the depth-stencil texture
// MTKView made, which nobody in this app or the library ever asked for by
// name.
extern "C" void metal_graphics_census(void) {
    if (!_sg.valid || !_sg.mtl.valid) return;
    unsigned long long buffers = 0, images = 0, uniforms = 0;
    for (int i = 0; i < _sg.pools.buffer_pool.size; ++i) {
        const _sg_buffer_t& b = _sg.pools.buffers[i];
        if (b.slot.state != SG_RESOURCESTATE_VALID) continue;
        unsigned long long allocated = 0;
        for (int s = 0; s < b.cmn.num_slots; ++s)
            if (id<MTLBuffer> buf = _sg_mtl_id(b.mtl.buf[s]))
                allocated += (unsigned long long)buf.allocatedSize;
        buffers += allocated;
        std::printf("Graphics: buffer slot=%d size=%d slots=%d allocated=%llu "
                    "vertex=%d index=%d stream=%d dynamic=%d\n",
                    i, b.cmn.size, b.cmn.num_slots, allocated,
                    (int)b.cmn.usage.vertex_buffer, (int)b.cmn.usage.index_buffer,
                    (int)b.cmn.usage.stream_update, (int)b.cmn.usage.dynamic_update);
    }
    for (int i = 0; i < _sg.pools.image_pool.size; ++i) {
        const _sg_image_t& im = _sg.pools.images[i];
        if (im.slot.state != SG_RESOURCESTATE_VALID) continue;
        unsigned long long allocated = 0;
        unsigned long long storage = 0;
        for (int s = 0; s < im.cmn.num_slots; ++s)
            if (id<MTLTexture> tex = _sg_mtl_id(im.mtl.tex[s])) {
                allocated += (unsigned long long)tex.allocatedSize;
                storage = (unsigned long long)tex.storageMode;
            }
        images += allocated;
        std::printf("Graphics: image slot=%d %dx%d format=%d mips=%d samples=%d "
                    "slots=%d slices=%d allocated=%llu storage=%llu color=%d "
                    "depth=%d dynamic=%d stream=%d\n",
                    i, im.cmn.width, im.cmn.height, (int)im.cmn.pixel_format,
                    im.cmn.num_mipmaps, im.cmn.sample_count, im.cmn.num_slots,
                    im.cmn.num_slices, allocated, storage,
                    (int)im.cmn.usage.color_attachment,
                    (int)im.cmn.usage.depth_stencil_attachment,
                    (int)im.cmn.usage.dynamic_update, (int)im.cmn.usage.stream_update);
    }
    for (int i = 0; i < SG_NUM_INFLIGHT_FRAMES; ++i)
        if (_sg.mtl.uniform_buffers[i] != nil)
            uniforms += (unsigned long long)_sg.mtl.uniform_buffers[i].allocatedSize;
    std::printf("Graphics: sokol buffers=%llu images=%llu uniforms=%llu "
                "uniform_size=%d device=%llu\n",
                buffers, images, uniforms, _sg.mtl.ub_size,
                (unsigned long long)_sg.mtl.device.currentAllocatedSize);
    if (_sgl.init_cookie == _SGL_INIT_COOKIE) {
        for (int i = 0; i < _sgl.context_pool.pool.size; ++i) {
            const _sgl_context_t& c = _sgl.context_pool.contexts[i];
            if (c.vertices.ptr == nullptr) continue;
            std::printf("Graphics: sgl context=%d vertices_cap=%d commands_cap=%d "
                        "cpu_bytes=%zu color=%d depth=%d samples=%d\n",
                        i, c.vertices.cap, c.commands.cap,
                        (std::size_t)c.vertices.cap * sizeof(_sgl_vertex_t) +
                            (std::size_t)c.uniforms.cap * sizeof(_sgl_uniform_t) +
                            (std::size_t)c.commands.cap * sizeof(_sgl_command_t),
                        (int)c.desc.color_format, (int)c.desc.depth_format,
                        c.desc.sample_count);
        }
    }
    NSWindow* win = hanabi_metal_window();
    if (win == nil) return;
    NSView* view = [win contentView];
    if ([view isKindOfClass:[MTKView class]]) {
        MTKView* mtk = (MTKView*)view;
        id<MTLTexture> depth = mtk.depthStencilTexture;
        id<MTLTexture> msaa = mtk.multisampleColorTexture;
        std::printf("Graphics: window depth_format=%lu depth=%zux%zu "
                    "depth_allocated=%llu depth_storage=%llu msaa_allocated=%llu "
                    "sample_count=%lu\n",
                    (unsigned long)mtk.depthStencilPixelFormat,
                    depth ? (std::size_t)depth.width : 0,
                    depth ? (std::size_t)depth.height : 0,
                    depth ? (unsigned long long)depth.allocatedSize : 0,
                    depth ? (unsigned long long)depth.storageMode : 0,
                    msaa ? (unsigned long long)msaa.allocatedSize : 0,
                    (unsigned long)mtk.sampleCount);
    }
    if (CALayer* layer = [view layer];
        [layer isKindOfClass:[CAMetalLayer class]]) {
        CAMetalLayer* metal = (CAMetalLayer*)layer;
        id<MTLTexture> drawable =
            _sg.mtl.cur_drawable != nil ? _sg.mtl.cur_drawable.texture : nil;
        std::printf("Graphics: layer drawable_size=%.0fx%.0f max_drawables=%lu "
                    "pixel_format=%lu framebuffer_only=%d drawable=%zux%zu "
                    "drawable_allocated=%llu drawable_storage=%llu\n",
                    metal.drawableSize.width, metal.drawableSize.height,
                    (unsigned long)metal.maximumDrawableCount,
                    (unsigned long)metal.pixelFormat, (int)metal.framebufferOnly,
                    drawable ? (std::size_t)drawable.width : 0,
                    drawable ? (std::size_t)drawable.height : 0,
                    drawable ? (unsigned long long)drawable.allocatedSize : 0,
                    drawable ? (unsigned long long)drawable.storageMode : 0);
    }
}

// The planted controls, one a cut, so an A/B runs the same binary the
// way HANABI_RESIZE_NO_TRANSACTION does: HANABI_GFX_BASELINE_BUFFERS=1
// keeps the library's buffer sizes, HANABI_GFX_KEEP_DEPTH=1 keeps the
// window's depth-stencil texture, and HANABI_GFX_DRAWABLES=3 keeps the
// third drawable.
static bool hanabi_gfx_control(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr && *value != '\0' && std::strcmp(value, "0") != 0;
}

// A two-dimensional window needs no depth and two drawables.
//
// MTKView creates a Depth32Float_Stencil8 texture the size of the
// drawable -- 38.6 MB at 3420x2148, measured -- and everything this
// app draws tests depth with ALWAYS and writes none of it that anyone
// reads back: the UI's order is its draw order, and clipping is
// scissors. The render targets a headless run draws into keep their
// own depth, because that context names its format itself; only the
// window's swapchain and the default immediate-mode context lose it,
// together, since a pipeline built for one can't draw into the other.
//
// The third drawable is another 29.4 MB at that size. Sokol already
// bounds frames in flight to two with its own semaphore, and the
// display link paces the callbacks, so the layer was holding one
// drawable on screen, one being drawn and one for a frame Sokol
// wouldn't have admitted. A live resize really does want the third,
// though, and measuring it is what separated the two cases: with two
// drawables throughout, the resize gate painted 182 of 362 applied
// sizes and its drawables lagged the window by 5 points, because the
// synchronous draws outside the display link waited on a drawable the
// compositor still held. So the layer takes the third for the length
// of a live resize and gives it back on the first ordinary frame.
static int hanabi_drawables(bool live_resize) {
    if (const char* value = std::getenv("HANABI_GFX_DRAWABLES"); value && *value) {
        const int asked = std::atoi(value);
        if (asked == 2 || asked == 3) return asked;
    }
    return live_resize ? 3 : 2;
}

static void hanabi_configure_metal_view(void) {
    const int drawables = hanabi_drawables(false);
    for (NSWindow* win in [NSApp windows]) {
        NSView* view = [win contentView];
        if (![view isKindOfClass:[MTKView class]]) continue;
        if (!hanabi_gfx_control("HANABI_GFX_KEEP_DEPTH"))
            ((MTKView*)view).depthStencilPixelFormat = MTLPixelFormatInvalid;
        if (CALayer* layer = [view layer];
            [layer isKindOfClass:[CAMetalLayer class]])
            ((CAMetalLayer*)layer).maximumDrawableCount = (NSUInteger)drawables;
    }
}

// What the buffers hold now, and the uniform rings a resize retired.
// A ring can't go when it's replaced: Sokol's command buffers don't
// retain their references, so a ring a frame in flight still reads has
// to outlive it. Four frame indexes is past the two Sokol admits.
static hanabi::draw_budget::Sizes& hanabi_draw_sizes(void) {
    static hanabi::draw_budget::Sizes sizes;
    return sizes;
}
struct HanabiRetiredRing {
    id<MTLBuffer> buffers[SG_NUM_INFLIGHT_FRAMES];
    std::uint32_t frame;
};
static std::vector<HanabiRetiredRing>& hanabi_retired_rings(void) {
    static std::vector<HanabiRetiredRing> rings;
    return rings;
}

extern "C" void sg_setup(const sg_desc* desc) {
    sg_desc copy = *desc;
    if (!hanabi_gfx_control("HANABI_GFX_BASELINE_BUFFERS"))
        copy.uniform_buffer_size = hanabi_draw_sizes().uniform_bytes();
    // Before the first draw, while the layer has made neither a drawable
    // nor a depth texture. A headless run has no window to configure.
    if (sapp_isvalid()) hanabi_configure_metal_view();
    hanabi_sg_setup_impl(&copy);
}

extern "C" void sgl_setup(const sgl_desc_t* desc) {
    sgl_desc_t copy = *desc;
    if (!hanabi_gfx_control("HANABI_GFX_BASELINE_BUFFERS")) {
        copy.max_vertices = hanabi_draw_sizes().vertices;
        copy.max_commands = hanabi_draw_sizes().commands;
    }
    if (sapp_isvalid() && !hanabi_gfx_control("HANABI_GFX_KEEP_DEPTH"))
        copy.depth_format = SG_PIXELFORMAT_NONE;
    hanabi_sgl_setup_impl(&copy);
}

// The offscreen contexts get the same buffers as the window's. Sokol's
// own default for them was 65,536 vertices, which the measured
// layout already overran, so a capture of a layout the window draws whole could
// lose its tail -- the sizes have to agree whichever way they move.
extern "C" sgl_context sgl_make_context(const sgl_context_desc_t* desc) {
    sgl_context_desc_t copy = *desc;
    if (!hanabi_gfx_control("HANABI_GFX_BASELINE_BUFFERS")) {
        copy.max_vertices = hanabi_draw_sizes().vertices;
        copy.max_commands = hanabi_draw_sizes().commands;
    }
    return hanabi_sgl_make_context_impl(&copy);
}

extern "C" sg_swapchain sglue_swapchain(void) {
    sg_swapchain swapchain = hanabi_sglue_swapchain_impl();
    if (!hanabi_gfx_control("HANABI_GFX_KEEP_DEPTH")) {
        swapchain.depth_format = SG_PIXELFORMAT_NONE;
        swapchain.metal.depth_stencil_texture = nullptr;
    }
    return swapchain;
}

// Size the draw buffers for the window that's about to draw, with no
// pass open. The frame openers call this before the backdrop passes,
// because those spend uniform ring too.
//
// Two things move the sizes. The window's area is the estimate, and it
// can shrink them as well as grow them, so moving back to a laptop
// gives the memory back; a live resize doesn't shrink, since every
// step of a drag would otherwise reallocate the buffers under it. The
// other is a frame that overran anyway. That frame is already gone,
// but the same layout usually draws again a moment later, so the
// buffers take half again and the estimate for that area doesn't get
// to argue them back down.
extern "C" void metal_ensure_draw_buffers(int width, int height, int live_resize) {
    if (!_sg.valid || !_sg.mtl.valid ||
        hanabi_gfx_control("HANABI_GFX_BASELINE_BUFFERS"))
        return;
    auto& rings = hanabi_retired_rings();
    for (std::size_t i = 0; i < rings.size();) {
        if (_sg.frame_index < rings[i].frame + 4) { ++i; continue; }
        for (id<MTLBuffer> buffer : rings[i].buffers) [buffer release];
        rings.erase(rings.begin() + static_cast<long>(i));
    }
    static hanabi::draw_budget::Sizes floor_sizes;
    static std::int64_t seen_overflow = 0;
    const std::int64_t overflow = hanabi::draw_budget::counts().overflow_frames;
    if (overflow < seen_overflow) seen_overflow = overflow;  // a script reset it
    if (overflow > seen_overflow) {
        seen_overflow = overflow;
        floor_sizes = hanabi::draw_budget::grown(hanabi_draw_sizes());
        std::printf("Graphics: a frame overran, growing buffers to %d vertices "
                    "and %d commands\n", floor_sizes.vertices, floor_sizes.commands);
    }
    hanabi::draw_budget::Sizes wanted =
        hanabi::draw_budget::sizes_for_points(width, height);
    if (wanted.vertices < floor_sizes.vertices) wanted = floor_sizes;
    if (live_resize && wanted.vertices < hanabi_draw_sizes().vertices)
        wanted = hanabi_draw_sizes();
    if (wanted == hanabi_draw_sizes() && _sg.mtl.ub_size == wanted.uniform_bytes())
        return;
    // The contexts first. Their CPU buffers hold nothing at a frame
    // boundary -- sgl_draw rewound them -- and Sokol defers a destroyed
    // buffer's release past the frames that read it, so the vertex
    // buffer can simply be replaced. A context that can't get its new
    // buffers keeps the old ones whole.
    if (_sgl.init_cookie == _SGL_INIT_COOKIE) {
        for (int i = 0; i < _sgl.context_pool.pool.size; ++i) {
            _sgl_context_t& c = _sgl.context_pool.contexts[i];
            if (c.vertices.ptr == nullptr ||
                (c.vertices.cap == wanted.vertices &&
                 c.commands.cap == wanted.commands))
                continue;
            auto* vertices = static_cast<_sgl_vertex_t*>(
                std::malloc((std::size_t)wanted.vertices * sizeof(_sgl_vertex_t)));
            auto* uniforms = static_cast<_sgl_uniform_t*>(
                std::malloc((std::size_t)wanted.commands * sizeof(_sgl_uniform_t)));
            auto* commands = static_cast<_sgl_command_t*>(
                std::malloc((std::size_t)wanted.commands * sizeof(_sgl_command_t)));
            sg_buffer_desc vbuf_desc{};
            vbuf_desc.size = (std::size_t)wanted.vertices * sizeof(_sgl_vertex_t);
            vbuf_desc.usage.vertex_buffer = true;
            vbuf_desc.usage.stream_update = true;
            vbuf_desc.label = "sgl-vertex-buffer";
            const sg_buffer vbuf =
                vertices && uniforms && commands ? sg_make_buffer(&vbuf_desc)
                                                 : sg_buffer{};
            if (vbuf.id == SG_INVALID_ID) {
                std::free(vertices); std::free(uniforms); std::free(commands);
                continue;
            }
            sg_destroy_buffer(c.vbuf);
            std::free(c.vertices.ptr);
            std::free(c.uniforms.ptr);
            std::free(c.commands.ptr);
            c.desc.max_vertices = wanted.vertices;
            c.desc.max_commands = wanted.commands;
            c.vertices = {wanted.vertices, 0, vertices};
            c.uniforms = {wanted.commands, 0, uniforms};
            c.commands = {wanted.commands, 0, commands};
            c.vbuf = vbuf;
            c.bind.vertex_buffers[0] = vbuf;
            // The next draw has to upload into the new buffer rather
            // than trust the frame id the old one was updated under.
            c.update_frame_id = 0;
        }
    }
    if (_sg.mtl.ub_size != wanted.uniform_bytes()) {
        HanabiRetiredRing retired{};
        bool made = true;
        id<MTLBuffer> fresh[SG_NUM_INFLIGHT_FRAMES] = {};
        for (int i = 0; i < SG_NUM_INFLIGHT_FRAMES; ++i) {
            fresh[i] = [_sg.mtl.device
                newBufferWithLength:(NSUInteger)wanted.uniform_bytes()
                options:MTLResourceCPUCacheModeWriteCombined |
                        MTLResourceStorageModeShared];
            made = made && fresh[i] != nil;
            retired.buffers[i] = _sg.mtl.uniform_buffers[i];
        }
        if (!made) {
            for (id<MTLBuffer> buffer : fresh) [buffer release];
            return;
        }
        retired.frame = _sg.frame_index;
        rings.push_back(retired);
        for (int i = 0; i < SG_NUM_INFLIGHT_FRAMES; ++i)
            _sg.mtl.uniform_buffers[i] = fresh[i];
        _sg.mtl.ub_size = wanted.uniform_bytes();
        _sg.mtl.cur_ub_offset = 0;
        _sg.mtl.cur_ub_base_ptr = nullptr;
    }
    hanabi_draw_sizes() = wanted;
}

// The first live context's real caps, for a script. The sizes Hanabi
// wanted aren't evidence that a context took them.
extern "C" void metal_draw_buffer_sizes(int* vertices, int* commands) {
    *vertices = *commands = 0;
    if (_sgl.init_cookie != _SGL_INIT_COOKIE) return;
    for (int i = 0; i < _sgl.context_pool.pool.size; ++i) {
        const _sgl_context_t& c = _sgl.context_pool.contexts[i];
        if (c.vertices.ptr == nullptr) continue;
        *vertices = c.vertices.cap;
        *commands = c.commands.cap;
        return;
    }
}

extern "C" void metal_live_resize_frame_begin(void) {
    NSWindow* win = hanabi_metal_window();
    if (win == nil) return;
    CALayer* layer = [[win contentView] layer];
    if (![layer isKindOfClass:[CAMetalLayer class]]) return;
    CAMetalLayer* metal = (CAMetalLayer*)layer;
    // The third drawable, for the resize alone (hanabi_drawables). This
    // runs before the frame takes a drawable either way, so raising it
    // here is in time for the first synchronous draw and lowering it
    // here is what lets the layer release the spare.
    const NSUInteger drawables = (NSUInteger)hanabi_drawables([win inLiveResize]);
    if (metal.maximumDrawableCount != drawables)
        metal.maximumDrawableCount = drawables;
    const NSRect content = [[win contentView] frame];
    metal_ensure_draw_buffers((int)content.size.width, (int)content.size.height,
                              [win inLiveResize] ? 1 : 0);
    // The planted control for the gate and for A/B runs.
    if (const char* e = getenv("HANABI_RESIZE_NO_TRANSACTION"); e && *e && strcmp(e, "0") != 0) return;
    if (![win inLiveResize]) {
        if (metal.presentsWithTransaction) metal.presentsWithTransaction = NO;
        return;
    }
    if (!metal.presentsWithTransaction) metal.presentsWithTransaction = YES;
    [CATransaction begin];
    g_hanabi_resize_tx = true;
    g_hanabi_resize_cmd = nil;
}

// Before end_drawing, while sokol still holds the frame's command buffer.
extern "C" void metal_live_resize_frame_capture(void) {
    if (g_hanabi_resize_tx) g_hanabi_resize_cmd = _sg.mtl.cmd_buffer;
}

// After end_drawing: sokol has presented the drawable and committed.
extern "C" void metal_live_resize_frame_end(void) {
    if (!g_hanabi_resize_tx) return;
    g_hanabi_resize_tx = false;
    if (g_hanabi_resize_cmd != nil) [g_hanabi_resize_cmd waitUntilScheduled];
    g_hanabi_resize_cmd = nil;
    [CATransaction commit];
}

// A frame cannot run inside a frame, whoever asked for the draw.
//
// Only metal_drive_one_frame() below used to read the mark, and it isn't the
// caller that crashed the app. A double-click on the drag band called
// [NSWindow zoom:] from inside the systems, with the swapchain pass open;
// AppKit animates a zoom by pumping a nested run loop, so its display link
// stepped the window, windowDidResize fired, and the library's resize draw
// called [MTKView draw] -- straight back into the frame callback, which
// opened a second pass and tripped Sokol's (!_sg.cur_pass.valid). The
// library's own guard only stops that draw re-entering itself; it doesn't
// know a display-link frame is mid-pass. vendor/afterhours is read-only, so
// the choke point the app owns is the callback: refusing here covers the
// library's draw, an AppKit display, and any later synchronous draw alike.
// Nothing is lost by refusing. The outer frame finishes the pass it opened,
// the resize activity stays recorded for the next callback, and that frame
// draws the size the window actually has.
//
// The count is for the windowed smoke gate and for the next person reading a
// log: a refusal is a real nested draw that would have been a crash, not a
// guess that one might have happened.
extern "C" bool metal_mark_frame_begin(void) {
    if (g_hanabi_in_frame.exchange(true)) {
        g_hanabi_nested_frames_refused.fetch_add(1);
        return false;
    }
    return true;
}
extern "C" void metal_mark_frame_end(void) { g_hanabi_in_frame.store(false); }
extern "C" unsigned metal_nested_frames_refused(void) {
    return g_hanabi_nested_frames_refused.load();
}
extern "C" int metal_live_resize_draw_count(void);
extern "C" unsigned metal_sync_draw_count(void) {
    return g_hanabi_sync_draws.load() +
           static_cast<unsigned>(metal_live_resize_draw_count());
}

// Drive ONE app frame synchronously -- the same `[MTKView draw]` the live
// resize path uses when the display link is starved. Returns 1 when a frame
// ran, 0 when none could (no window / not an MTKView / a frame is already in
// progress). The native context menu's tracking loop (AppKit's
// NSEventTrackingRunLoopMode) does not service the display link, so the
// menu adapter calls this from a run-loop timer in that mode to keep the app
// rendering while a menu is up.
extern "C" int metal_drive_one_frame(void) {
    if (g_hanabi_in_frame.load()) return 0;
    NSWindow* win = [NSApp mainWindow];
    if (win == nil) win = [NSApp keyWindow];
    if (win == nil)
        for (NSWindow* c in [NSApp windows])
            if ([c isVisible]) { win = c; break; }
    if (win == nil) return 0;
    NSView* view = [win contentView];
    if (![view isKindOfClass:[MTKView class]]) return 0;
    g_hanabi_sync_draws.fetch_add(1);
    [(MTKView*)view draw];
    return 1;
}

@implementation HanabiWindowActivityObserver
- (void)resized:(NSNotification*)note {
    (void)note;
    g_hanabi_window_resize.store(true);
}
- (void)exposed:(NSNotification*)note {
    (void)note;
    g_hanabi_window_exposure.store(true);
}
@end

extern "C" void metal_frame_activity_install(void) {
    if (g_hanabi_window_activity_observer != nil) return;
    HanabiWindowActivityObserver* observer =
        [[HanabiWindowActivityObserver alloc] init];
    NSNotificationCenter* center = [NSNotificationCenter defaultCenter];
    [center addObserver:observer selector:@selector(resized:)
                   name:NSWindowDidResizeNotification object:nil];
    for (NSNotificationName name in @[
             NSWindowDidExposeNotification,
             NSWindowDidBecomeKeyNotification,
             NSWindowDidMiniaturizeNotification,
             NSWindowDidDeminiaturizeNotification,
             NSWindowDidChangeBackingPropertiesNotification,
             NSApplicationDidBecomeActiveNotification]) {
        [center addObserver:observer selector:@selector(exposed:)
                       name:name object:nil];
    }
    g_hanabi_window_activity_observer = observer;
}

extern "C" unsigned metal_take_window_activity(void) {
    unsigned activity = 0;
    if (g_hanabi_window_resize.exchange(false)) activity |= 1u;
    if (g_hanabi_window_exposure.exchange(false)) activity |= 2u;
    return activity;
}


// metal_set_window_size is the library's now (window_macos.h, included
// through capture_impl.h above): top-left anchored, layer pinned top-left,
// applied on the main queue. The copy that lived here was the same frame
// maths, applied synchronously.

// Constrain the window to the screen's VISIBLE frame (below the menu bar, above
// the Dock) so its bottom edge — where the composer + status bar live — is
// always on-screen. A user can drag/resize the window taller than the display
// (macOS also restores a too-large frame across launches), which pushes the
// composer BELOW the visible area — it renders, but you can't see or reach it
// ("HOW DO I SEND A MESSAGE" — the input was off the bottom of the screen).
// Idempotent + cheap; safe to call on the first frame and on activate.
extern "C" void metal_constrain_window_to_screen(void) {
    @autoreleasepool {
        NSWindow* window = [NSApp mainWindow];
        if (!window) window = [NSApp keyWindow];
        if (!window) {
            for (NSWindow* w in [NSApp windows]) {
                if ([w isVisible]) { window = w; break; }
            }
        }
        if (!window) return;
        NSScreen* screen = [window screen];
        if (!screen) screen = [NSScreen mainScreen];
        if (!screen) return;
        NSRect vis = [screen visibleFrame];   // excludes menu bar + Dock
        NSRect frame = [window frame];
        NSRect nf = frame;
        // Clamp size to the visible area (leave a small margin so the frame
        // isn't flush to the screen edges).
        CGFloat maxW = vis.size.width;
        CGFloat maxH = vis.size.height;
        if (nf.size.width > maxW) nf.size.width = maxW;
        if (nf.size.height > maxH) nf.size.height = maxH;
        // Reposition so the whole frame is inside vis (fix a bottom/edge that
        // spilled off-screen). macOS origin is bottom-left.
        if (nf.origin.x < vis.origin.x) nf.origin.x = vis.origin.x;
        if (nf.origin.y < vis.origin.y) nf.origin.y = vis.origin.y;
        if (nf.origin.x + nf.size.width > vis.origin.x + vis.size.width)
            nf.origin.x = vis.origin.x + vis.size.width - nf.size.width;
        if (nf.origin.y + nf.size.height > vis.origin.y + vis.size.height)
            nf.origin.y = vis.origin.y + vis.size.height - nf.size.height;
        if (!NSEqualRects(nf, frame))
            [window setFrame:nf display:YES animate:NO];
    }
}

#import <objc/runtime.h>

static id _e2e_activity_token = nil;

extern "C" void metal_activate_app(void) {
    @autoreleasepool {
        [NSApp activateIgnoringOtherApps:YES];
        NSWindow* window = [NSApp mainWindow];
        if (!window) {
            NSArray<NSWindow*>* windows = [NSApp windows];
            for (NSWindow* w in windows) {
                if ([w isVisible]) { window = w; break; }
            }
        }
        if (window) {
            [window makeKeyAndOrderFront:nil];
        }

        if (!_e2e_activity_token) {
            _e2e_activity_token = [[NSProcessInfo processInfo]
                beginActivityWithOptions:(NSActivityUserInitiatedAllowingIdleSystemSleep |
                                         NSActivityLatencyCritical)
                reason:@"E2E Testing"];
        }
    }
}

#include <spawn.h>
#include <sys/wait.h>

extern char **environ;

extern "C" void metal_take_screenshot(const char* filename) {
    @autoreleasepool {
        NSWindow* window = [NSApp mainWindow];
        if (!window) {
            window = [NSApp keyWindow];
        }
        if (!window) {
            NSArray<NSWindow*>* windows = [NSApp windows];
            for (NSWindow* w in windows) {
                if ([w isVisible]) {
                    window = w;
                    break;
                }
            }
        }
        if (!window) {
            NSLog(@"take_screenshot: no window available");
            return;
        }

        CGWindowID windowID = (CGWindowID)[window windowNumber];
        char wid_str[32];
        snprintf(wid_str, sizeof(wid_str), "%u", windowID);

        char* argv[] = {
            (char*)"/usr/sbin/screencapture",
            (char*)"-x", (char*)"-o",
            (char*)"-l", wid_str,
            (char*)filename,
            nullptr
        };

        pid_t pid;
        int ret = posix_spawn(&pid, "/usr/sbin/screencapture",
                              nullptr, nullptr, argv, environ);
        if (ret == 0) {
            int status;
            waitpid(pid, &status, 0);
        } else {
            NSLog(@"take_screenshot: posix_spawn failed with %d", ret);
        }
    }
}

extern "C" void metal_wait_all_screenshots(void) {
    // no-op: screenshots are taken synchronously
}

static bool _headless_mode = false;

extern "C" void metal_hide_window(void) {
    @autoreleasepool {
        _headless_mode = true;

        NSWindow* window = [NSApp mainWindow];
        if (!window) {
            NSArray<NSWindow*>* windows = [NSApp windows];
            for (NSWindow* w in windows) {
                if ([w isVisible]) { window = w; break; }
            }
        }
        if (window) {
            // Move off-screen rather than orderOut: so the Metal display
            // link keeps firing at full speed and screencapture -l still
            // works (captures the window's backing store by window ID).
            NSRect frame = [window frame];
            [window setFrame:NSMakeRect(-20000, -20000, frame.size.width, frame.size.height)
                     display:YES animate:NO];
        }

        // Suppress idle sleep throttling even though the window is off-screen
        if (!_e2e_activity_token) {
            _e2e_activity_token = [[NSProcessInfo processInfo]
                beginActivityWithOptions:(NSActivityUserInitiatedAllowingIdleSystemSleep |
                                         NSActivityLatencyCritical)
                reason:@"E2E Headless Testing"];
        }
    }
}

extern "C" bool metal_is_headless(void) {
    return _headless_mode;
}

// Read the macOS "natural scrolling" system preference. This is the global
// default `com.apple.swipescrolldirection` in NSGlobalDomain: true (1) means
// natural scrolling is ON (content follows the fingers), false/absent means
// it's OFF (classic/inverted). This is the value flipped by
// System Settings -> Trackpad/Mouse -> "Natural scrolling".
//
// We read it at startup to decide whether the UI's scroll wheel handling
// should invert its offset sign so the app tracks the OS setting instead of
// hard-coding one direction. Reading the persisted default (rather than
// NSEvent.isDirectionInvertedFromDevice, which needs a live event) is correct
// at launch and needs no event pump.
extern "C" bool macos_natural_scroll(void) {
    @autoreleasepool {
        return [[NSUserDefaults standardUserDefaults]
                   boolForKey:@"com.apple.swipescrolldirection"];
    }
}

// True when the OS is in Dark appearance. Lets the "System" theme choice track
// the real macOS setting instead of falling back to Dark (was gap #16). Uses
// AppleInterfaceStyle == "Dark" (the standard, dependency-free probe); absent
// key = Light. Read on demand (theme apply), cheap.
extern "C" bool macos_is_dark_mode(void) {
    @autoreleasepool {
        NSString* style = [[NSUserDefaults standardUserDefaults]
                              stringForKey:@"AppleInterfaceStyle"];
        return style != nil &&
               [style caseInsensitiveCompare:@"Dark"] == NSOrderedSame;
    }
}

extern "C" bool macos_app_active(void) {
    if (NSApp == nil) return true;
    return [NSApp isActive];
}

// Whether the reader has touched anything lately, by the HID clock. Every
// input a reader can be doing counts: a pointer dragged with a button held
// posts drag events and no move events, and a click that never moves the
// pointer posts neither, so key + move + scroll alone would read somebody
// selecting text as idle and start speculative reads under their hands.
extern "C" bool macos_reader_idle(double seconds) {
    static const CGEventType types[] = {
        kCGEventKeyDown, kCGEventMouseMoved, kCGEventScrollWheel,
        kCGEventLeftMouseDown, kCGEventRightMouseDown, kCGEventOtherMouseDown,
        kCGEventLeftMouseDragged, kCGEventRightMouseDragged,
        kCGEventOtherMouseDragged};
    for (CGEventType type : types)
        if (CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateHIDSystemState,
                                                   type) < seconds)
            return false;
    return true;
}

extern "C" bool macos_low_power(void) {
    @autoreleasepool {
        return [NSProcessInfo processInfo].isLowPowerModeEnabled;
    }
}

extern "C" bool macos_window_visible(void) {
    if (NSApp == nil) return true;
    if (CGDisplayIsAsleep(CGMainDisplayID())) return false;
    return ([NSApp occlusionState] & NSApplicationOcclusionStateVisible) != 0;
}

extern "C" bool macos_reduce_motion(void) {
    @autoreleasepool {
        return [NSWorkspace sharedWorkspace].accessibilityDisplayShouldReduceMotion;
    }
}

extern "C" void macos_set_app_appearance(bool dark) {
    if (NSApp == nil) return;
    @autoreleasepool {
        NSApp.appearance = [NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
    }
}

// The shell's window: a transparent titlebar, a hidden title, full-size
// content and no native window tabbing, with the traffic lights moved as
// one run to x 14 and their centre 24 from the top. The cards ignore the
// top safe area because there isn't one any more. Re-applied when the size
// changes, since AppKit lays the buttons out again on a resize.
static NSSize g_hanabi_shell_size = {0, 0};
extern "C" void metal_configure_shell_window(void) {
    @autoreleasepool {
        NSWindow* window = [NSApp mainWindow];
        if (!window) window = [NSApp keyWindow];
        if (!window) {
            for (NSWindow* w in [NSApp windows])
                if ([w isVisible]) { window = w; break; }
        }
        if (!window) return;
        if (NSEqualSizes(window.frame.size, g_hanabi_shell_size) &&
            (window.styleMask & NSWindowStyleMaskFullSizeContentView))
            return;
        g_hanabi_shell_size = window.frame.size;
        window.styleMask |= NSWindowStyleMaskFullSizeContentView;
        window.titlebarAppearsTransparent = YES;
        window.titleVisibility = NSWindowTitleHidden;
        window.tabbingMode = NSWindowTabbingModeDisallowed;
        const CGFloat height = window.frame.size.height;
        const NSWindowButton buttons[3] = {NSWindowCloseButton,
                                           NSWindowMiniaturizeButton,
                                           NSWindowZoomButton};
        for (int i = 0; i < 3; ++i) {
            NSButton* button = [window standardWindowButton:buttons[i]];
            if (!button || !button.superview) continue;
            // Where the button is, in window coordinates, against where the
            // run belongs. Moving by the difference keeps this honest
            // whatever AppKit did to the titlebar container.
            const NSRect inWindow =
                [button.superview convertRect:button.frame toView:nil];
            const CGFloat wantX = 14.0 + 23.0 * i;
            const CGFloat wantCenterY = height - 24.0;  // bottom-left origin
            NSRect frame = button.frame;
            frame.origin.x += wantX - inWindow.origin.x;
            const CGFloat dy =
                wantCenterY - (inWindow.origin.y + inWindow.size.height / 2.0);
            frame.origin.y += button.superview.isFlipped ? -dy : dy;
            button.frame = frame;
        }
    }
}

static NSPoint g_hanabi_drag_offset = {0, 0};
static bool g_hanabi_dragging_window = false;
extern "C" void metal_window_drag(int phase) {
    @autoreleasepool {
        NSWindow* window = [NSApp mainWindow];
        if (!window) window = [NSApp keyWindow];
        if (!window) return;
        const NSPoint mouse = [NSEvent mouseLocation];
        if (phase == 0) {
            g_hanabi_drag_offset =
                NSMakePoint(mouse.x - window.frame.origin.x,
                            mouse.y - window.frame.origin.y);
            g_hanabi_dragging_window = true;
        } else if (phase == 1 && g_hanabi_dragging_window) {
            [window setFrameOrigin:NSMakePoint(mouse.x - g_hanabi_drag_offset.x,
                                               mouse.y - g_hanabi_drag_offset.y)];
        } else {
            g_hanabi_dragging_window = false;
        }
    }
}

// Queue a zoom; never run one here.
//
// The only caller is a tab-strip system, which runs inside the systems with
// the swapchain pass open, and [NSWindow zoom:] animates by pumping a nested
// run loop (see metal_mark_frame_begin above for the crash that proved it).
// The frame guard keeps that from aborting, but it would still leave the
// outer frame presenting a drawable and half a layout from before the zoom.
// The main queue runs after the current draw has returned, so the pass is
// closed, the nested animation's resize draws are ordinary top-level frames,
// and each animated size gets painted the way a live drag's sizes do.
extern "C" void metal_window_zoom(void) {
    dispatch_async(dispatch_get_main_queue(), ^{
        @autoreleasepool {
            NSWindow* window = [NSApp mainWindow];
            if (!window) window = [NSApp keyWindow];
            if (window) [window zoom:nil];
        }
    });
}

// Every real button edge, at the point it happened.
//
// Sokol records that a button went down and where the pointer is NOW, and by
// the time a slow frame lets the app read those two facts they no longer
// describe the same moment: a tab drag begun during that frame presented its
// press hundreds of points from the tab, so nothing recorded a candidate and
// the gesture dragged air. The events themselves still carry their own
// locations when AppKit finally dispatches them, in order, so a local monitor
// reads them there. This translation unit is where sokol's own mapping lives,
// which keeps the points in exactly the framebuffer space its mouse_x/mouse_y
// already speak -- no second transform to drift.
//
// Only presses inside the content count, less the resize edges and the
// traffic lights. Those belong to AppKit, and latching their presses would
// hand the UI a click sokol never saw; the drag band over the tabs is
// content even though the titlebar container hit-tests it, which is why this
// reads the frame rather than the hit view. A release follows its
// press wherever it lands, at the press point when it lands in another
// window, because its own coordinates would be that window's.
namespace {
struct PointerEdge { int button; bool down; float x, y; };
std::mutex g_edge_mu;
std::deque<PointerEdge> g_edges;
bool g_edge_held[3] = {};
float g_edge_down_x[3] = {}, g_edge_down_y[3] = {};
id g_edge_monitor = nil;
}
// Defined beside the web-view host (plugins/native_plugins.mm), which owns
// the views. A plugin page had this bug too and nobody noticed, because a
// 320pt card with nothing interactive underneath doesn't show it; a panel
// covering the workspace would hand every click in the page to the
// conversation behind it.
extern "C" int hanabi_web_view_press(long window_number, double x, double y);
extern "C" void metal_pointer_edges_install(void) {
    if (g_edge_monitor != nil) return;
    const NSEventMask mask = NSEventMaskLeftMouseDown | NSEventMaskLeftMouseUp |
                             NSEventMaskRightMouseDown | NSEventMaskRightMouseUp |
                             NSEventMaskOtherMouseDown | NSEventMaskOtherMouseUp;
    g_edge_monitor = [NSEvent addLocalMonitorForEventsMatchingMask:mask
                                                            handler:^NSEvent*(NSEvent* e) {
        NSWindow* win = hanabi_metal_window();
        if (win == nil || ![[win contentView] isKindOfClass:[MTKView class]]) return e;
        int button = -1;
        bool down = false;
        switch (e.type) {
            case NSEventTypeLeftMouseDown: button = 0; down = true; break;
            case NSEventTypeLeftMouseUp: button = 0; break;
            case NSEventTypeRightMouseDown: button = 1; down = true; break;
            case NSEventTypeRightMouseUp: button = 1; break;
            case NSEventTypeOtherMouseDown: button = e.buttonNumber == 2 ? 2 : -1; down = true; break;
            case NSEventTypeOtherMouseUp: button = e.buttonNumber == 2 ? 2 : -1; break;
            default: break;
        }
        if (button < 0) return e;
        std::lock_guard<std::mutex> lk(g_edge_mu);
        float x = 0.0f, y = 0.0f;
        if (e.window == win) {
            // Sokol's mapping, verbatim (_sapp_macos_mouse_update_from_nspoint).
            x = e.locationInWindow.x * _sapp.dpi_scale;
            y = _sapp.framebuffer_height - e.locationInWindow.y * _sapp.dpi_scale - 1;
        }
        if (down) {
            if (e.window != win) return e;
            const NSRect content = [win contentView].frame;
            const NSPoint at = e.locationInWindow;
            constexpr CGFloat kResizeEdge = 4.0;
            if (at.x < NSMinX(content) + kResizeEdge || at.x > NSMaxX(content) - kResizeEdge ||
                at.y < NSMinY(content) + kResizeEdge || at.y > NSMaxY(content) - kResizeEdge)
                return e;
            // The page takes the press. The host notes which mount it was,
            // so pane focus can follow a click the UI never sees.
            if (hanabi_web_view_press(static_cast<long>(win.windowNumber), at.x, at.y))
                return e;
            for (NSWindowButton button : {NSWindowCloseButton, NSWindowMiniaturizeButton,
                                          NSWindowZoomButton}) {
                NSButton* light = [win standardWindowButton:button];
                if (light != nil && light.superview != nil &&
                    NSPointInRect(at, [light.superview convertRect:light.frame toView:nil]))
                    return e;
            }
            g_edge_held[button] = true;
            g_edge_down_x[button] = x;
            g_edge_down_y[button] = y;
        } else {
            if (!g_edge_held[button]) return e;
            g_edge_held[button] = false;
            if (e.window != win) { x = g_edge_down_x[button]; y = g_edge_down_y[button]; }
        }
        if (g_edges.size() < 64) g_edges.push_back({button, down, x, y});
        return e;
    }];
}
extern "C" int metal_pointer_edges_installed(void) { return g_edge_monitor != nil; }
extern "C" int metal_take_pointer_edge(int* button, int* down, float* x, float* y) {
    std::lock_guard<std::mutex> lk(g_edge_mu);
    if (g_edges.empty()) return 0;
    const PointerEdge e = g_edges.front();
    g_edges.pop_front();
    *button = e.button; *down = e.down; *x = e.x; *y = e.y;
    return 1;
}

// The lava lamp's own pass. src/lava_gpu.h carries the reasoning -- why
// this lives in the translation unit Hanabi owns, and why the draw
// callback isn't a place a shader can go. The fragment body below is
// fields::lava (src/ui/background_fields.h) term for term, with the
// blobs prepared on the CPU exactly as they are for the CPU field. That
// last part matters more than it looks: the lamp's hash is a sine of a
// large argument multiplied by 43758, so a GPU that re-derived the
// blobs would land them somewhere else entirely and the screenshot
// baselines would be comparing two lamps.
#include "lava_gpu.h"

namespace hanabi::lava_gpu {
namespace {

struct Pipeline {
    sg_shader shader{};
    sg_pipeline pip{};
    bool ready = false;
    bool failed = false;
    Stats stats;
};
Pipeline& pipeline() {
    static Pipeline p;
    return p;
}

constexpr const char* kVertex = R"MSL(
#include <metal_stdlib>
using namespace metal;
struct VsOut { float4 pos [[position]]; float2 uv; };
vertex VsOut _main(uint vid [[vertex_id]]) {
  float2 q = float2(float((vid << 1) & 2), float(vid & 2)) * 0.5f;
  VsOut o;
  o.uv = q;
  o.pos = float4(q.x * 2.0f - 1.0f, 1.0f - q.y * 2.0f, 0.0f, 1.0f);
  return o;
}
)MSL";
bool build_pipeline_for(Pipeline& p, const char* fragment,
                        std::size_t uniform_size, const char* shader_label,
                        const char* pipeline_label, const char* tag,
                        const char* what) {
    sg_shader_desc sd{};
    sd.vertex_func.source = kVertex;
    sd.fragment_func.source = fragment;
    sd.uniform_blocks[0].stage = SG_SHADERSTAGE_FRAGMENT;
    sd.uniform_blocks[0].size = uniform_size;
    sd.uniform_blocks[0].msl_buffer_n = 0;
    sd.label = shader_label;
    p.shader = sg_make_shader(&sd);
    if (sg_query_shader_state(p.shader) != SG_RESOURCESTATE_VALID) {
        p.failed = true;
        std::fprintf(stderr, "[%s] %s shader wouldn't compile; "
                             "the CPU field keeps the backdrop\n", tag, what);
        return false;
    }
    sg_pipeline_desc pd{};
    pd.shader = p.shader;
    pd.primitive_type = SG_PRIMITIVETYPE_TRIANGLE_STRIP;
    pd.colors[0].pixel_format = SG_PIXELFORMAT_RGBA8;
    pd.depth.pixel_format = SG_PIXELFORMAT_NONE;
    pd.sample_count = 1;
    pd.label = pipeline_label;
    p.pip = sg_make_pipeline(&pd);
    if (sg_query_pipeline_state(p.pip) != SG_RESOURCESTATE_VALID) {
        p.failed = true;
        std::fprintf(stderr, "[%s] %s pipeline wouldn't build; "
                             "the CPU field keeps the backdrop\n", tag, what);
        return false;
    }
    p.ready = true;
    p.stats.compiled = true;
    return true;
}

bool build_pipeline() {
    Pipeline& p = pipeline();
    if (p.ready) return true;
    if (p.failed || !sg_isvalid()) return false;
    // One backing pixel of the lamp. The constants are the reference's
    // own, by way of fields::lava: 420x640 cells, the 0.40 everyday
    // ceiling on the lit colour, and the composited pixel capped so
    // body text keeps 4.6:1 on it. The dither at the end is the one
    // term the CPU field doesn't have. A dark gradient in eight bits
    // bands however finely it's evaluated -- the field went from blocky
    // bands to smooth ones without it -- and half a least-significant
    // bit of interleaved-gradient noise is what breaks a band up
    // without moving the colour anyone measures.
    static constexpr const char* kFragment = R"MSL(
#include <metal_stdlib>
using namespace metal;
struct FsIn { float4 pos [[position]]; float2 uv; };
struct Blob { float4 cell_pos; float4 shape; float4 lamp; };
struct Params {
  float4 window;
  float4 background;
  float4 counts;
  Blob blobs[288];
};
static float clamp01(float v) { return clamp(v, 0.0f, 1.0f); }
static float smooth01(float a, float b, float v) {
  float t = clamp01((v - a) / (b - a));
  return t * t * (3.0f - 2.0f * t);
}
static float linear1(float c) {
  return c <= 0.04045f ? c / 12.92f : pow((c + 0.055f) / 1.055f, 2.4f);
}
static float srgb1(float c) {
  return c <= 0.0031308f ? c * 12.92f
                         : 1.055f * pow(max(c, 0.0f), 1.0f / 2.4f) - 0.055f;
}
static float3 linear3(float3 c) {
  return float3(linear1(c.r), linear1(c.g), linear1(c.b));
}
static float3 srgb3(float3 c) {
  return float3(srgb1(c.r), srgb1(c.g), srgb1(c.b));
}
fragment float4 _main(FsIn in [[stage_in]], constant Params &p [[buffer(0)]]) {
  float x = in.uv.x * p.window.x;
  float y = in.uv.y * p.window.y;
  float homeX = floor(x / 420.0f);
  float homeY = floor(y / 640.0f);
  float bodySum = 0.0f;
  float heatSum = 0.0f;
  float3 tintSum = float3(0.0f);
  int count = int(p.counts.x);
  for (int i = 0; i < count; ++i) {
    Blob blob = p.blobs[i];
    if (abs(blob.cell_pos.x - homeX) > 1.0f ||
        abs(blob.cell_pos.y - homeY) > 1.0f)
      continue;
    float dx = x - blob.cell_pos.z;
    float dy = (y - blob.cell_pos.w) / blob.shape.x;
    float q = dx * dx + dy * dy;
    float kk = max(0.0f, 1.0f - q / (blob.shape.y * blob.shape.y));
    float weight = kk * kk * kk * 2.5f;
    float heatK = max(0.0f, 1.0f - q / (440.0f * 440.0f));
    float heatW = heatK * heatK;
    bodySum += weight;
    heatSum += heatW;
    float w = weight + heatW * 0.05f;
    tintSum += float3(blob.shape.z, blob.shape.w, blob.lamp.x) * w;
  }
  float3 bg = p.background.xyz;
  float denom = max(bodySum + heatSum * 0.05f, 1e-4f);
  float3 tint = tintSum / denom;
  float body = smooth01(1.0f - 0.22f, 1.0f + 0.22f, bodySum);
  float rim = body * exp(-max(bodySum - 1.0f, 0.0f) * 0.6f);
  float halo = 0.55f * (1.0f - exp(-bodySum * 1.2f));
  float heat = 0.16f * (1.0f - exp(-heatSum));
  float glow = 0.25f * halo * (1.0f - body);
  float coverage = clamp01(max(body, halo + heat));
  float intensity = clamp(p.window.z, 0.01f, 1.0f);
  float3 lit = tint * ((0.7f + 0.45f * rim + glow) * intensity);
  lit = max(lit, float3(0.0f));
  float peak = max(lit.r, max(lit.g, lit.b));
  if (peak > 0.4f) lit *= 0.4f / peak;
  lit = lit / intensity;
  float3 col = mix(bg, lit, coverage);
  float3 effective = col * intensity + bg * (1.0f - intensity);
  float fgLum = p.window.w;
  float3 lin = linear3(effective);
  float effLum = 0.2126f * lin.r + 0.7152f * lin.g + 0.0722f * lin.b;
  if (fgLum <= 0.18f) {
    float need = 4.6f * (fgLum + 0.05f) - 0.05f;
    if (effLum < need) {
      float t = clamp01((need - effLum) / max(1.0f - effLum, 1e-4f));
      effective = srgb3(mix(lin, float3(1.0f), t));
    }
  } else {
    float need = (fgLum + 0.05f) / 4.6f - 0.05f;
    if (effLum > need && effLum > 1e-4f)
      effective = srgb3(lin * clamp01(need / effLum));
  }
  effective = clamp(effective, 0.0f, 1.0f);
  float noise = fract(52.9829189f * fract(dot(in.pos.xy,
                                               float2(0.06711056f, 0.00583715f))));
  effective += (noise - 0.5f) / 255.0f;
  return float4(clamp(effective, 0.0f, 1.0f), 1.0f);
}
)MSL";
    return build_pipeline_for(p, kFragment, sizeof(Params),
                              "hanabi-lava-shader", "hanabi-lava-pipeline",
                              "lava-gpu", "the lamp's");
}

// The smoke's pipeline, beside the lamp's. The fragment body is
// smoke::field (src/ui/smoke.h) term for term in floats, where the CPU
// evaluator uses doubles; the lights, cells and bounds are the same
// constants, and the turn arrives in the uniform block because that's
// the one term a float clock would have ruined.
Pipeline& smoke_pipeline() {
    static Pipeline p;
    return p;
}

bool build_smoke_pipeline() {
    Pipeline& p = smoke_pipeline();
    if (p.ready) return true;
    if (p.failed || !sg_isvalid()) return false;
    static constexpr const char* kFragment = R"MSL(
#include <metal_stdlib>
using namespace metal;
struct FsIn { float4 pos [[position]]; float2 uv; };
struct Params {
  float4 window;
  float4 canvas;
  float4 accent;
  float4 foreground;
  float4 muted;
};
static float smooth01(float a, float b, float v) {
  float t = clamp((v - a) / (b - a), 0.0f, 1.0f);
  return t * t * (3.0f - 2.0f * t);
}
static float hash2(float2 p) {
  float qx = fract(p.x * 0.1031f), qy = fract(p.y * 0.1030f);
  float qz = fract(p.x * 0.0973f);
  float d = qx * (qy + 33.33f) + qy * (qz + 33.33f) + qz * (qx + 33.33f);
  qx += d; qy += d; qz += d;
  return fract((qx + qy) * qz);
}
static float noise2(float2 p) {
  float2 i = floor(p);
  float2 f = fract(p);
  float2 w = f * f * (3.0f - 2.0f * f);
  float a = hash2(i), b = hash2(i + float2(1.0f, 0.0f));
  float c = hash2(i + float2(0.0f, 1.0f)), d = hash2(i + float2(1.0f, 1.0f));
  return mix(mix(a, b, w.x), mix(c, d, w.x), w.y);
}
static float fbm(float2 p, int octaves) {
  float sum = 0.0f, amplitude = 0.5f;
  for (int o = 0; o < octaves; ++o) {
    sum += amplitude * noise2(p);
    p = float2(p.x * 2.07f + 13.0f, p.y * 2.07f + 7.0f);
    amplitude *= 0.5f;
  }
  return sum;
}
static float2 warp2(float2 p) {
  return float2(fbm(p, 4) - 0.5f, fbm(p + float2(5.2f, 1.3f), 4) - 0.5f);
}
static float density(float2 g, float turn) {
  float2 drift = float2(1700.0f * sin(turn), -660.0f * cos(turn));
  float2 moved = g + drift;
  float2 p = float2(moved.x / 340.0f / 1.4f, moved.y / 340.0f);
  float2 breath = float2(sin(turn * 2.0f + 1.0f), cos(turn * 2.0f));
  float2 q = warp2(p + breath * 0.7f);
  float2 r = warp2(p + q * 2.4f + float2(1.7f, 9.2f) +
                   float2(breath.y, breath.x) * 0.4f);
  return smooth01(0.30f, 0.80f, fbm(p + r * 2.4f, 5));
}
constant float2 kCell[3] = {float2(760.0f, 520.0f), float2(640.0f, 700.0f),
                            float2(900.0f, 600.0f)};
constant float2 kRoam[3] = {float2(220.0f, 140.0f), float2(180.0f, 220.0f),
                            float2(260.0f, 160.0f)};
constant float2 kCycles[3] = {float2(25.0f, 19.0f), float2(20.0f, 29.0f),
                              float2(16.0f, 23.0f)};
struct Light { float2 wander; float2 velocity; };
static Light lightAt(int l, float turn) {
  float seed = float(l) * 2.1f;
  float2 cycles = kCycles[l];
  float2 phase = float2(turn * cycles.x + seed, turn * cycles.y + seed * 1.7f);
  float2 roam = kRoam[l];
  float kTurnPerS = 2.0f * 6.2832f / 1200.0f;
  Light out;
  out.wander = float2(roam.x * sin(phase.x), roam.y * cos(phase.y));
  out.velocity = float2(roam.x * cycles.x * cos(phase.x) * kTurnPerS,
                        roam.y * cycles.y * -sin(phase.y) * kTurnPerS);
  return out;
}
static float2 nearestCell(float2 g, int l, Light s) {
  float2 cell = kCell[l];
  return float2(floor((g.x - s.wander.x) / cell.x - 0.5f) + 0.5f,
                floor((g.y - s.wander.y) / cell.y - 0.5f) + 0.5f);
}
static float glow(float2 g, int l, Light s) {
  float2 cell = kCell[l];
  float2 near = nearestCell(g, l, s);
  float out = 0.0f;
  for (int j = 0; j < 2; ++j)
    for (int i = 0; i < 2; ++i) {
      float2 local = g - (float2(near.x + float(i), near.y + float(j)) * cell +
                          s.wander);
      out += exp(-(local.x * local.x + local.y * local.y) /
                 (360.0f * 360.0f) * 1.65f);
    }
  return out;
}
static float2 flow(float2 g, int l, float turn) {
  Light s = lightAt(l, turn);
  float2 cell = kCell[l];
  float2 near = nearestCell(g, l, s);
  float2 out = float2(0.0f);
  float speed = length(s.velocity);
  for (int j = 0; j < 2; ++j)
    for (int i = 0; i < 2; ++i) {
      float2 r = g - (float2(near.x + float(i), near.y + float(j)) * cell +
                      s.wander);
      float w = exp(-(r.x * r.x + r.y * r.y) / (240.0f * 240.0f));
      float2 spin = float2(-r.y / 240.0f * speed * 1.4f,
                           r.x / 240.0f * speed * 1.4f);
      out += (s.velocity * 2.0f + spin) * w;
    }
  return out;
}
static float3 bounded(float3 ground, float3 inkIn) {
  float kCeiling = 0.40f, kTint = 0.75f;
  float3 g = clamp(ground, 0.0f, 1.0f);
  float3 i = max(inkIn, float3(0.0f));
  float peak = max(i.r, max(i.g, i.b));
  if (peak > kCeiling) { i *= kCeiling / peak; peak = kCeiling; }
  float3 hue = peak > 1e-5f ? i / peak : g;
  float luma = 0.2126f * g.r + 0.7152f * g.g + 0.0722f * g.b;
  float light = smooth01(0.35f, 0.65f, luma);
  float k = peak * (1.0f + (kTint - 1.0f) * light);
  float3 away = (hue - g) * k;
  float top = max(g.r, max(g.g, g.b));
  float cap = max(kCeiling, top * (1.0f + kCeiling));
  float fit = min(1.0f, min((cap - g.r) / max(away.r, 1e-5f),
                        min((cap - g.g) / max(away.g, 1e-5f),
                            (cap - g.b) / max(away.b, 1e-5f))));
  return g + away * fit;
}
fragment float4 _main(FsIn in [[stage_in]], constant Params &p [[buffer(0)]]) {
  // The target is the CPU field's own grid, so a texel centre here is
  // the point the worker evaluated: uv * window, then backing pixels.
  float2 g = float2(in.uv.x * p.window.x, in.uv.y * p.window.y) * p.window.z;
  float turn = p.window.w;
  float2 carried = float2(0.0f);
  for (int l = 0; l < 3; ++l) carried += flow(g, l, turn * 2.0f);
  float2 boundedFlow = carried / (1.0f + length(carried) / 140.0f);
  float smoke = density(g - boundedFlow, turn);
  float3 inks[3] = {p.accent.xyz, mix(p.accent.xyz, p.foreground.xyz, 0.35f),
                    mix(p.accent.xyz, p.muted.xyz, 0.5f)};
  float3 ink = mix(p.foreground.xyz, p.accent.xyz, 0.4f) * (smoke * 0.12f);
  for (int l = 0; l < 3; ++l) {
    float k = glow(g, l, lightAt(l, turn * 2.0f)) * 0.85f *
              (0.22f + 0.78f * smoke);
    ink += inks[l] * k;
  }
  return float4(clamp(bounded(p.canvas.xyz, ink), 0.0f, 1.0f), 1.0f);
}
)MSL";
    return build_pipeline_for(p, kFragment, sizeof(SmokeParams),
                              "hanabi-smoke-shader", "hanabi-smoke-pipeline",
                              "smoke-gpu", "the smoke's");
}

// The remaining fields, beside the smoke. One switched fragment body is
// background_fields.h scene for scene, including sample_scene's ink,
// picture and scrim composition. Column terms are cheap enough to redo
// per texel here; figures the CPU prepared arrive in the uniform block.
Pipeline& field_pipeline() {
    static Pipeline p;
    return p;
}

bool build_field_pipeline() {
    Pipeline& p = field_pipeline();
    if (p.ready) return true;
    if (p.failed || !sg_isvalid()) return false;
    static constexpr const char* kFragment = R"MSL(
#include <metal_stdlib>
using namespace metal;
struct FsIn { float4 pos [[position]]; float2 uv; };
struct Params {
  float4 window; float4 clock; float4 input; float4 activity;
  float4 base; float4 foreground; float4 accent; float4 highlight;
  float4 success; float4 bubble;
  float4 beach; float4 beach_sun; float4 beach_zenith; float4 beach_horizon;
  float4 birds[18]; float4 deep_offsets[128];
  float4 walkers[3]; float4 satellites[5];
};
constant float kTau = 6.2831853f;
static float clamp01(float v) { return clamp(v, 0.0f, 1.0f); }
static float smooth01(float a, float b, float v) {
  float t = clamp01((v - a) / (b - a)); return t * t * (3.0f - 2.0f * t);
}
static float3 mixc(float3 a, float3 b, float t) { return mix(a, b, clamp01(t)); }
static float hashf(float x, float y) {
  uint n = uint(int(x)) * 374761393u + uint(int(y)) * 668265263u + 2246822519u;
  n = (n ^ (n >> 13)) * 1274126177u;
  return float((n ^ (n >> 16)) & 0xffffu) / 65535.0f;
}
static float exp_neg(float v) { return v < -12.0f ? 0.0f : exp(v); }
static float wrapf(float v, float period) { return v - period * floor(v / period); }
static float noisef(float x, float y) {
  float ix = floor(x), iy = floor(y);
  float fx = x - ix, fy = y - iy;
  float ux = fx * fx * (3.0f - 2.0f * fx), uy = fy * fy * (3.0f - 2.0f * fy);
  return mix(mix(hashf(ix, iy), hashf(ix + 1.0f, iy), ux),
             mix(hashf(ix, iy + 1.0f), hashf(ix + 1.0f, iy + 1.0f), ux), uy);
}
static float fbmf(float x, float y) {
  float sum = 0.0f, amp = 0.5f;
  for (int i = 0; i < 3; ++i) {
    sum += amp * noisef(x, y); x = x * 2.03f + 17.0f; y = y * 2.03f + 9.0f; amp *= 0.5f;
  }
  return sum;
}
static float bandf(float d, float w) { float q = d / w; return exp_neg(-q * q); }
static float pointerf(constant Params &p, float x, float y, float reach) {
  if (p.input.z == 0.0f) return 0.0f;
  float dx = x - p.input.x, dy = y - p.input.y;
  return exp_neg(-(dx * dx + dy * dy) / (reach * reach));
}
static float segmentf(float x, float y, float ax, float ay, float bx, float by) {
  float dx = bx - ax, dy = by - ay;
  float t = clamp01(((x - ax) * dx + (y - ay) * dy) / max(dx * dx + dy * dy, 0.001f));
  float px = x - ax - dx * t, py = y - ay - dy * t;
  return sqrt(px * px + py * py);
}

static float3 northlight(constant Params &p, float x, float y) {
  float ph = p.clock.x;
  float bend = pointerf(p, x, y, 160.0f) * 18.0f;
  float3 col = p.accent.xyz * 0.012f;
  for (int i = 0; i < 4; ++i) {
    float lane = float(i);
    float centre = 55.0f + lane * 115.0f +
      62.0f * sin(x * 0.005f + ph + lane * 1.7f) +
      23.0f * sin(x * 0.014f - ph * 2.0f + lane * 0.9f);
    float w = 17.0f + 9.0f * (0.5f + 0.5f * sin(x * 0.009f + ph * 3.0f + lane));
    float d = abs(wrapf(y - centre - bend + 280.0f, 560.0f) - 280.0f);
    if (d > w * 10.0f) continue;
    float3 ink = mixc(mixc(p.accent.xyz, p.highlight.xyz,
        0.5f + 0.5f * sin(x * 0.003f - ph + lane * 1.3f)), p.bubble.xyz, lane * 0.16f);
    float pleat = 0.65f + 0.35f * sin(x * 0.025f - ph * 3.0f + lane * 2.0f + y * 0.008f);
    col += ink * (bandf(d, w) * (0.10f + 0.08f * pleat) + bandf(d, w * 2.8f) * 0.035f);
  }
  return col;
}

static float3 deep_current(constant Params &p, float x, float y) {
  float ph = p.clock.x;
  float surge = p.input.w != 0.0f ? 0.0f : clamp01(abs(p.activity.x) / 900.0f);
  float near = pointerf(p, x, y, 120.0f);
  float3 col = float3(0.0f);
  for (int layer = 0; layer < 2; ++layer) {
    float spacing = 132.0f - float(layer) * 28.0f;
    float px = x / spacing + ph * 1.27f * (1.0f + float(layer));
    float py = y / spacing + (layer == 0 ? p.activity.z : p.activity.w);
    float3 ink = mixc(p.accent.xyz, p.highlight.xyz, 0.25f + float(layer) * 0.5f);
    float3 dot = mixc(ink, p.foreground.xyz, 0.16f);
    float weight = layer == 0 ? 0.85f - surge * 0.35f : 0.45f + surge * 0.35f;
    float floor_x = floor(px), floor_y = floor(py);
    col += ink * (0.02f + 0.025f * noisef(x / 300.0f + float(layer), y / 300.0f));
    for (int j = -1; j <= 1; ++j)
      for (int i = -1; i <= 1; ++i) {
        float cx = floor_x + float(i), cy = floor_y + float(j);
        int at = layer * 64 + ((int(cx) + 64) & 7) * 8 + ((int(cy) + 64) & 7);
        float4 off = p.deep_offsets[at];
        float dx = (px - cx - off.x) * spacing;
        float dy = (py - cy - off.y) * spacing;
        float d2 = dx * dx + dy * dy;
        if (d2 > 2640.0f) continue;
        col += dot * (weight * (exp_neg(-d2 / (18.0f + float(layer) * 10.0f)) *
                      (0.35f + near * 0.15f) + exp_neg(-d2 / 220.0f) * 0.05f));
      }
  }
  return col;
}

static float3 fogline(constant Params &p, float x, float y) {
  float ph = p.clock.x;
  float scroll = p.input.w != 0.0f ? 0.0f : clamp(p.activity.x, -2000.0f, 2000.0f);
  float3 col = p.accent.xyz * 0.03f;
  for (int i = 0; i < 5; ++i) {
    float lane = float(i);
    float ridge = 195.0f + lane * 110.0f +
      38.0f * sin(x * 0.004f + lane * 1.7f + ph) +
      16.0f * sin(x * 0.011f - lane + ph * 2.0f);
    float ry = wrapf(y + scroll * (0.006f + lane * 0.006f) + 160.0f, 840.0f);
    float margin = smooth01(24.0f, 96.0f, ry) * (1.0f - smooth01(744.0f, 816.0f, ry));
    float d = ry - ridge;
    float3 ink = mixc(p.accent.xyz, p.bubble.xyz, lane * 0.2f);
    col += ink * (smooth01(-3.0f, 5.0f, d) * margin * (0.06f + lane * 0.015f));
    col += mixc(ink, p.highlight.xyz, 0.35f) * (exp_neg(-d * d / 180.0f) * margin * 0.07f);
  }
  float cleared = 1.0f - pointerf(p, x, y, 140.0f) * 0.65f;
  for (int i = 0; i < 2; ++i) {
    float centre = 255.0f + float(i) * 265.0f +
      65.0f * sin(x * 0.003f + ph + float(i) * 2.0f) +
      24.0f * sin(x * 0.008f - ph * 2.0f + float(i));
    float ry = wrapf(y + scroll * (0.012f + float(i) * 0.010f) + 160.0f, 840.0f);
    float d = ry - centre;
    col += mixc(p.highlight.xyz, p.accent.xyz, 0.35f) *
           (exp_neg(-d * d / 3600.0f) * cleared * 0.09f);
  }
  return col;
}

static float3 tidal(constant Params &p, float x, float y) {
  float ph = p.clock.x, px = x, py = y;
  if (p.input.z != 0.0f) {
    float dx = x - p.input.x, dy = y - p.input.y;
    float d = sqrt(dx * dx + dy * dy) + 0.001f;
    float pull = exp_neg(-d / 300.0f) * 18.0f;
    px += dx / d * pull; py += dy / d * pull;
  }
  float warp = noisef(px / 260.0f + ph * 2.0f, py / 260.0f - ph) * 0.65f +
               noisef(px / 97.0f - ph, py / 97.0f - ph * 3.0f) * 0.35f;
  float qx = px + (warp - 0.5f) * 46.0f, qy = py + (warp - 0.5f) * 46.0f;
  float wave = sin(qx * 0.021f + ph * 6.0f + warp * 4.0f) * 0.34f +
               sin((qx * 0.6f + qy) * 0.017f - ph * 4.0f) * 0.33f +
               sin((qy - qx * 0.4f) * 0.013f + ph * 2.0f) * 0.33f;
  float crest = 0.5f + 0.5f * wave;
  float caustic = crest * crest * crest;
  float deep = noisef(qx / 520.0f + 7.0f, qy / 520.0f + 7.0f);
  return mixc(p.accent.xyz, p.highlight.xyz, deep) * (0.16f + 0.14f * deep) +
         mixc(p.success.xyz, p.foreground.xyz, 0.25f) * (caustic * 0.30f);
}

static float3 silk(constant Params &p, float x, float y) {
  float ph = p.clock.x;
  float stream = clamp01(p.activity.y / 40.0f);
  float bend = noisef(x / 360.0f + ph, y / 360.0f - ph * 2.0f) - 0.5f;
  float weave = 0.0f, tone = 0.0f;
  for (int i = 0; i < 4; ++i) {
    float centre0 = (float(i) + 0.5f) * 150.0f +
      sin(x * 0.004f + ph * (3.0f + float(i)) + float(i) * 1.7f) * 34.0f;
    float strand0 = 0.72f + 0.28f * sin(x * 0.018f - ph * (5.0f + float(i) * 2.0f) + stream * 0.35f);
    float centre = centre0 + bend * 90.0f;
    float lane = wrapf(y + centre, 600.0f);
    float d = abs(lane - 300.0f) / 52.0f;
    float strand = exp_neg(-d * d) * strand0;
    weave += strand; tone += strand * (float(i) / 3.0f);
  }
  float cross = 0.5f + 0.5f * sin((x + y) * 0.011f + ph * 4.0f + bend * 5.0f);
  float3 low = mixc(p.accent.xyz, p.bubble.xyz, cross);
  float3 high = mixc(p.highlight.xyz, p.success.xyz, tone / max(weave, 0.0001f));
  return mixc(low, high, clamp01(weave)) * (weave * 0.27f * (1.0f + stream * 0.15f));
}

constant float kFlockScales[3] = {420.0f, 260.0f, 150.0f};
constant float2 kFlockDrift[3] = {float2(3.0f, 0.4f), float2(5.5f, -0.6f), float2(8.0f, 0.9f)};
constant float kFlockFloors[3] = {0.46f, 0.52f, 0.58f};
constant float kFlockWeights[3] = {0.30f, 0.19f, 0.12f};
static float3 flock(constant Params &p, float x, float y) {
  float t = p.clock.x;
  float down = clamp01(y / 900.0f);
  float3 base = p.base.xyz;
  float3 col = base + mixc(p.foreground.xyz, p.accent.xyz, 0.5f) *
                      (0.18f * (1.0f - down) * (1.0f - down));
  float3 cloud = mixc(base, mixc(p.foreground.xyz, p.highlight.xyz, 0.4f), 0.55f);
  for (int i = 0; i < 3; ++i) {
    float d = fbmf((x + kFlockDrift[i].x * t) / kFlockScales[i] + float(i) * 31.0f,
                   (y + kFlockDrift[i].y * t) / kFlockScales[i] + float(i) * 17.0f);
    col = mixc(col, cloud, smooth01(kFlockFloors[i], kFlockFloors[i] + 0.28f, d) *
                           kFlockWeights[i] * 1.6f);
  }
  for (int i = 0; i < 18; ++i) {
    float bx = p.birds[i].x, by = p.birds[i].y;
    if (abs(x - bx) > 24.0f || abs(y - by) > 24.0f) continue;
    float lift = p.birds[i].z;
    float body = segmentf(x, y, bx - 8.0f, by, bx + 8.0f, by - 1.0f);
    float wing = min(segmentf(x, y, bx, by, bx - 7.0f, by - 4.0f - lift),
                     segmentf(x, y, bx + 1.0f, by, bx - 4.0f, by + 5.0f + lift * 0.6f));
    float a = (1.0f - smooth01(1.2f, 2.8f, min(body, wing))) * 0.72f;
    col = mixc(col, float3(0.04f, 0.04f, 0.06f), a);
    float beak = segmentf(x, y, bx + 7.0f, by - 1.0f, bx + 11.0f, by);
    col = mixc(col, float3(0.65f, 0.36f, 0.10f), (1.0f - smooth01(0.8f, 2.0f, beak)) * 0.8f);
  }
  return col;
}

static float3 beach(constant Params &p, float x, float y) {
  float t = p.clock.z;
  float horizon = p.beach.x, day = p.beach.y, dusk = p.beach.z, sun_h = p.beach.w;
  float3 zenith = p.beach_zenith.xyz, horizon_c = p.beach_horizon.xyz;
  float sun_x = p.beach_sun.x, sun_py = p.beach_sun.y;
  float height = p.window.y, width = p.window.x;
  float3 col;
  if (y < horizon) {
    col = mixc(horizon_c, zenith, clamp01((horizon - y) / max(horizon, 1.0f) * 1.4f));
    float cloud = fbmf((x + t * 4.0f) / 260.0f, y / 180.0f);
    col = mixc(col, mixc(horizon_c, float3(1.0f), 0.35f),
               smooth01(0.52f, 0.78f, cloud) * (0.15f + day * 0.35f));
    float d = sqrt((x - sun_x) * (x - sun_x) + (y - sun_py) * (y - sun_py));
    col += mixc(float3(1.0f, 0.97f, 0.90f), float3(1.0f, 0.55f, 0.22f), dusk) *
           (exp_neg(-d / 130.0f) * 0.35f * smooth01(-0.25f, 0.15f, sun_h));
    col = mixc(col, float3(1.0f, 0.85f, 0.55f),
               (1.0f - smooth01(24.0f, 30.0f, d)) * smooth01(-0.1f, 0.1f, sun_h));
    float star = hashf(floor(x / 18.0f), floor(y / 18.0f));
    if (star > 0.982f) col += float3(1.0f) * ((1.0f - day) * 0.5f);
  } else if (y < height * 0.82f) {
    float depth = (y - horizon) / (height * 0.48f);
    col = mixc(mixc(float3(0.02f, 0.08f, 0.14f), float3(0.05f, 0.30f, 0.42f), day),
               float3(0.02f, 0.18f, 0.24f), depth * 0.5f);
    col = mixc(col, horizon_c, dusk * 0.25f);
    float foam = 0.0f;
    for (int i = 0; i < 4; ++i) {
      float line = horizon + 24.0f + float(i) * height * 0.10f +
        10.0f * sin(t * 0.35f + float(i) * 1.8f + x * 0.004f) +
        18.0f * (noisef(x / 140.0f + float(i), t * 0.02f) - 0.5f);
      foam += exp_neg(-abs(y - line) / 4.0f) * (0.35f + float(i) * 0.15f);
    }
    float glint = exp_neg(-abs(x - sun_x) / 90.0f) *
                  (0.4f + noisef(x / 22.0f, y / 8.0f - t * 0.2f));
    col += mixc(float3(1.0f, 0.97f, 0.90f), float3(1.0f, 0.55f, 0.22f), dusk) *
           (glint * 0.18f * (0.2f + day));
    col = mixc(col, float3(0.85f, 0.88f, 0.88f), clamp01(foam) * (0.25f + day * 0.45f));
  } else {
    float wet = smooth01(height * 0.82f, height * 0.90f, y);
    col = mixc(mixc(float3(0.10f, 0.09f, 0.07f), float3(0.55f, 0.48f, 0.36f), day),
               mixc(float3(0.16f, 0.13f, 0.09f), float3(0.82f, 0.72f, 0.52f), day), wet);
    col = mixc(col, horizon_c, dusk * 0.18f);
    float swash = height * 0.82f + 12.0f * sin(t * 0.35f + x * 0.003f);
    col = mixc(col, float3(0.9f, 0.9f, 0.88f),
               exp_neg(-abs(y - swash) / 5.0f) * 0.45f * (0.3f + day * 0.7f));
  }
  if (x < width * 0.16f + height * 0.20f && y > height * 0.25f) {
    float trunk = segmentf(x, y, width * 0.10f, height * 0.98f, width * 0.16f, height * 0.42f);
    float palm = 1.0f - smooth01(3.0f, 7.0f, trunk);
    for (int i = 0; i < 6; ++i) {
      float a = -0.4f + float(i) * 0.55f;
      float ex = width * 0.16f + cos(a) * height * 0.18f;
      float ey = height * 0.42f - sin(a) * height * 0.10f + height * 0.05f;
      palm = max(palm, 1.0f - smooth01(1.5f, 4.0f,
          segmentf(x, y, width * 0.16f, height * 0.42f, ex, ey)));
    }
    col = mixc(col, float3(0.03f, 0.05f, 0.03f), palm * 0.9f);
  }
  if (y > height * 0.80f) for (int i = 0; i < 3; ++i) {
    float wx = p.walkers[i].x, wy = p.walkers[i].y;
    if (abs(x - wx) > 12.0f) continue;
    float body = segmentf(x, y, wx, wy - 18.0f, wx, wy);
    float head = sqrt((x - wx) * (x - wx) + (y - wy + 22.0f) * (y - wy + 22.0f));
    float a = max(1.0f - smooth01(1.5f, 3.5f, body), 1.0f - smooth01(3.0f, 5.0f, head));
    col = mixc(col, float3(0.05f, 0.04f, 0.04f), a * 0.85f);
  }
  return col;
}

static float3 orbit(constant Params &p, float x, float y) {
  float t = p.clock.w;
  float cx = p.window.x * 0.5f, cy = p.window.y + 1500.0f, radius = 1700.0f;
  float d = sqrt((x - cx) * (x - cx) + (y - cy) * (y - cy));
  float sun = sin((p.clock.x * 2.0f - 0.25f) * kTau / 2.0f + 1.5708f);
  float daylight = clamp01(0.5f + sun * 0.8f - x / max(p.window.x, 1.0f) * 0.25f);
  float3 col = mixc(p.base.xyz, float3(0.008f, 0.012f, 0.030f), 0.85f);
  float cell = hashf(floor(x / 64.0f), floor(y / 64.0f));
  float sx = (floor(x / 64.0f) + 0.2f + 0.6f * hashf(floor(x / 64.0f) + 7.0f, floor(y / 64.0f))) * 64.0f;
  float sy = (floor(y / 64.0f) + 0.2f + 0.6f * hashf(floor(x / 64.0f), floor(y / 64.0f) + 13.0f)) * 64.0f;
  if (cell > 0.58f)
    col += float3(1.0f) * (exp_neg(-((x - sx) * (x - sx) + (y - sy) * (y - sy)) / 4.0f) * 0.7f);
  if (d < radius) {
    float sx2 = x + t * 3.0f, sy2 = y * 2.2f;
    float land_f = noisef(sx2 / 800.0f, sy2 / 800.0f) * 0.62f +
                   noisef(sx2 / 380.0f + 7.0f, sy2 / 380.0f) * 0.20f +
                   noisef(sx2 / 520.0f + 3.0f, sy2 / 520.0f) * 0.14f +
                   noisef(sx2 / 170.0f + 5.0f, sy2 / 170.0f) * 0.06f;
    float land = smooth01(0.59f, 0.63f, land_f);
    float3 surface = mixc(mixc(float3(0.015f, 0.05f, 0.11f), float3(0.04f, 0.22f, 0.42f), daylight),
                          mixc(float3(0.03f, 0.05f, 0.025f), float3(0.16f, 0.30f, 0.13f), daylight), land);
    float cloud = fbmf((x + t * 7.0f) / 240.0f, y / 160.0f);
    surface = mixc(surface, mixc(float3(0.05f, 0.06f, 0.08f), float3(0.85f, 0.88f, 0.92f), daylight),
                   smooth01(0.50f, 0.75f, cloud) * 0.45f);
    float city = hashf(floor(sx2 / 18.0f), floor(sy2 / 18.0f));
    if (city > 0.62f) surface += float3(1.0f, 0.75f, 0.35f) * (land * (1.0f - daylight) * 0.35f);
    col = surface;
  }
  float limb = abs(d - radius);
  col += float3(0.35f, 0.65f, 1.0f) * (exp_neg(-limb / 110.0f) * 0.18f + exp_neg(-limb / 5.0f) * 0.45f);
  if (limb < 260.0f) for (int i = 0; i < 5; ++i) {
    float px = p.satellites[i].x, py = p.satellites[i].y;
    float dd = (x - px) * (x - px) + (y - py) * (y - py);
    col += float3(1.0f) * (exp_neg(-dd / 18.0f) * 0.8f);
  }
  return col;
}

constant float3 kCard[8] = {
  float3(1.0f, 0.08f, 0.58f), float3(0.0f, 1.0f, 1.0f), float3(1.0f), float3(1.0f, 0.95f, 0.0f),
  float3(0.02f, 0.02f, 0.03f), float3(1.0f, 0.32f, 0.02f), float3(0.16f, 0.32f, 1.0f),
  float3(0.18f, 0.9f, 0.32f)};
static float3 test_card(constant Params &p, float x, float y) {
  float drift = p.input.w != 0.0f ? 0.0f : p.clock.y * 16.0f;
  float px = x + drift, py = y + drift * 0.5f;
  int cx = int(floor(px / 64.0f)), cy = int(floor(py / 64.0f));
  float3 col = kCard[((cx & 3) + ((cy & 1) << 2)) & 7];
  if (abs(fmod(px, 64.0f)) < 3.0f || abs(fmod(py, 64.0f)) < 3.0f) col = float3(1.0f);
  if (x < 6.0f || y < 6.0f || x > p.window.x - 6.0f || y > p.window.y - 6.0f)
    col = float3(1.0f, 0.95f, 0.0f);
  return col;
}

fragment float4 _main(FsIn in [[stage_in]], constant Params &p [[buffer(0)]]) {
  float x = in.uv.x * p.window.x;
  float y = in.uv.y * p.window.y;
  int scene = int(p.window.z);
  float3 base = p.base.xyz;
  float3 c = base;
  if (scene == 8) return float4(clamp(test_card(p, x, y), 0.0f, 1.0f), 1.0f);
  if (scene <= 4) {
    float3 ink = scene == 0 ? northlight(p, x, y)
               : scene == 1 ? deep_current(p, x, y)
               : scene == 2 ? fogline(p, x, y)
               : scene == 3 ? tidal(p, x, y) : silk(p, x, y);
    c = clamp(base + ink, 0.0f, 1.0f);
  } else if (scene == 5) c = flock(p, x, y);
  else if (scene == 6) c = mixc(base, beach(p, x, y), 0.88f);
  else c = orbit(p, x, y);
  c = mixc(c, base, p.window.w);
  return float4(clamp(c, 0.0f, 1.0f), 1.0f);
}
)MSL";
    return build_pipeline_for(p, kFragment, sizeof(FieldParams),
                              "hanabi-field-shader", "hanabi-field-pipeline",
                              "field-gpu", "the backdrop fields'");
}


}  // namespace

bool enabled() {
    static const bool on = [] {
        const char* v = std::getenv("HANABI_LAVA_GPU");
        return v == nullptr || *v == '\0' || std::strcmp(v, "0") != 0;
    }();
    return on && !pipeline().failed;
}

void destroy(Target& t) {
    if (!sg_isvalid()) {
        t = {};
        return;
    }
    if (t.texture_view) sg_destroy_view({t.texture_view});
    if (t.color_view) sg_destroy_view({t.color_view});
    if (t.sampler) sg_destroy_sampler({t.sampler});
    if (t.image) sg_destroy_image({t.image});
    t = {};
}

namespace {
bool render_with(Pipeline& p, bool built, Target& t, int width, int height,
                 const void* uniforms, std::size_t uniform_size) {
    if (width <= 0 || height <= 0 || !built) {
        ++p.stats.failures;
        return false;
    }
    if (t.image == 0 || t.width != width || t.height != height) {
        destroy(t);
        sg_image_desc id{};
        id.usage.color_attachment = true;
        id.usage.immutable = true;
        id.width = width;
        id.height = height;
        id.pixel_format = SG_PIXELFORMAT_RGBA8;
        id.sample_count = 1;
        id.label = "hanabi-backdrop-field";
        const sg_image image = sg_make_image(&id);
        sg_view_desc cvd{};
        cvd.color_attachment.image = image;
        cvd.label = "hanabi-backdrop-color";
        const sg_view color = sg_make_view(&cvd);
        sg_view_desc tvd{};
        tvd.texture.image = image;
        tvd.label = "hanabi-backdrop-texture";
        const sg_view texture = sg_make_view(&tvd);
        // Linear: the lamp's texture is the window's own backing size,
        // so the UI samples it 1:1, while the smoke keeps the CPU
        // field's texel grid and the filter is what upscales it, the
        // same way it always did.
        sg_sampler_desc sd{};
        sd.min_filter = SG_FILTER_LINEAR;
        sd.mag_filter = SG_FILTER_LINEAR;
        sd.wrap_u = SG_WRAP_CLAMP_TO_EDGE;
        sd.wrap_v = SG_WRAP_CLAMP_TO_EDGE;
        sd.label = "hanabi-backdrop-sampler";
        const sg_sampler sampler = sg_make_sampler(&sd);
        if (sg_query_image_state(image) != SG_RESOURCESTATE_VALID ||
            sg_query_view_state(color) != SG_RESOURCESTATE_VALID ||
            sg_query_view_state(texture) != SG_RESOURCESTATE_VALID ||
            sampler.id == 0) {
            t = {image.id, color.id, texture.id, sampler.id, 0, 0};
            destroy(t);
            ++p.stats.failures;
            return false;
        }
        t = {image.id, color.id, texture.id, sampler.id, width, height};
    }
    sg_pass pass{};
    pass.action.colors[0].load_action = SG_LOADACTION_CLEAR;
    pass.action.colors[0].clear_value = {0.0f, 0.0f, 0.0f, 1.0f};
    pass.attachments.colors[0] = {t.color_view};
    sg_begin_pass(&pass);
    sg_apply_pipeline(p.pip);
    sg_apply_uniforms(0, {uniforms, uniform_size});
    sg_draw(0, 4, 1);
    sg_end_pass();
    ++p.stats.renders;
    p.stats.last_width = width;
    p.stats.last_height = height;
    return true;
}

}  // namespace

bool render(Target& t, int width, int height, const Params& params) {
    return render_with(pipeline(), build_pipeline(), t, width, height,
                       &params, sizeof(params));
}

bool smoke_enabled() {
    static const bool on = [] {
        const char* v = std::getenv("HANABI_SMOKE_GPU");
        return v == nullptr || *v == '\0' || std::strcmp(v, "0") != 0;
    }();
    return on && !smoke_pipeline().failed;
}

bool render_smoke(Target& t, int width, int height,
                  const SmokeParams& params) {
    return render_with(smoke_pipeline(), build_smoke_pipeline(), t, width,
                       height, &params, sizeof(params));
}

Stats smoke_stats() { return smoke_pipeline().stats; }

bool field_enabled() {
    static const bool on = [] {
        const char* v = std::getenv("HANABI_FIELD_GPU");
        return v == nullptr || *v == '\0' || std::strcmp(v, "0") != 0;
    }();
    return on && !field_pipeline().failed;
}

bool render_field(Target& t, int width, int height,
                  const FieldParams& params) {
    return render_with(field_pipeline(), build_field_pipeline(), t, width,
                       height, &params, sizeof(params));
}

Stats field_stats() { return field_pipeline().stats; }

Stats stats() { return pipeline().stats; }

}  // namespace hanabi::lava_gpu
