#include "jpt_display.h"
#include "jpt_compat.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define MAX_TARGET 16384

const jpt_aspect_t jpt_aspects[JPT_ASPECT_COUNT] = {
    { "4:3", "4:3 (original)", 4, 3, 800, 600 },
    { "16:9", "16:9", 16, 9, 1024, 576 },
    { "16:10", "16:10", 16, 10, 960, 600 },
    { "21:9", "21:9 Ultrawide", 64, 27, 1280, 540 },
    { "32:9", "32:9 Super Ultrawide", 32, 9, 2048, 576 },
};

const jpt_render_preset_t jpt_render_presets[JPT_RENDER_PRESET_COUNT] = {
    { "original", "Original", 0, 0, 0 },
    { "720p", "720p", 1280, 720, 1720 },
    { "1080p", "1080p", 1920, 1080, 2560 },
    { "1440p", "1440p", 2560, 1440, 3440 },
    { "4k", "4K", 3840, 2160, 5120 },
    { "native", "Native", 0, 0, 0 },
};

int jpt_aspect_index(const char* key) {
    for (int i = 0; key && i < JPT_ASPECT_COUNT; i++)
        if (!strcmp(key, jpt_aspects[i].key)) return i;
    return 0;
}

jpt_size_t jpt_window_size_of(int height, int aspect) {
    const jpt_aspect_t* a = &jpt_aspects[aspect >= 0 && aspect < JPT_ASPECT_COUNT ? aspect : 0];
    jpt_size_t s;
    s.width = (int)(((long long)height * a->num * 2 + a->den) / (2LL * a->den));
    s.height = height;
    return s;
}

void jpt_window_sizes_for(int aspect, jpt_size_t out[JPT_WINDOW_HEIGHT_COUNT]) {
    static const int heights[JPT_WINDOW_HEIGHT_COUNT] = { 720, 900, 1080, 1440, 2160 };
    for (int i = 0; i < JPT_WINDOW_HEIGHT_COUNT; i++) out[i] = jpt_window_size_of(heights[i], aspect);
}

int jpt_render_preset_index(const char* key) {
    for (int i = 0; key && i < JPT_RENDER_PRESET_COUNT; i++)
        if (!_stricmp(key, jpt_render_presets[i].key)) return i;
    return -1;
}

static int even(double v) {
    int n = (int)(v + 0.5);
    return n & 1 ? n + 1 : n;
}

static jpt_size_t clamp_size(jpt_size_t s) {
    if (s.width > MAX_TARGET) {
        s.height = even((double)s.height * MAX_TARGET / s.width);
        s.width = MAX_TARGET;
    }
    if (s.height > MAX_TARGET) {
        s.width = even((double)s.width * MAX_TARGET / s.height);
        s.height = MAX_TARGET;
    }
    return s;
}

static jpt_size_t contain(int box_w, int box_h, int num, int den) {
    jpt_size_t s;
    if ((long long)box_w * den >= (long long)box_h * num) {
        s.height = box_h;
        s.width = even((double)box_h * num / den);
        if (s.width > box_w) s.width = box_w & ~1;
    } else {
        s.width = box_w;
        s.height = even((double)box_w * den / num);
        if (s.height > box_h) s.height = box_h & ~1;
    }
    return s;
}

jpt_size_t jpt_render_box(int preset, int aspect, int monitor_w, int monitor_h) {
    jpt_size_t s = { 0, 0 };
    const jpt_aspect_t* a;
    if (aspect < 0 || aspect >= JPT_ASPECT_COUNT) aspect = 0;
    a = &jpt_aspects[aspect];
    if (preset == JPT_RENDER_NATIVE) {
        if (monitor_w <= 0 || monitor_h <= 0) return s;
        return clamp_size(contain(monitor_w, monitor_h, a->num, a->den));
    }
    if (preset <= JPT_RENDER_ORIGINAL || preset >= JPT_RENDER_PRESET_COUNT) return s;
    if (aspect == JPT_ASPECT_21_9) {
        s.width = jpt_render_presets[preset].ultrawide_width;
        s.height = jpt_render_presets[preset].height;
    } else if ((long long)a->num * 9 >= (long long)a->den * 16) {
        s.height = jpt_render_presets[preset].height;
        s.width = even((double)s.height * a->num / a->den);
    } else {
        s.width = jpt_render_presets[preset].width;
        s.height = even((double)s.width * a->den / a->num);
    }
    return clamp_size(s);
}

