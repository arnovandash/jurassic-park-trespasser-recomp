#include "linux_screen.h"
#include "debug_menu.h"

#include <stdio.h>
#include <string.h>

#include "jpt_config.h"
#include "jpt_display.h"
#include "jpt_sync.h"
#include "linux_crash.h"
#include "linux_d3d.h"
#include "linux_display.h"
#include "linux_frontend.h"
#include "linux_log.h"
#include "linux_overlay.h"
#include "linux_quick.h"
#include "linux_settings.h"
#include "linux_spine.h"
#include "linux_video_subtitles.h"
#include "linux_vulkan.h"
#include "window_title.h"
#include "frame_metrics.h"
#include "guest_abi.h"
#include "perf_sections.h"
#include "text_layer.h"
#include "video_hd_platform.h"

#define DEFAULT_W 640
#define DEFAULT_H 480
#define DEFAULT_BPP 16

static lx_display_mode_t s_mode = { DEFAULT_W, DEFAULT_H, DEFAULT_BPP };
static jpt_presentation_t s_pres;
static int s_pres_ready, s_open;
static unsigned s_frames, s_frame_limit, s_generation;
static lx_frame_hook_fn s_hook;
static void* s_hook_user;
static char s_title[160];
static int s_ui_canvas;
static lx_view_t s_layer_view; /* where the host's overlay layer of the last frame was shown, in client pixels */
static int s_layer_guest_w, s_layer_guest_h;
static int (*s_present_hold)(void);

static void ensure_presentation(void) {
    if (s_pres_ready) return;
    jpt_presentation_init(&s_pres, 0);
    s_pres_ready = 1;
}

void lx_screen_reset(void) {
    s_mode.width = DEFAULT_W;
    s_mode.height = DEFAULT_H;
    s_mode.bpp = DEFAULT_BPP;
    s_pres_ready = 0;
    s_open = 0;
    s_frames = s_frame_limit = s_generation = 0;
    s_hook = NULL, s_hook_user = NULL;
    s_ui_canvas = 0;
    memset(&s_layer_view, 0, sizeof s_layer_view);
    s_layer_guest_w = s_layer_guest_h = 0;
}

void lx_screen_set_ui_canvas(int on) { s_ui_canvas = on != 0; }
void lx_screen_set_present_hold(int (*held)(void)) { s_present_hold = held; }
int lx_screen_present_held(void) { return s_present_hold && s_present_hold(); }

lx_display_mode_t lx_screen_mode(void) { return s_mode; }

void lx_screen_set_mode(int width, int height, int bpp) {
    if (width <= 0 || height <= 0) return;
    s_mode.width = width;
    s_mode.height = height;
    s_mode.bpp = bpp;
    ensure_presentation();
    s_generation++;
    jpt_presentation_request_guest(&s_pres, width, height, s_generation);
    lx_log("Linux DDRAW", "display mode %dx%dx%d (generation %u)", width, height, bpp, s_generation);
}

/* The x86 host's title: product, architecture and renderer, then the render size and frame rate the settings ask for. */
static void refresh_title(void) {
    const jpt_config_t* cfg = lx_settings_current();
    const int chosen = lx_vk_decision()->chosen;
    title_content_t content;
    char base[96], text[sizeof s_title];
    memset(&content, 0, sizeof content);
    snprintf(base, sizeof base, "Jurassic Park: Trespasser Recompiled | x64 | %s",
             chosen == JPT_RENDERER_D3D11 ? "D3D11" : chosen == JPT_RENDERER_VULKAN ? "Vulkan" : "Software");
    content.base = base;
    if (cfg->show_resolution_title) {
        int window_w = 0, window_h = 0;
        lx_screen_window_client(&window_w, &window_h);
        const jpt_size_t size = jpt_title_size(lx_display_box(cfg, window_w, window_h), lx_display_gameplay_mode(), lx_d3d_hardware());
        content.show_resolution = 1;
        content.width = size.width, content.height = size.height;
    }
    content.show_fps = cfg->show_fps;
    content.fps_ready = lx_overlay_fps(&content.fps);
    title_compose(&content, text, sizeof text);
    if (!strcmp(text, s_title)) return;
    memcpy(s_title, text, sizeof s_title);
    lx_window_backend()->set_title(lx_window_backend(), s_title);
}

