#include "linux_panel.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "debug_menu.h"
#include "debug_menu_panel.h"
#include "text_layer.h"

#ifdef _WIN32
#include <windows.h>

#include "d3d_legacy.h"
#endif

extern const unsigned char lx_font_data[];
extern const unsigned long lx_font_data_size;

#define BASE_HEIGHT 480.0f
#define SCALE_MAX 4.0f

static int s_font_set;

int lx_panel_wanted(int frame_counter_on) { return debug_menu_overlay_wanted(frame_counter_on); }

static float dpi_scale(int height) {
    float scale = (float)height / BASE_HEIGHT * 1.2f;
    return scale < 1.0f ? 1.0f : scale > SCALE_MAX ? SCALE_MAX : scale;
}

int lx_panel_draw(uint32_t* pixels, int width, int height, int pitch, const char* counter) {
    dmp_frame_t f;
    memset(&f, 0, sizeof f);
    f.view_w = (float)width;
    f.view_h = (float)height;
    f.dpi_scale = dpi_scale(height);
    debug_menu_fill_frame(&f);
    if (counter && counter[0]) f.counter = counter;
    if (!f.menu && !f.hud && !f.counter && !f.script) return 0;
    if (!s_font_set) dmp_set_fallback_font_memory(lx_font_data, (size_t)lx_font_data_size), s_font_set = 1;
    dmp_draw_software(pixels, width, height, pitch, &f);
    return 1;
}

static uint32_t s_rgba565[65536];
static int s_rgba565_ready;
static uint32_t* s_text_pixels;
static size_t s_text_cap;
static unsigned s_text_version;
static tl_rect_t s_text_dirty;

/* The game's text of this frame as the panel's software layer (debug_menu_win.c take_software_text_layer). */
static int take_text_layer(dmp_text_layer_t* out) {
    tl_view_t v;
    size_t tw, th;
    if (!tl_current(&v) || !v.w || !v.h || v.dirty.right <= v.dirty.left || v.dirty.bottom <= v.dirty.top) return 0;
    if (!s_rgba565_ready) {
        for (uint32_t p = 0; p < 65536u; p++) {
            const uint32_t r5 = (p >> 11) & 31u, g6 = (p >> 5) & 63u, b5 = p & 31u;
            s_rgba565[p] = ((r5 << 3) | (r5 >> 2)) | ((g6 << 2) | (g6 >> 4)) << 8 | ((b5 << 3) | (b5 >> 2)) << 16 | 0xFF000000u;
        }
        s_rgba565_ready = 1;
    }
    tw = (size_t)(v.dirty.right - v.dirty.left);
    th = (size_t)(v.dirty.bottom - v.dirty.top);
    if (tw * th > s_text_cap) {
        uint32_t* grown = (uint32_t*)realloc(s_text_pixels, tw * th * sizeof *grown);
        if (!grown) return 0;
        s_text_pixels = grown;
        s_text_version = 0;
        s_text_cap = tw * th;
    }
    if (v.version != s_text_version || memcmp(&v.dirty, &s_text_dirty, sizeof v.dirty)) {
        tl_expand(&v.dirty, s_rgba565, s_text_pixels, tw);
        s_text_version = v.version;
        s_text_dirty = v.dirty;
    }
    out->texture = s_text_pixels;
    out->legacy_w = (int)v.w;
    out->legacy_h = (int)v.h;
    out->left = (int)v.dirty.left;
    out->top = (int)v.dirty.top;
    out->right = (int)v.dirty.right;
    out->bottom = (int)v.dirty.bottom;
    out->software_rgba = 1;
    out->version = v.version;
    return 1;
}

static void layer_frame(dmp_frame_t* f, int width, int height, float dpi_scale, const float* scene) {
    memset(f, 0, sizeof *f);
    f->view_w = (float)width;
    f->view_h = (float)height;
    f->dpi_scale = dpi_scale < 1.0f ? 1.0f : dpi_scale;
    /* The compass sits in the 3D picture the game draws, which its view-size setting can leave smaller than the frame. */
    if (scene && scene[0] >= 0.0f && scene[1] >= 0.0f && scene[0] + scene[2] <= 1.001f && scene[1] + scene[3] <= 1.001f) {
        f->scene_x = scene[0] * f->view_w;
        f->scene_y = scene[1] * f->view_h;
        f->scene_w = scene[2] * f->view_w;
        f->scene_h = scene[3] * f->view_h;
    }
    debug_menu_fill_frame(f);
    if (!s_font_set) dmp_set_fallback_font_memory(lx_font_data, (size_t)lx_font_data_size), s_font_set = 1;
}

int lx_panel_build_gpu(struct dmp_gpu_draw_s* out, int width, int height, float dpi_scale, const float* scene,
                       const char* counter) {
    dmp_frame_t f;
    dmp_text_layer_t text;
    memset(&text, 0, sizeof text);
    layer_frame(&f, width, height, dpi_scale, scene);
    if (f.hud && take_text_layer(&text)) f.text_layer = &text;
    if (counter && counter[0]) f.counter = counter;
    return dmp_build_gpu(out, width, height, &f);
}

int lx_panel_draw_layer(uint8_t* rgba, int width, int height, float dpi_scale, const float* scene, const char* counter) {
    dmp_frame_t f;
    dmp_text_layer_t text;
    memset(&text, 0, sizeof text);
    layer_frame(&f, width, height, dpi_scale, scene);
    if (f.hud && take_text_layer(&text)) f.text_layer = &text;
    if (counter && counter[0]) f.counter = counter;
    return dmp_draw_rgba(rgba, width, height, &f, NULL, 0, 0);
}

#ifdef _WIN32
/* As debug_menu_win.c debug_menu_overlay: the game's text goes up as its dirty rectangle, the rest is drawn by the GPU. */
int lx_panel_draw_d3d11(void* device, void* context, void* target, int width, int height, float dpi_scale, const float* scene,
                        const char* counter) {
    dmp_frame_t f;
    dmp_text_layer_t text;
    memset(&text, 0, sizeof text);
    layer_frame(&f, width, height, dpi_scale, scene);
    if (f.hud && present_take_text_layer(&text.texture, &text.legacy_w, &text.legacy_h, &text.left, &text.top, &text.right,
                                         &text.bottom))
        f.text_layer = &text;
    if (counter && counter[0]) f.counter = counter;
    dmp_draw((struct ID3D11Device*)device, (struct ID3D11DeviceContext*)context, (struct ID3D11RenderTargetView*)target, width,
             height, &f);
    return 1;
}
#endif

const dml_hits_t* lx_panel_hits(void) { return dmp_hits(); }

void lx_panel_release(void) {
    dmp_release();
    s_font_set = 0;
    free(s_text_pixels);
    s_text_pixels = NULL;
    s_text_cap = 0;
    s_text_version = 0;
}