jpt_size_t jpt_render_target(jpt_size_t box, int guest_w, int guest_h) {
    jpt_size_t s = { 0, 0 };
    double shape;
    if (box.width <= 0 || box.height <= 0 || guest_w <= 0 || guest_h <= 0) return s;
    shape = ((double)box.width / box.height) / ((double)guest_w / guest_h);
    if (shape > 0.98 && shape < 1.02) return box;
    return contain(box.width, box.height, guest_w, guest_h);
}

jpt_size_t jpt_gameplay_mode(jpt_size_t box, int aspect, int hardware) {
    const jpt_aspect_t* a = &jpt_aspects[aspect >= 0 && aspect < JPT_ASPECT_COUNT ? aspect : 0];
    jpt_size_t s = { a->compat_w, a->compat_h };
    long long pixels = (long long)box.width * box.height;
    double f;
    if (!hardware || box.width < 320 || box.height < 240) return s;
    if (pixels <= JPT_GAMEPLAY_MAX_PIXELS) return box;
    f = sqrt((double)JPT_GAMEPLAY_MAX_PIXELS / (double)pixels);
    s.width = (int)(box.width * f) & ~7;
    s.height = (int)(box.height * f) & ~7;
    return s;
}

jpt_size_t jpt_title_size(jpt_size_t box, jpt_size_t gameplay, int hardware) {
    return hardware && box.width > 0 && box.height > 0 ? box : gameplay;
}

unsigned long long jpt_gameplay_host_bytes(jpt_size_t mode) {
    return (unsigned long long)mode.width * (unsigned long long)mode.height * (2 + 2 + 4 + 2 + 4);
}

int jpt_ui_text_height(int game_height, int screen_h) {
    if (screen_h <= 600 || game_height <= 0) return game_height;
    return (int)(((long long)game_height * screen_h + 300) / 600);
}

jpt_ui_canvas_t jpt_ui_canvas(int frame_w, int frame_h) {
    jpt_ui_canvas_t c = { { 0, 0, 0, 0 }, 1.0 };
    double sx, sy;
    int w, h;
    if (frame_w <= 0 || frame_h <= 0) return c;
    sx = (double)frame_w / JPT_UI_CANVAS_W;
    sy = (double)frame_h / JPT_UI_CANVAS_H;
    c.scale = sx < sy ? sx : sy;
    w = (int)(JPT_UI_CANVAS_W * c.scale + 0.5);
    h = (int)(JPT_UI_CANVAS_H * c.scale + 0.5);
    if (w > frame_w) w = frame_w;
    if (h > frame_h) h = frame_h;
    c.rect.left = (frame_w - w) / 2;
    c.rect.top = (frame_h - h) / 2;
    c.rect.right = c.rect.left + w;
    c.rect.bottom = c.rect.top + h;
    return c;
}

int jpt_ui_to_canvas(const jpt_ui_canvas_t* canvas, int x, int y, int* canvas_x, int* canvas_y) {
    long long w = canvas->rect.right - canvas->rect.left, h = canvas->rect.bottom - canvas->rect.top;
    long long cx, cy;
    int inside;
    if (w <= 0 || h <= 0) return 0;
    inside = x >= canvas->rect.left && x < canvas->rect.right && y >= canvas->rect.top && y < canvas->rect.bottom;
    cx = (((long long)(x - canvas->rect.left) * 2 + 1) * JPT_UI_CANVAS_W) / (2 * w);
    cy = (((long long)(y - canvas->rect.top) * 2 + 1) * JPT_UI_CANVAS_H) / (2 * h);
    *canvas_x = (int)(cx < 0 ? 0 : cx >= JPT_UI_CANVAS_W ? JPT_UI_CANVAS_W - 1 : cx);
    *canvas_y = (int)(cy < 0 ? 0 : cy >= JPT_UI_CANVAS_H ? JPT_UI_CANVAS_H - 1 : cy);
    return inside;
}

