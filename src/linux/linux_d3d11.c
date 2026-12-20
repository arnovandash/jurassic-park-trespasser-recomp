#include "linux_d3d11.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>

#include <SDL3/SDL_properties.h>
#include <SDL3/SDL_video.h>

#include "d3d11_seam.h"
#include "d3d_legacy.h"
#include "frame_metrics.h"
#include "jpt_frame_pacer.h"
#include "linux_display.h"
#include "linux_log.h"
#include "linux_overlay.h"
#include "linux_video_subtitles.h"
#include "perf_sections.h"
#include "video_hd_platform.h"

static struct {
    int chosen;
    jpt_config_t cfg;
    jpt_perf_policy_t perf;
    char cache_dir[512];
    HWND window;
    int offscreen;
    uint32_t win_w, win_h;
} D;

static void filter_of(const jpt_config_t* c, int* filter, unsigned* anisotropy) {
    static const unsigned levels[JPT_FILTER_COUNT] = { 0, 0, 0, 4, 8, 16 };
    *anisotropy = levels[c->texture_filter];
    if (c->texture_filter == JPT_FILTER_ORIGINAL) *filter = D3DR_FILTER_ORIGINAL;
    else if (c->texture_filter == JPT_FILTER_NEAREST) *filter = D3DR_FILTER_NEAREST;
    else if (c->texture_filter == JPT_FILTER_BILINEAR) *filter = D3DR_FILTER_BILINEAR;
    else *filter = D3DR_FILTER_ANISOTROPIC;
}

static void follow_render_box(void) {
    const jpt_size_t box = lx_display_box(&D.cfg, (int)D.win_w, (int)D.win_h);
    d3d11_seam_set_render_box(box.width > 0 ? (unsigned)box.width : 0u, box.height > 0 ? (unsigned)box.height : 0u);
}

void lx_d3d11_configure(const jpt_config_t* cfg, const jpt_perf_policy_t* perf, const char* cache_dir) {
    D.cfg = *cfg;
    D.perf = *perf;
    snprintf(D.cache_dir, sizeof D.cache_dir, "%s", cache_dir ? cache_dir : "");
    D.chosen = 1;
}

void lx_d3d11_card_name(char* out, size_t cap) {
    dd_adapter_t adapter;
    if (d3d11_present_adapter(&adapter) && adapter.description[0]) snprintf(out, cap, "%s", adapter.description);
}

void lx_d3d11_window_failed(void) {
    D.chosen = 0;
    lx_overlay_set_gpu_panel(0);
}

static void renderer_config(uint32_t width, uint32_t height, jpt_win_renderer_cfg_t* rc) {
    const jpt_size_t box = lx_display_box(&D.cfg, (int)width, (int)height);
    memset(rc, 0, sizeof *rc);
    rc->requested = JPT_RENDERER_D3D11;
    rc->gpu_request = D.cfg.graphics_card;
    rc->box_w = box.width > 0 ? (unsigned)box.width : 0u;
    rc->box_h = box.height > 0 ? (unsigned)box.height : 0u;
    filter_of(&D.cfg, &rc->filter, &rc->anisotropy);
    rc->msaa = D.cfg.msaa;
    rc->vsync = D.cfg.vsync;
    rc->stretch = D.cfg.stretch;
    rc->aspect = D.cfg.aspect;
    rc->ao_level = D.cfg.ambient_occlusion;
    rc->water_refraction = lx_d3d_water_enabled();
    rc->enhanced_sky = D.cfg.enhanced_sky;
    rc->threaded = D.perf.threaded;
    rc->threaded_needs_driver_lists = D.perf.threaded_needs_driver_lists;
    rc->frame_queue = jpt_frame_queue_depth(D.perf.threaded, D.perf.frame_queue, D.perf.low_latency);
    rc->low_latency = D.perf.low_latency;
    rc->shader_cache = D.perf.shader_cache;
    rc->cache_dir = D.cache_dir[0] ? D.cache_dir : NULL;
}

int lx_d3d11_attach(struct SDL_Window* window, uint32_t width, uint32_t height, char* why, size_t why_cap) {
    jpt_win_renderer_cfg_t rc;
    const jpt_size_t box = lx_display_box(&D.cfg, (int)width, (int)height);
    HWND hwnd = window ? (HWND)SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL)
                       : NULL;
    if (!D.chosen || !hwnd) {
        snprintf(why, why_cap, "%s", D.chosen ? "the window has no Win32 handle" : "Direct3D 11 was not chosen");
        return 0;
    }
    d3d11_seam_stop();
    D.offscreen = 0;
    renderer_config(width, height, &rc);
    if (!d3d11_seam_start(&rc)) {
        snprintf(why, why_cap, "no Direct3D 11 device could be created");
        return 0;
    }
    D.window = hwnd;
    D.win_w = width;
    D.win_h = height;
    lx_overlay_set_gpu_panel(1);
    lx_log("d3d11", "Direct3D 11 presents into the %ux%u window; render box %dx%d", width, height, box.width, box.height);
    return 1;
}

