#include "linux_overlay.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "frame_metrics.h"
#include "host_policy.h"
#include "jpt_geometry_bridge.h"
#include "linux_d3d.h"
#include "linux_vulkan.h"
#include "linux_panel.h"
#include "linux_text.h"
#include "window_title.h"

#define NOTICE_MS 2500u
#define TEXT_HEIGHT (-18)
#define MARGIN 8

static struct {
    int frame_counter;
    fps_counter_t fps;
    int fps_ready, fps_started;
    char notice[96];
    uint64_t notice_until;
    uint32_t* buffer;
    size_t capacity;
    uint32_t* layer; /* the premultiplied layer */
    size_t layer_capacity;
    int gpu_panel, panel_due, panel_scene_set;
    float panel_dpi, panel_scene[4];
    char panel_counter[512];
} O;

void lx_overlay_reset(void) {
    const int gpu_panel = O.gpu_panel;
    free(O.buffer);
    free(O.layer);
    memset(&O, 0, sizeof O);
    O.gpu_panel = gpu_panel;
}

void lx_overlay_set_gpu_panel(int on) {
    O.gpu_panel = on != 0;
    O.panel_due = 0;
}

int lx_overlay_panel_due(void) { return O.panel_due; }

int lx_overlay_build_panel_gpu(struct dmp_gpu_draw_s* out, int width, int height) {
    if (!O.panel_due) return 0;
    return lx_panel_build_gpu(out, width, height, O.panel_dpi, O.panel_scene_set ? O.panel_scene : NULL,
                              O.panel_counter[0] ? O.panel_counter : NULL);
}

#ifdef _WIN32
int lx_overlay_draw_panel_d3d11(void* device, void* context, void* target, int width, int height) {
    if (!O.panel_due) return 0;
    return lx_panel_draw_d3d11(device, context, target, width, height, O.panel_dpi, O.panel_scene_set ? O.panel_scene : NULL,
                               O.panel_counter[0] ? O.panel_counter : NULL);
}
#endif

static void leave_panel_to_gpu(float dpi_scale, const float* scene, const char* counter) {
    O.panel_due = 1;
    O.panel_dpi = dpi_scale;
    O.panel_scene_set = scene != NULL;
    if (scene) memcpy(O.panel_scene, scene, sizeof O.panel_scene);
    snprintf(O.panel_counter, sizeof O.panel_counter, "%s", counter ? counter : "");
}

void lx_overlay_configure(int frame_counter_on) { O.frame_counter = frame_counter_on ? FM_OVERLAY_FPS : FM_OVERLAY_OFF; }

/* F6: off, the FPS counter, the performance overlay, off. */
void lx_overlay_toggle_frame_counter(void) { O.frame_counter = fm_overlay_next(O.frame_counter); }

int lx_overlay_frame_counter_on(void) { return O.frame_counter != FM_OVERLAY_OFF; }

const char* lx_overlay_frame_counter_mode(void) { return fm_overlay_name(O.frame_counter); }

int lx_overlay_performance_on(void) { return O.frame_counter == FM_OVERLAY_PERF; }

void lx_overlay_frame_presented(uint64_t now_ms) {
    if (!O.fps_started) {
        fps_counter_init(&O.fps, 1000, (int64_t)now_ms);
        O.fps_started = 1;
    }
    if (fps_counter_present(&O.fps, (int64_t)now_ms)) O.fps_ready = 1;
}

int lx_overlay_fps(double* fps) {
    *fps = O.fps_ready ? O.fps.fps : 0.0;
    return O.fps_ready;
}

int lx_overlay_frame_counter_text(char* out, unsigned capacity) {
    char fps[32];
    if (lx_d3d_hardware() && jpt_geometry_status(out, capacity, lx_vk_uses_vulkan() ? "Vulkan" : "D3D11")) return 1;
    if (!O.fps_ready) return 0;
    title_fps_text(O.fps.fps, fps, sizeof fps);
    return fm_overlay_text(O.frame_counter, fps, out, capacity);
}

void lx_overlay_notice(const char* text, uint64_t now_ms) {
    if (!text || !*text) return;
    strncpy(O.notice, text, sizeof O.notice - 1);
    O.notice[sizeof O.notice - 1] = 0;
    O.notice_until = now_ms + NOTICE_MS;
}

typedef struct {
    uint32_t* pixels;
    int width, height;
    uint32_t color;
    int premultiplied; /* the pixels are the premultiplied overlay layer: alpha is blended too */
} canvas_t;

static void put(void* context, int x, int y, int coverage) {
    canvas_t* c = (canvas_t*)context;
    uint32_t* p;
    uint32_t old, mix = 0, color = c->premultiplied ? c->color | 0xFF000000u : c->color;
    if (x < 0 || y < 0 || x >= c->width || y >= c->height || coverage <= 0) return;
    if (coverage > 255) coverage = 255;
    p = c->pixels + (size_t)y * (size_t)c->width + (size_t)x;
    old = *p;
    for (int shift = 0; shift <= (c->premultiplied ? 24 : 16); shift += 8) {
        uint32_t a = (old >> shift) & 0xFFu, b = (color >> shift) & 0xFFu;
        mix |= ((a * (uint32_t)(255 - coverage) + b * (uint32_t)coverage) / 255u) << shift;
    }
    *p = mix;
}

static int text_width(float scale, const char* s) { return lx_text_width(scale, s, (int)strlen(s), 0); }