void jpt_ui_to_frame(const jpt_ui_canvas_t* canvas, int canvas_x, int canvas_y, int* x, int* y) {
    long long w = canvas->rect.right - canvas->rect.left, h = canvas->rect.bottom - canvas->rect.top;
    *x = canvas->rect.left + (int)((((long long)canvas_x * 2 + 1) * w) / (2 * JPT_UI_CANVAS_W));
    *y = canvas->rect.top + (int)((((long long)canvas_y * 2 + 1) * h) / (2 * JPT_UI_CANVAS_H));
}

jpt_rect_t jpt_ui_rect_to_frame(const jpt_ui_canvas_t* canvas, jpt_rect_t r) {
    long long w = canvas->rect.right - canvas->rect.left, h = canvas->rect.bottom - canvas->rect.top;
    jpt_rect_t out;
    out.left = canvas->rect.left + (int)(((long long)r.left * w) / JPT_UI_CANVAS_W);
    out.top = canvas->rect.top + (int)(((long long)r.top * h) / JPT_UI_CANVAS_H);
    out.right = canvas->rect.left + (int)(((long long)r.right * w + JPT_UI_CANVAS_W - 1) / JPT_UI_CANVAS_W);
    out.bottom = canvas->rect.top + (int)(((long long)r.bottom * h + JPT_UI_CANVAS_H - 1) / JPT_UI_CANVAS_H);
    return out;
}

void jpt_ui_canvas_ndc(const jpt_ui_canvas_t* canvas, int frame_w, int frame_h, float out[4]) {
    out[0] = (float)canvas->rect.left / (float)frame_w * 2.0f - 1.0f;
    out[1] = 1.0f - (float)canvas->rect.top / (float)frame_h * 2.0f;
    out[2] = (float)canvas->rect.right / (float)frame_w * 2.0f - 1.0f;
    out[3] = 1.0f - (float)canvas->rect.bottom / (float)frame_h * 2.0f;
}

double jpt_hor_plus_scale(int guest_w, int guest_h) {
    if (guest_w <= 0 || guest_h <= 0) return 1.0;
    return ((double)guest_w / guest_h) / (4.0 / 3.0);
}

jpt_rect_t jpt_present_rect(int client_w, int client_h, int content_w, int content_h, int stretch) {
    jpt_rect_t r = { 0, 0, client_w, client_h };
    long long vw = client_w, vh = client_h;
    if (stretch || client_w <= 0 || client_h <= 0 || content_w <= 0 || content_h <= 0) return r;
    vh = ((long long)client_w * content_h + content_w / 2) / content_w;
    if (vh > client_h) {
        vh = client_h;
        vw = ((long long)client_h * content_w + content_h / 2) / content_h;
    }
    if (vh >= client_h - 1) vh = client_h;
    if (vw >= client_w - 1) vw = client_w;
    r.left = (int)((client_w - vw) / 2);
    r.top = (int)((client_h - vh) / 2);
    r.right = r.left + (int)vw;
    r.bottom = r.top + (int)vh;
    return r;
}

void jpt_presentation_init(jpt_presentation_t* p, int stretch) {
    memset(p, 0, sizeof *p);
    p->stretch = stretch != 0;
}

static int presentation_relayout(jpt_presentation_t* p) {
    jpt_rect_t view = jpt_present_rect(p->host.width, p->host.height, p->guest.width, p->guest.height, p->stretch);
    int changed = memcmp(&view, &p->view, sizeof view) != 0;
    p->view = view;
    return changed;
}

int jpt_presentation_set_host(jpt_presentation_t* p, int client_w, int client_h) {
    if (client_w <= 0 || client_h <= 0) return 0;
    p->host.width = client_w;
    p->host.height = client_h;
    return presentation_relayout(p);
}

int jpt_presentation_set_guest(jpt_presentation_t* p, int guest_w, int guest_h) {
    if (guest_w <= 0 || guest_h <= 0) return 0;
    p->guest.width = guest_w;
    p->guest.height = guest_h;
    return presentation_relayout(p);
}