void lx_d3d11_on_resize(uint32_t width, uint32_t height) {
    if (!width || !height) return;
    D.win_w = width;
    D.win_h = height;
    if (D.window) follow_render_box();
}

void lx_d3d11_window_size(int* width, int* height) {
    if (width) *width = (int)D.win_w;
    if (height) *height = (int)D.win_h;
}

static int draw_panel(void* device, void* context, void* target, int width, int height) {
    const int64_t begin = perf_section_begin();
    const int drawn = lx_overlay_draw_panel_d3d11(device, context, target, width, height);
    fm_time(FM_T_FLIP_PANEL, perf_section_ms(begin, perf_section_begin()));
    return drawn;
}

static int present_of(d3d11_seam_present_t* p, int picture_w, int picture_h) {
    lx_view_t v;
    if (!D.window || !D.win_w || !D.win_h || picture_w <= 0 || picture_h <= 0) return 0;
    v = lx_present_view((int)D.win_w, (int)D.win_h, picture_w, picture_h, D.cfg.stretch);
    if (v.w <= 0 || v.h <= 0) return 0;
    memset(p, 0, sizeof *p);
    p->window = D.window;
    p->width = D.win_w;
    p->height = D.win_h;
    p->view[0] = (float)v.x / (float)D.win_w;
    p->view[1] = (float)v.y / (float)D.win_h;
    p->view[2] = (float)(v.x + v.w) / (float)D.win_w;
    p->view[3] = (float)(v.y + v.h) / (float)D.win_h;
    p->vsync = D.cfg.vsync;
    return 1;
}

/* The scene keeps the shape of the 3D target, as Vulkan presents it. */
static void scene_shape(int* w, int* h) {
    uint32_t tw = 0, th = 0;
    d3d11_seam_target_size(&tw, &th);
    if (tw && th) *w = (int)tw, *h = (int)th;
}

lx_view_t lx_d3d11_view(int w, int h, int scene) {
    lx_view_t none = { 0, 0, 0, 0 };
    if (!D.win_w || !D.win_h || w <= 0 || h <= 0) return none;
    if (scene) scene_shape(&w, &h);
    return lx_present_view((int)D.win_w, (int)D.win_h, w, h, D.cfg.stretch);
}

void lx_d3d11_present_frame(const lx_frame_t* frame) {
    d3d11_seam_present_t p;
    if (!frame || !frame->pixels || !present_of(&p, frame->width, frame->height)) return;
    p.overlay = frame->overlay;
    p.overlay_w = frame->overlay_w;
    p.overlay_h = frame->overlay_h;
    if (lx_overlay_panel_due()) p.draw_panel = draw_panel;
    d3d11_seam_present_picture(&p, frame->pixels, frame->width, frame->height, frame->pitch, frame->format == LX_PF_RGB565);
}

void lx_d3d11_present_scene(const lx_scene_frame_t* frame) {
    d3d11_seam_present_t p;
    int w, h;
    if (!frame) return;
    w = frame->width, h = frame->height;
    scene_shape(&w, &h);
    if (!present_of(&p, w, h)) return;
    p.overlay = frame->overlay;
    p.overlay_w = frame->overlay_w;
    p.overlay_h = frame->overlay_h;
    if (lx_overlay_panel_due()) p.draw_panel = draw_panel;
    p.frontend = frame->frontend;
    p.frontend_w = frame->frontend_w;
    p.frontend_h = frame->frontend_h;
    memcpy(p.frontend_dirty, frame->frontend_dirty, sizeof p.frontend_dirty);
    d3d11_seam_present_scene(&p);
}