static void draw_text(canvas_t* c, float scale, const char* s, int x, int baseline) {
    static const int outline[8][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 }, { -1, -1 }, { 1, 1 }, { -1, 1 }, { 1, -1 } };
    for (int pass = 0; pass < 2; pass++) {
        c->color = pass == 0 ? 0x000000u : 0xFFFFFFu;
        for (int shadow = 0; shadow < (pass == 0 ? 8 : 1); shadow++) {
            int pen = x;
            int dx = pass == 0 ? outline[shadow][0] : 0, dy = pass == 0 ? outline[shadow][1] : 0;
            for (const char* p = s; *p; p++) {
                lx_text_glyph(scale, (uint8_t)*p, 0, pen + dx, baseline + dy, put, c);
                pen += lx_text_advance(scale, (uint8_t)*p, 0);
            }
        }
    }
}

static uint32_t from_565(uint16_t v) {
    uint32_t r = (v >> 11) & 31u, g = (v >> 5) & 63u, b = v & 31u;
    return ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
}

int lx_overlay_compose(const lx_frame_t* in, lx_frame_t* out, uint64_t now_ms) {
    char counter[512];
    int counter_on = lx_overlay_frame_counter_text(counter, sizeof counter);
    int notice_on = O.notice[0] && now_ms < O.notice_until;
    size_t pixels;
    canvas_t canvas;
    float scale;
    lx_text_metrics_t m;
    int panel_on = lx_panel_wanted(counter_on);
    if ((!counter_on && !notice_on && !panel_on) || !in->pixels || in->width <= 0 || in->height <= 0) return 0;
    pixels = (size_t)in->width * (size_t)in->height;
    if (O.capacity < pixels) {
        uint32_t* grown = (uint32_t*)realloc(O.buffer, pixels * 4u);
        if (!grown) return 0;
        O.buffer = grown;
        O.capacity = pixels;
    }
    for (int y = 0; y < in->height; y++) {
        const uint8_t* row = (const uint8_t*)in->pixels + (size_t)y * (size_t)in->pitch;
        uint32_t* dst = O.buffer + (size_t)y * (size_t)in->width;
        if (in->format == LX_PF_RGB565)
            for (int x = 0; x < in->width; x++) dst[x] = from_565(((const uint16_t*)row)[x]);
        else
            memcpy(dst, row, (size_t)in->width * 4u);
    }
    canvas.pixels = O.buffer, canvas.width = in->width, canvas.height = in->height, canvas.color = 0, canvas.premultiplied = 0;
    scale = lx_text_scale(TEXT_HEIGHT * (in->height >= 720 ? in->height / 480 : 1));
    lx_text_metrics(scale, &m);
    if (panel_on) {
        lx_panel_draw(O.buffer, in->width, in->height, in->width, counter_on ? counter : NULL);
        counter_on = 0;
    }
    if (counter_on) draw_text(&canvas, scale, counter, in->width - MARGIN - text_width(scale, counter), MARGIN + m.ascent);
    if (notice_on) draw_text(&canvas, scale, O.notice, (in->width - text_width(scale, O.notice)) / 2, in->height - MARGIN - m.descent);
    *out = *in;
    out->pixels = O.buffer;
    out->pitch = in->width * 4;
    out->format = LX_PF_XRGB8888;
    return 1;
}

const uint8_t* lx_overlay_layer(int w, int h, float dpi_scale, const float* scene, uint64_t now_ms) {
    const size_t n = w > 0 && h > 0 ? (size_t)w * (size_t)h : 0;
    char counter[512];
    int counter_on = lx_overlay_frame_counter_text(counter, sizeof counter);
    const int notice_on = O.notice[0] && now_ms < O.notice_until;
    int panel_on = lx_panel_wanted(counter_on);
    int drawn = 0;
    O.panel_due = 0;
    if (n && panel_on && O.gpu_panel) {
        leave_panel_to_gpu(dpi_scale, scene, counter_on ? counter : NULL);
        panel_on = counter_on = 0;
    }
    if (!n || (!counter_on && !notice_on && !panel_on)) return NULL;
    if (O.layer_capacity < n) {
        uint32_t* grown = (uint32_t*)realloc(O.layer, n * sizeof(uint32_t));
        if (!grown) return NULL;
        O.layer = grown;
        O.layer_capacity = n;
    }
    memset(O.layer, 0, n * sizeof(uint32_t));
    if (panel_on && lx_panel_draw_layer((uint8_t*)O.layer, w, h, dpi_scale, scene, counter_on ? counter : NULL)) {
        uint8_t* p = (uint8_t*)O.layer;
        for (size_t i = 0; i < n; i++, p += 4)
            if (O.layer[i] && p[3] != 255) {
                p[0] = (uint8_t)((p[0] * p[3] + 127) / 255);
                p[1] = (uint8_t)((p[1] * p[3] + 127) / 255);
                p[2] = (uint8_t)((p[2] * p[3] + 127) / 255);
            }
        drawn = 1;
    }
    if (panel_on) counter_on = 0;
    if (counter_on || notice_on) {
        canvas_t canvas = { O.layer, w, h, 0, 1 };
        const float scale = lx_text_scale(TEXT_HEIGHT * (h >= 720 ? h / 480 : 1));
        lx_text_metrics_t m;
        lx_text_metrics(scale, &m);
        if (counter_on) draw_text(&canvas, scale, counter, w - MARGIN - text_width(scale, counter), MARGIN + m.ascent);
        if (notice_on) draw_text(&canvas, scale, O.notice, (w - text_width(scale, O.notice)) / 2, h - MARGIN - m.descent);
        drawn = 1;
    }
    return drawn ? (const uint8_t*)O.layer : NULL;
}