int jpt_presentation_request_guest(jpt_presentation_t* p, int guest_w, int guest_h, unsigned generation) {
    if (guest_w <= 0 || guest_h <= 0) return 0;
    if (p->guest.width <= 0) {
        p->generation = generation;
        p->has_pending = 0;
        jpt_presentation_set_guest(p, guest_w, guest_h);
        return 1;
    }
    if (p->guest.width == guest_w && p->guest.height == guest_h) {
        p->has_pending = 0;
        p->generation = generation;
        return 0;
    }
    p->has_pending = 1;
    p->pending_guest.width = guest_w;
    p->pending_guest.height = guest_h;
    p->pending_generation = generation;
    return 0;
}

int jpt_presentation_commit(jpt_presentation_t* p, unsigned generation) {
    if (!p->has_pending || p->pending_generation != generation) return 0;
    p->has_pending = 0;
    p->generation = generation;
    jpt_presentation_set_guest(p, p->pending_guest.width, p->pending_guest.height);
    return 1;
}

jpt_size_t jpt_auto_client(jpt_size_t client, jpt_size_t guest, int frame_w, int frame_h, int work_w, int work_h) {
    jpt_size_t out = client;
    if (client.width <= 0 || client.height <= 0 || guest.width <= 0 || guest.height <= 0) return client;
    out.height = (int)(((long long)client.width * guest.height + guest.width / 2) / guest.width);
    if (out.height < 1) out.height = 1;
    if (out.height == client.height) return client;
    return jpt_fit_window(out, frame_w, frame_h, work_w, work_h);
}

jpt_commit_t jpt_presentation_commit_frame(jpt_presentation_t* p, unsigned generation, int follow_guest, int frame_w,
                                           int frame_h, int work_w, int work_h) {
    jpt_commit_t result = { 0, 0, { 0, 0 } };
    if (!p->has_pending || p->pending_generation != generation) return result;
    if (follow_guest) {
        jpt_size_t target = jpt_auto_client(p->host, p->pending_guest, frame_w, frame_h, work_w, work_h);
        if (target.width != p->host.width || target.height != p->host.height) {
            result.resize = 1;
            result.client = target;
            p->host = target;
        }
    }
    result.committed = jpt_presentation_commit(p, generation);
    return result;
}

jpt_rect_t jpt_presentation_next_view(const jpt_presentation_t* p) {
    jpt_presentation_t next = *p;
    if (next.has_pending) jpt_presentation_commit(&next, next.pending_generation);
    return next.view;
}

int jpt_presentation_to_guest(const jpt_presentation_t* p, int client_x, int client_y, int* guest_x, int* guest_y) {
    long long view_w = (long long)p->view.right - p->view.left, view_h = (long long)p->view.bottom - p->view.top;
    long long nx, ny, x, y;
    if (view_w <= 0 || view_h <= 0 || p->guest.width <= 0 || p->guest.height <= 0) return 0;
    nx = ((long long)client_x - p->view.left) * p->guest.width;
    ny = ((long long)client_y - p->view.top) * p->guest.height;
    x = nx / view_w - ((nx % view_w != 0 && nx < 0) ? 1 : 0);
    y = ny / view_h - ((ny % view_h != 0 && ny < 0) ? 1 : 0);
    *guest_x = (int)x;
    *guest_y = (int)y;
    return x >= 0 && y >= 0 && x < p->guest.width && y < p->guest.height;
}

int jpt_ui_canvas_accepts_press(const jpt_presentation_t* p, int client_x, int client_y) {
    jpt_ui_canvas_t canvas;
    int x, y;
    if (!p || !jpt_presentation_to_guest(p, client_x, client_y, &x, &y)) return 0;
    canvas = jpt_ui_canvas(p->guest.width, p->guest.height);
    return x >= canvas.rect.left && x < canvas.rect.right && y >= canvas.rect.top && y < canvas.rect.bottom;
}