int lx_screen_window_open(const char* title, int client_w, int client_h) {
    lx_window_desc_t d;
    if (s_open) return 1;
    d.title = title ? title : "";
    d.client_w = client_w;
    d.client_h = client_h;
    d.resizable = 1;
    d.fullscreen = 0;
    d.monitor = 0;
    d.auto_size = 1;
    if (lx_window_backend()->name && !strcmp(lx_window_backend()->name, "SDL3")) {
        const jpt_config_t* settings = lx_settings_current();
        if (settings->window_w > 0 && settings->window_h > 0) {
            d.client_w = client_w = settings->window_w, d.client_h = client_h = settings->window_h;
            d.auto_size = 0;
        }
        d.fullscreen = settings->borderless;
        d.monitor = settings->monitor;
    }
    if (!lx_window_backend()->open(lx_window_backend(), &d)) return 0;
    ensure_presentation();
    jpt_presentation_set_host(&s_pres, client_w, client_h);
    jpt_presentation_set_guest(&s_pres, s_mode.width, s_mode.height);
    s_open = 1;
    s_title[0] = 0;
    refresh_title();
    lx_log("Linux presentation", "%s window %dx%d for a %dx%d screen", lx_window_backend()->name, client_w, client_h, s_mode.width,
           s_mode.height);
    return 1;
}

int lx_screen_window_is_open(void) { return s_open; }

void lx_screen_window_close(void) {
    if (!s_open) return;
    lx_window_backend()->close(lx_window_backend());
    s_open = 0;
}

void lx_screen_set_visible(int visible) {
    if (s_open) lx_window_backend()->set_visible(lx_window_backend(), visible);
}

void lx_screen_window_client(int* w, int* h) {
    if (s_open) lx_window_backend()->client_size(lx_window_backend(), w, h);
    else *w = s_mode.width, *h = s_mode.height;
}

/* A Window size the player chose is a size the guest's own resizing never changes (Window size Auto follows the guest). */
static int fixed_window_size(void) {
    const jpt_config_t* settings = lx_settings_current();
    return lx_window_backend()->name && !strcmp(lx_window_backend()->name, "SDL3") && settings->window_w > 0 && settings->window_h > 0;
}

static int stretched_window(void) {
    return lx_window_backend()->name && !strcmp(lx_window_backend()->name, "SDL3") && lx_settings_current()->stretch;
}

void lx_screen_set_client_size(int w, int h) {
    if (!s_open || w <= 0 || h <= 0 || fixed_window_size() || stretched_window()) return;
    lx_window_backend()->set_client_size(lx_window_backend(), w, h);
    ensure_presentation();
    jpt_presentation_set_host(&s_pres, w, h);
}

static int gameplay_frame(void) {
    guest_ui_view_t v;
    return guest_ui_probe(&v) && v.ui == GUEST_UI_GAMEPLAY;
}

/* The host's overlays at the size the picture is shown at in the window, not at the guest's: the HUD, the menus and the game's
 * text over them stay as sharp as the Windows host draws them. */
static const uint8_t* host_layer(int width, int height, int scene, int* layer_w, int* layer_h) {
    lx_window_backend_t* b = lx_window_backend();
    float scene_view[4];
    int window_w = 0, window_h = 0;
    lx_view_t v;
    lx_screen_window_client(&window_w, &window_h);
    v = b->view ? b->view(b, width, height, scene) : lx_present_view(window_w, window_h, width, height, 0);
    *layer_w = *layer_h = 0;
    if (v.w <= 0 || v.h <= 0) return NULL;
    s_layer_view = v;
    s_layer_guest_w = width, s_layer_guest_h = height;
    *layer_w = v.w, *layer_h = v.h;
    return lx_overlay_layer(v.w, v.h, b->display_scale ? b->display_scale(b) : 1.0f,
                            lx_d3d_scene_view(scene_view) ? scene_view : NULL, jpt_time_ms());
}

static void frame_presented(int width, int height, const char* kind) {
    tl_frame_end();
    refresh_title();
    fm_set_detail(lx_overlay_performance_on() || host_perf_logging());
    fm_frame_presented(perf_section_ms(0, perf_section_begin()), gameplay_frame());
    if (++s_frames == 1) lx_log("Linux presentation", "first frame %dx%d %s presented", width, height, kind);
    if (lx_quick_pending()) lx_quick_pump(lx_quick_guest_ops());
    if (s_hook) {
        lx_crash_present_stage(LX_PRESENT_FRAME_HOOK);
        s_hook(s_frames, s_hook_user);
    }
    lx_crash_present_stage(LX_PRESENT_END);
    if (s_frame_limit && s_frames >= s_frame_limit) lx_abort(LX_STOP, s_frames, "frame presented");
}