/* As video_hd.c show_frame draws on the x86 host's video surface. */
int lx_d3d11_present_video(const vh_frame_t* f, const vl_layout_t* layout, const lx_vsub_image_t* subtitle) {
    d3d11_seam_present_t p;
    video_gpu_frame_t frame;
    d3d11_seam_subtitle_t sub;
    if (!present_of(&p, (int)D.win_w, (int)D.win_h)) return 0;
    memset(&frame, 0, sizeof frame);
    if (f) {
        frame.rows = f->rows;
        frame.stride = f->stride;
        frame.width = f->width;
        frame.policy = f->policy;
        frame.rgb565 = f->rgb565;
        frame.palette_map = f->palette_map;
        frame.palette_changed = f->palette_changed;
        frame.smooth = 1;
        frame.deblock = 1;
        frame.stray_bottom_line = f->stray_line;
    }
    if (subtitle) {
        sub.pixels = subtitle->pixels;
        sub.x = subtitle->x, sub.y = subtitle->y, sub.w = subtitle->w, sub.h = subtitle->h;
        sub.generation = subtitle->generation;
    }
    return d3d11_seam_present_video(&p, f ? &frame : NULL, layout, subtitle ? &sub : NULL);
}

void lx_d3d11_set_gamma(const uint16_t* ramp) { d3d11_seam_set_gamma(ramp); }

void lx_d3d11_shutdown(void) {
    lx_overlay_set_gpu_panel(0);
    d3d11_seam_stop();
    D.window = NULL;
    D.offscreen = 0;
}

/* ---- the operations linux_d3d_target.c draws with ---- */

static int gpu_available(void) { return D.offscreen || (D.chosen && lx_window_backend() != lx_virtual_backend()); }
static int gpu_begin(uint32_t legacy_w, uint32_t legacy_h) { return (D.window || D.offscreen) && d3d11_seam_begin(legacy_w, legacy_h); }

static void gpu_water_params(float strength, float rhw_metre, const float bounds[4], const float* waves, uint32_t w, uint32_t h) {
    /* The renderer takes the strength and the metre from ce_effects.h and the bounds from its own scissor, as on x86. */
    (void)strength;
    (void)rhw_metre;
    (void)bounds;
    d3d11_seam_water_params(waves, w, h);
}

static void gpu_ao_params(int level, float tan_half_height, int gameplay) {
    (void)tan_half_height;
    d3d11_seam_ao_params(level, gameplay);
}

static int gpu_draw(const jpt_render_state_t* st, int prim, const jpt_render_vertex_t* vertices, uint32_t count,
                    const uint16_t* indices, uint32_t index_count) {
    fm_count(FM_DRAW_CALLS, 1);
    return d3d11_seam_draw(st, prim, vertices, count, indices, index_count);
}

static int gpu_draw_guest(const jpt_render_state_t* st, int prim, uint32_t fvf, const void* vertices, uint32_t count,
                          const uint16_t* indices, uint32_t index_count) {
    fm_count(FM_DRAW_CALLS, 1);
    return d3d11_seam_draw_guest(st, prim, fvf, vertices, count, indices, index_count);
}

static const lx_gpu_ops_t k_gpu_ops = {
    "Direct3D 11",
    gpu_available,
    gpu_begin,
    d3d11_seam_target_size,
    d3d11_seam_uses_mips,
    d3d11_seam_texture_create,
    d3d11_seam_texture_update,
    d3d11_seam_texture_alive,
    d3d11_seam_texture_destroy,
    d3d11_seam_scissor,
    gpu_draw,
    d3d11_seam_clear,
    d3d11_seam_select_waves,
    gpu_water_params,
    d3d11_seam_sky_params,
    gpu_ao_params,
    d3d11_seam_read_scene,
    d3d11_seam_read_last,
    d3d11_seam_overlay,
    d3d11_seam_generation,
    d3d11_seam_texture_polygon_prepare,
    d3d11_seam_texture_polygon,
    d3d11_present_memory,
    gpu_draw_guest,
    NULL,
    d3d11_seam_shade_ready,
    d3d11_seam_shade_materials,
    d3d11_seam_shade_fog,
    d3d11_seam_terrain_mesh,
    d3d11_seam_terrain_draw,
    d3d11_seam_mesh_draw,
    d3d11_seam_overlay_depth,
};

const lx_gpu_ops_t* lx_d3d11_gpu(void) { return &k_gpu_ops; }

const lx_gpu_ops_t* lx_d3d11_offscreen_gpu(uint32_t width, uint32_t height, int render_thread) {
    jpt_win_renderer_cfg_t rc;
    lx_d3d11_shutdown();
    jpt_config_defaults(&D.cfg);
    memset(&D.perf, 0, sizeof D.perf);
    D.perf.threaded = render_thread;
    D.cache_dir[0] = 0;
    D.win_w = width;
    D.win_h = height;
    renderer_config(width, height, &rc);
    if (!d3d11_seam_start(&rc)) return NULL;
    D.chosen = D.offscreen = 1;
    return &k_gpu_ops;
}