jpt_size_t jpt_client_size_for_dpi(jpt_size_t content, unsigned dpi) {
    jpt_size_t out = { 0, 0 };
    long long w = content.width, h = content.height, at = dpi ? (long long)dpi : 96;
    if (w <= 0 || h <= 0) return out;
    out.width = (int)((w * at + 48) / 96);
    out.height = (int)((h * at + 48) / 96);
    return out;
}

int jpt_raster_565_valid(uint32_t width, uint32_t height, uint32_t bpp, uint32_t pitch, uint32_t most_side) {
    if (bpp != 16u || !width || !height) return 0;
    if (width > most_side || height > most_side || pitch < width || pitch > most_side) return 0;
    /* Both factors are at most 16384, so (pitch * (height - 1) + width) * 2 stays below 2^32. */
    return 1;
}

unsigned jpt_present_retry_delay_ms(unsigned attempts) {
    unsigned shift = attempts > 5u ? 4u : attempts ? attempts - 1u : 0u;
    unsigned long long delay = (unsigned long long)JPT_PRESENT_RETRY_MIN_MS << shift;
    return delay > JPT_PRESENT_RETRY_MAX_MS ? JPT_PRESENT_RETRY_MAX_MS : (unsigned)delay;
}

int jpt_present_retry_due(const jpt_present_failure_t* f, unsigned long long window, int width, int height,
                          unsigned generation, unsigned long long now_ms) {
    if (!f || !f->window) return 1;
    if (f->window != window || f->width != width || f->height != height || f->generation != generation) return 1;
    return now_ms - f->last_ms >= (unsigned long long)jpt_present_retry_delay_ms(f->attempts);
}

void jpt_present_failed(jpt_present_failure_t* f, unsigned long long window, int width, int height, unsigned generation,
                        unsigned long long now_ms) {
    if (!f) return;
    f->window = window;
    f->width = width;
    f->height = height;
    f->generation = generation;
    f->attempts = f->attempts < 32u ? f->attempts + 1u : f->attempts;
    f->last_ms = now_ms;
}

void jpt_present_succeeded(jpt_present_failure_t* f) {
    if (f) memset(f, 0, sizeof *f);
}

int jpt_present_hold_step(jpt_present_hold_t* h, int rule_holds, int in_ui_frame, unsigned long long now_ms) {
    if (!h) return 0;
    h->released_now = 0;
    if (in_ui_frame || !rule_holds) {
        h->held = 0;
        h->released = 0;
        return 0;
    }
    if (h->released) return 0;
    if (!h->held) h->since_ms = now_ms;
    if (h->held >= JPT_PRESENT_HOLD_MAX_PRESENTS && now_ms - h->since_ms >= JPT_PRESENT_HOLD_MAX_MS) {
        h->released = 1;
        h->released_now = 1;
        return 0;
    }
    h->held++;
    return 1;
}

jpt_size_t jpt_fit_window(jpt_size_t client, int frame_w, int frame_h, int work_w, int work_h) {
    long long fit_w = (long long)work_w - frame_w, fit_h = (long long)work_h - frame_h;
    if (client.width <= 0 || client.height <= 0 || fit_w <= 0 || fit_h <= 0) return client;
    if (client.width <= fit_w && client.height <= fit_h) return client;
    if (fit_w * client.height < fit_h * client.width) {
        client.height = (int)((fit_w * client.height + client.width / 2) / client.width);
        client.width = (int)fit_w;
    } else {
        client.width = (int)((fit_h * client.width + client.height / 2) / client.height);
        client.height = (int)fit_h;
    }
    return client;
}

int jpt_monitor_index(int setting, int count) {
    if (count <= 0 || setting < 1 || setting > count) return 0;
    return setting - 1;
}

unsigned jpt_msaa_pick(unsigned requested, unsigned supported_mask) {
    for (unsigned n = requested > 16 ? 16 : requested; n > 1; n--)
        if (supported_mask & (1u << n)) return n;
    return 1;
}

int jpt_parse_size(const char* text, int* width, int* height) {
    int w = 0, h = 0;
    char extra;
    if (!text || sscanf(text, "%dx%d%c", &w, &h, &extra) != 2) return 0;
    if (w < 320 || h < 240 || w > MAX_TARGET || h > MAX_TARGET) return 0;
    *width = w;
    *height = h;
    return 1;
}