void lx_screen_present_scene(int width, int height) {
    lx_scene_frame_t f = { width, height, NULL, 0, 0 };
    int window_w = 0, window_h = 0;
    if (!s_open || !lx_window_backend()->present_scene) return;
    ensure_presentation();
    lx_screen_window_client(&window_w, &window_h);
    lx_frontend_frame(width, height, window_w, window_h);
    lx_frontend_frame_done();
    lx_overlay_frame_presented(jpt_time_ms());
    video_hd_main_presented();
    f.overlay = host_layer(width, height, 1, &f.overlay_w, &f.overlay_h);
    if (width == s_mode.width && height == s_mode.height) jpt_presentation_commit(&s_pres, s_generation);
    lx_crash_present_stage(LX_PRESENT_BEGIN);
    lx_window_backend()->present_scene(lx_window_backend(), &f);
    frame_presented(width, height, "Direct3D scene");
}

void lx_screen_present(const lx_frame_t* frame) {
    lx_frame_t f = *frame, composed;
    if (!s_open) return;
    ensure_presentation();
    if (frame->format == LX_PF_RGB565 && video_hd_present_frame((const uint8_t*)frame->pixels, frame->pitch, frame->width, frame->height, 1)) {
        if (frame->width == s_mode.width && frame->height == s_mode.height) jpt_presentation_commit(&s_pres, s_generation);
        lx_overlay_frame_presented(jpt_time_ms());
        frame_presented(frame->width, frame->height, "HD video");
        return;
    }
    {
        int window_w = 0, window_h = 0;
        lx_screen_window_client(&window_w, &window_h);
        if (lx_frontend_frame(frame->width, frame->height, window_w, window_h) && lx_frontend_compose(&f, &composed, window_w, window_h, 0))
            f = composed;
        else if (lx_vsub_compose(&f, &composed))
            f = composed;
        lx_frontend_frame_done();
    }
    lx_overlay_frame_presented(jpt_time_ms());
    video_hd_main_presented();
    f.overlay = host_layer(f.width, f.height, 0, &f.overlay_w, &f.overlay_h);
    f.generation = s_generation;
    if (frame->width == s_mode.width && frame->height == s_mode.height) jpt_presentation_commit(&s_pres, s_generation);
    lx_crash_present_stage(LX_PRESENT_BEGIN);
    lx_window_backend()->present(lx_window_backend(), &f);
    frame_presented(f.width, f.height, f.format == LX_PF_RGB565 ? "RGB565" : "XRGB8888");
}

unsigned lx_screen_frames(void) { return s_frames; }
void lx_screen_set_frame_limit(unsigned frames) { s_frame_limit = frames; }
void lx_screen_set_frame_hook(lx_frame_hook_fn fn, void* user) { s_hook = fn, s_hook_user = user; }

int lx_screen_client_to_guest(int cx, int cy, int* gx, int* gy) {
    int client_w = 0, client_h = 0;
    ensure_presentation();
    /* The window system resizes the window (maximise, tiling, F11) without telling the guest: the picture follows it, so must the mouse. */
    lx_screen_window_client(&client_w, &client_h);
    jpt_presentation_set_host(&s_pres, client_w, client_h);
    const int inside = jpt_presentation_to_guest(&s_pres, cx, cy, gx, gy);
    if (lx_screen_canvas_active()) {
        const jpt_ui_canvas_t canvas = jpt_ui_canvas(s_pres.guest.width, s_pres.guest.height);
        jpt_ui_to_canvas(&canvas, *gx, *gy, gx, gy);
    }
    return inside;
}

int lx_screen_canvas_active(void) {
    guest_ui_view_t v;
    return s_ui_canvas && guest_ui_probe(&v) && (v.ui == GUEST_UI_MENU || v.ui == GUEST_UI_DIALOG);
}

int lx_screen_press_accepted(int cx, int cy) { return !lx_screen_canvas_active() || jpt_ui_canvas_accepts_press(&s_pres, cx, cy); }

void lx_screen_client_to_overlay(int cx, int cy, int* ox, int* oy) {
    *ox = cx - s_layer_view.x, *oy = cy - s_layer_view.y;
}

void lx_screen_guest_to_overlay(int gx, int gy, int* ox, int* oy) {
    if (s_layer_view.w <= 0 || s_layer_guest_w <= 0 || s_layer_guest_h <= 0) {
        *ox = gx, *oy = gy;
        return;
    }
    *ox = (int)((long long)gx * s_layer_view.w / s_layer_guest_w);
    *oy = (int)((long long)gy * s_layer_view.h / s_layer_guest_h);
}