void jpt_surface_init(jpt_surface_t* s) { memset(s, 0, sizeof *s); }

void jpt_surface_window_created(jpt_surface_t* s) {
    jpt_surface_init(s);
    s->window = 1;
}

void jpt_surface_target_created(jpt_surface_t* s) {
    if (!s->window || s->target) return;
    s->target = 1;
    s->presented = 0;
}

void jpt_surface_target_lost(jpt_surface_t* s) {
    s->target = 0;
    s->presented = 0;
}

void jpt_surface_frame_presented(jpt_surface_t* s) {
    if (s->window && s->target) s->presented = 1;
}

int jpt_surface_paints_black(const jpt_surface_t* s) { return s->window && !s->presented; }

jpt_surface_source_t jpt_surface_shown(const jpt_surface_t* s, int frame_ready, int frame_held) {
    int fresh = frame_ready && !frame_held && s->window && s->target;
    if (fresh) return JPT_SURFACE_NEW_FRAME;
    return s->presented ? JPT_SURFACE_LAST_FRAME : JPT_SURFACE_BLACK;
}

jpt_size_t jpt_display_box(int preset, int custom_w, int custom_h, int aspect, int monitor_w, int monitor_h) {
    jpt_size_t box = { 0, 0 };
    if (preset < 0) {
        box.width = custom_w;
        box.height = custom_h;
        return box;
    }
    return jpt_render_box(preset, aspect, monitor_w, monitor_h);
}

jpt_display_plan_t jpt_display_plan(jpt_size_t box, int aspect, int native_gameplay) {
    jpt_display_plan_t plan;
    plan.box = box;
    plan.software = jpt_gameplay_mode(box, aspect, 0);
    plan.gameplay = native_gameplay ? jpt_gameplay_mode(box, aspect, 1) : plan.software;
    plan.target = box.width > 0 && box.height > 0 ? jpt_render_target(box, plan.gameplay.width, plan.gameplay.height) : plan.gameplay;
    return plan;
}

static const jpt_size_t k_base_modes[] = {
    { 320, 240 }, { 400, 300 }, { 512, 384 }, { 640, 480 }, { 800, 600 }, { 1024, 768 },
    { 1152, 864 }, { 1280, 960 }, { 1280, 1024 }, { 1600, 1200 },
};

static int same_size(jpt_size_t a, int w, int h) { return a.width > 0 && a.width == w && a.height == h; }

static int fits_screen(jpt_size_t s, int screen_w, int screen_h) {
    return (screen_w <= 0 || s.width <= screen_w) && (screen_h <= 0 || s.height <= screen_h);
}

int jpt_display_modes(jpt_size_t hardware, jpt_size_t software, int screen_w, int screen_h, jpt_size_t* out, int cap) {
    int n = 0;
    const int one_mode = software.width == hardware.width && software.height == hardware.height;
    for (size_t i = 0; i < sizeof k_base_modes / sizeof k_base_modes[0] && n < cap; i++) {
        const jpt_size_t m = k_base_modes[i];
        if (fits_screen(m, screen_w, screen_h) && !same_size(hardware, m.width, m.height) &&
            !(!one_mode && same_size(software, m.width, m.height)))
            out[n++] = m;
    }
    if (hardware.width > 0 && n < cap) out[n++] = hardware;
    if (!one_mode && software.width > 0 && n < cap) out[n++] = software;
    return n;
}

int jpt_display_mode_listed(jpt_size_t hardware, jpt_size_t software, int screen_w, int screen_h, int width, int height) {
    if (same_size(hardware, width, height) || same_size(software, width, height)) return 1;
    for (size_t i = 0; i < sizeof k_base_modes / sizeof k_base_modes[0]; i++)
        if (same_size(k_base_modes[i], width, height)) return fits_screen(k_base_modes[i], screen_w, screen_h);
    return 0;
}

int jpt_surface_source_allowed(jpt_surface_source_t source) {
    return source == JPT_SURFACE_BLACK || source == JPT_SURFACE_LAST_FRAME || source == JPT_SURFACE_NEW_FRAME;
}
