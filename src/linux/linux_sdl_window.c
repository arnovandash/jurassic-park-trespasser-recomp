/* The SDL3 window backend: one window, one renderer, one streaming texture. The guest's RGB565 frame is uploaded unchanged and
 * the renderer places it where jpt_presentation says (letterboxed); SDL chooses the window system (X11 or Wayland). Only the
 * executable installs this backend; the headless suites never open it. */
#include <stdio.h>
#include <string.h>

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include "jpt_app_identity.h"
#include "jpt_monitors.h"
#include "jpt_port.h"
#include "jpt_window_fit.h"
#include "linux_log.h"
#include "linux_mouse.h"
#include "linux_crash.h"
#include "host_policy.h"
#include "linux_vulkan.h"
#include "linux_window.h"

typedef struct {
    SDL_Window* window;
    SDL_Renderer* renderer;
    SDL_Texture* texture;
    SDL_Texture* overlay;
    int overlay_w, overlay_h;
    int using_gpu;
    int tex_w, tex_h;
    lx_pixel_format_t tex_format;
    int fullscreen, out_w, out_h, guest_w, guest_h;
    int logged_w, logged_h, logged_pw, logged_ph;
    int mouse_grab, relative;
    uint64_t relative_since_ns;
    motion_counts_t counts;
    int video_up;
} sdl_state_t;

static sdl_state_t s;

static uint32_t vk_of(SDL_Scancode sc) {
    if (sc >= SDL_SCANCODE_A && sc <= SDL_SCANCODE_Z) return 'A' + (uint32_t)(sc - SDL_SCANCODE_A);
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) return '1' + (uint32_t)(sc - SDL_SCANCODE_1);
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F12) return 0x70 + (uint32_t)(sc - SDL_SCANCODE_F1);
    if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_9) return 0x61 + (uint32_t)(sc - SDL_SCANCODE_KP_1);
    switch (sc) {
    case SDL_SCANCODE_0: return '0';
    case SDL_SCANCODE_KP_0: return 0x60;
    case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return 0x0D;
    case SDL_SCANCODE_ESCAPE: return 0x1B;
    case SDL_SCANCODE_BACKSPACE: return 0x08;
    case SDL_SCANCODE_TAB: return 0x09;
    case SDL_SCANCODE_SPACE: return 0x20;
    case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return 0x10;
    case SDL_SCANCODE_LCTRL: return 0xA2;
    case SDL_SCANCODE_RCTRL: return 0xA3;
    case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return 0x12;
    case SDL_SCANCODE_CAPSLOCK: return 0x14;
    case SDL_SCANCODE_PAGEUP: return 0x21;
    case SDL_SCANCODE_PAGEDOWN: return 0x22;
    case SDL_SCANCODE_END: return 0x23;
    case SDL_SCANCODE_HOME: return 0x24;
    case SDL_SCANCODE_LEFT: return 0x25;
    case SDL_SCANCODE_UP: return 0x26;
    case SDL_SCANCODE_RIGHT: return 0x27;
    case SDL_SCANCODE_DOWN: return 0x28;
    case SDL_SCANCODE_INSERT: return 0x2D;
    case SDL_SCANCODE_DELETE: return 0x2E;
    case SDL_SCANCODE_KP_MULTIPLY: return 0x6A;
    case SDL_SCANCODE_KP_PLUS: return 0x6B;
    case SDL_SCANCODE_KP_MINUS: return 0x6D;
    case SDL_SCANCODE_KP_PERIOD: return 0x6E;
    case SDL_SCANCODE_KP_DIVIDE: return 0x6F;
    case SDL_SCANCODE_SEMICOLON: return 0xBA;
    case SDL_SCANCODE_EQUALS: return 0xBB;
    case SDL_SCANCODE_COMMA: return 0xBC;
    case SDL_SCANCODE_MINUS: return 0xBD;
    case SDL_SCANCODE_PERIOD: return 0xBE;
    case SDL_SCANCODE_SLASH: return 0xBF;
    case SDL_SCANCODE_GRAVE: return 0xC0;
    case SDL_SCANCODE_LEFTBRACKET: return 0xDB;
    case SDL_SCANCODE_BACKSLASH: return 0xDC;
    case SDL_SCANCODE_RIGHTBRACKET: return 0xDD;
    case SDL_SCANCODE_APOSTROPHE: return 0xDE;
    default: return 0;
    }
}

static void refresh_output(void) {
    if (s.using_gpu && s.window) {
        if (!SDL_GetWindowSizeInPixels(s.window, &s.out_w, &s.out_h)) s.out_w = s.out_h = 0;
        return;
    }
    if (s.renderer && !SDL_GetCurrentRenderOutputSize(s.renderer, &s.out_w, &s.out_h)) s.out_w = s.out_h = 0;
}

/* The player is told on screen, in SDL's own message box (no external tool), and on stderr; the log has the details. */
static void show_graphics_notice(void) {
    const char* notice = lx_vk_graphics_notice();
    const char* driver = SDL_GetCurrentVideoDriver();
    char text[640];
    if (!notice[0]) return;
    snprintf(text, sizeof text, "%s\n\nYour renderer setting was not changed. Details: %s", notice, lx_log_path());
    fprintf(stderr, "trespasser_recomp: %s\n", text);
    if (driver && strcmp(driver, "dummy") && strcmp(driver, "offscreen"))
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_WARNING, "Graphics", text, NULL);
}

/* The display the Monitor setting names (primary first, as in the launcher), the primary one when it names none. */
static SDL_DisplayID display_of(int monitor) {
    jpt_monitor_t m;
    if (monitor < 1 || !jpt_find_monitor(monitor, &m)) return SDL_GetPrimaryDisplay();
    return (SDL_DisplayID)(size_t)m.handle;
}

static SDL_Window* create_window(const lx_window_desc_t* d, SDL_WindowFlags flags, SDL_DisplayID display) {
    SDL_PropertiesID props;
    SDL_Window* window;
    props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, d->title);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, d->client_w);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, d->client_h);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_X_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(display));
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_Y_NUMBER, SDL_WINDOWPOS_CENTERED_DISPLAY(display));
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, (Sint64)flags);
    window = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    return window;
}

/* Concise record of every host window size and what changed it. */
static void log_host_size(const char* source) {
    int w = 0, h = 0, pw = 0, ph = 0;
    SDL_GetWindowSize(s.window, &w, &h);
    SDL_GetWindowSizeInPixels(s.window, &pw, &ph);
    if (w == s.logged_w && h == s.logged_h && pw == s.logged_pw && ph == s.logged_ph) return;
    s.logged_w = w, s.logged_h = h, s.logged_pw = pw, s.logged_ph = ph;
    lx_log("window", "host window %dx%d (drawable %dx%d%s): %s", w, h, pw, ph,
           SDL_GetWindowFlags(s.window) & SDL_WINDOW_FULLSCREEN ? ", fullscreen" : "", source);
}

/* As dragons-crown-pro-pc WindowSDL: sized and placed while hidden, so no frame ever appears at another size or place. */
static void place_window(const lx_window_desc_t* d, SDL_DisplayID display) {
    jpt_window_borders_t borders;
    jpt_window_fit_t fit;
    SDL_Rect usable;
    if (!display || !SDL_GetDisplayUsableBounds(display, &usable)) return;
    if (!SDL_GetWindowBordersSize(s.window, &borders.top, &borders.left, &borders.bottom, &borders.right))
        borders = jpt_estimated_borders(SDL_GetDisplayContentScale(display));
    fit = jpt_fit_window_to_area(d->client_w, d->client_h, borders, usable.x, usable.y, usable.w, usable.h);
    SDL_SetWindowSize(s.window, fit.width, fit.height);
    SDL_SetWindowPosition(s.window, fit.x, fit.y);
    lx_log("window", "requested %dx%d: client %dx%d at %d,%d, usable area %dx%d, title bar %d, display scale %.2f",
           d->client_w, d->client_h, fit.width, fit.height, fit.x, fit.y, usable.w, usable.h, borders.top,
           (double)SDL_GetDisplayContentScale(display));
}

/* Desktop fullscreen; leaving it, SDL restores the windowed size the window had before. */
static void apply_display_mode(int borderless) {
    if (borderless && !SDL_SetWindowFullscreenMode(s.window, NULL)) lx_log("window", "desktop fullscreen mode: %s", SDL_GetError());
    if (!SDL_SetWindowFullscreen(s.window, borderless != 0)) lx_log("window", "display mode: %s", SDL_GetError());
    SDL_SyncWindow(s.window);
}

static int video_start(void) {
    if (s.video_up) return 1;
    jpt_app_identity_apply(NULL);
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        lx_log("Linux presentation", "SDL3 video: %s", SDL_GetError());
        return 0;
    }
    s.video_up = 1;
    return 1;
}

static int sdl_monitor_size(lx_window_backend_t* b, int setting, int* width, int* height) {
    jpt_monitor_t m;
    (void)b;
    if (!video_start() || !jpt_find_monitor(setting, &m)) return 0;
    *width = m.bounds.right - m.bounds.left;
    *height = m.bounds.bottom - m.bounds.top;
    return *width > 0 && *height > 0;
}

static int sdl_open(lx_window_backend_t* b, const lx_window_desc_t* d) {
    SDL_WindowFlags flags = SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    int want_gpu = lx_vk_active();
    int want_vk = want_gpu && lx_vk_uses_vulkan();
    SDL_DisplayID display;
    (void)b;
    if (!video_start()) return 0;
    if (d->resizable) flags |= SDL_WINDOW_RESIZABLE;
    if (want_vk) {
#ifdef __APPLE__
        if (!SDL_Vulkan_LoadLibrary(NULL)) {
            if (!SDL_Vulkan_LoadLibrary("/opt/homebrew/lib/libvulkan.1.dylib") &&
                !SDL_Vulkan_LoadLibrary("/usr/local/lib/libvulkan.1.dylib")) {
                SDL_Vulkan_LoadLibrary("/opt/homebrew/lib/libMoltenVK.dylib");
            }
        }
#endif
        flags |= SDL_WINDOW_VULKAN;
    }
    display = display_of(d->monitor);
    if (d->monitor > 0) lx_log("Linux presentation", "Monitor %d: %s", d->monitor, display ? "found" : "not found, the window system chooses");
    s.window = create_window(d, flags, display);
    if (!s.window && want_vk) {
        lx_log("Linux presentation", "SDL3 Vulkan window failed (%s); retrying Software window", SDL_GetError());
        lx_vk_window_failed(SDL_GetError());
        want_gpu = want_vk = 0;
        flags &= ~SDL_WINDOW_VULKAN;
        s.window = create_window(d, flags, display);
    }
    if (!s.window) {
        lx_log("Linux presentation", "SDL3 window: %s", SDL_GetError());
        return 0;
    }
    place_window(d, display);
    apply_display_mode(d->fullscreen);
    s.logged_w = s.logged_h = s.logged_pw = s.logged_ph = 0;
    log_host_size(d->fullscreen ? "created, borderless fullscreen" : "created, windowed");
    s.using_gpu = 0;
    if (want_gpu) {
        int pw = d->client_w, ph = d->client_h;
        SDL_GetWindowSizeInPixels(s.window, &pw, &ph);
        if (pw <= 0 || ph <= 0) pw = d->client_w, ph = d->client_h;
        if (lx_vk_attach_window(s.window, (uint32_t)pw, (uint32_t)ph, d->fullscreen)) {
            s.using_gpu = 1;
        }
    }
    if (!s.using_gpu) {
        s.renderer = SDL_CreateRenderer(s.window, NULL);
        if (!s.renderer) {
            lx_log("Linux presentation", "SDL3 renderer: %s", SDL_GetError());
            SDL_DestroyWindow(s.window);
            s.window = NULL;
            return 0;
        }
        SDL_SetRenderVSync(s.renderer, 1);
    }
    jpt_app_icon_apply(s.window);
    show_graphics_notice();
    SDL_StartTextInput(s.window);
    s.fullscreen = d->fullscreen;
    refresh_output();
    lx_log("Linux presentation", "SDL3 window %dx%d, renderer %s, video driver %s, gamescope %s", d->client_w, d->client_h,
           s.using_gpu ? (want_vk ? "Vulkan" : "Direct3D 11") : SDL_GetRendererName(s.renderer), SDL_GetCurrentVideoDriver(),
           jpt_port_in_gamescope() ? "yes" : "no");
    return 1;
}

static void sdl_close(lx_window_backend_t* b) {
    (void)b;
    if (s.using_gpu) {
        lx_vk_shutdown();
        s.using_gpu = 0;
    }
    if (s.texture) SDL_DestroyTexture(s.texture);
    if (s.overlay) SDL_DestroyTexture(s.overlay);
    if (s.renderer) SDL_DestroyRenderer(s.renderer);
    if (s.window) SDL_DestroyWindow(s.window);
    s.texture = NULL, s.overlay = NULL, s.renderer = NULL, s.window = NULL;
    s.overlay_w = s.overlay_h = 0;
    s.relative = 0;
    s.tex_w = s.tex_h = 0;
}

static void sdl_set_title(lx_window_backend_t* b, const char* title) {
    (void)b;
    if (s.window) SDL_SetWindowTitle(s.window, title);
}

static void sdl_client_size(lx_window_backend_t* b, int* w, int* h) {
    (void)b;
    if (s.window) SDL_GetWindowSizeInPixels(s.window, w, h);
    else *w = *h = 0;
}

static void sdl_set_visible(lx_window_backend_t* b, int visible) {
    (void)b;
    if (!s.window) return;
    if (!visible) {
        SDL_HideWindow(s.window);
        return;
    }
    SDL_ShowWindow(s.window);
    SDL_SyncWindow(s.window);
    log_host_size("shown");
    refresh_output();
    if (s.using_gpu && s.out_w > 0 && s.out_h > 0) lx_vk_on_resize((uint32_t)s.out_w, (uint32_t)s.out_h);
}

static void to_client(float x, float y, int* cx, int* cy) {
    int ww = 0, wh = 0;
    SDL_GetWindowSize(s.window, &ww, &wh);
    refresh_output();
    *cx = ww > 0 ? (int)(x * (float)s.out_w / (float)ww) : (int)x;
    *cy = wh > 0 ? (int)(y * (float)s.out_h / (float)wh) : (int)y;
}

int lx_sdl_relative(void) { return s.relative; }

int lx_sdl_fullscreen(void) { return s.window && (SDL_GetWindowFlags(s.window) & SDL_WINDOW_FULLSCREEN) != 0; }

static int sdl_toggle_fullscreen(lx_window_backend_t* b) {
    (void)b;
    if (!s.window) return 0;
    s.fullscreen = !s.fullscreen;
    apply_display_mode(s.fullscreen);
    if (s.using_gpu) lx_vk_set_fullscreen(s.fullscreen);
    log_host_size(s.fullscreen ? "F11 (host hotkey) to borderless fullscreen" : "F11 (host hotkey) to windowed");
    return s.fullscreen != 0;
}

static int sdl_next_event(lx_window_backend_t* b, int timeout_ms, lx_event_t* ev) {
    SDL_Event e;
    (void)b;
    lx_crash_present_stage(LX_PRESENT_EVENT_PUMP);
    memset(ev, 0, sizeof *ev);
    if (!s.window) return 0;
    while (timeout_ms > 0 ? SDL_WaitEventTimeout(&e, timeout_ms) : SDL_PollEvent(&e)) {
        timeout_ms = 0;
        /* Every field is defined: the caller's event is not cleared, and a stale `relative` made an absolute position a look. */
        memset(ev, 0, sizeof *ev);
        switch (e.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            ev->kind = LX_EV_CLOSE;
            return 1;
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            uint32_t vk = vk_of(e.key.scancode);
            if (e.type == SDL_EVENT_KEY_DOWN && e.key.scancode == SDL_SCANCODE_F4 && (e.key.mod & SDL_KMOD_ALT)) {
                ev->kind = LX_EV_CLOSE, ev->vk = 1;
                return 1;
            }
            if (!vk) break;
            ev->kind = LX_EV_KEY, ev->vk = vk, ev->scancode = (uint32_t)e.key.scancode, ev->down = e.key.down, ev->repeat = e.key.repeat;
            ev->modifiers_valid = 1;
            ev->ctrl = (e.key.mod & SDL_KMOD_CTRL) != 0;
            return 1;
        }
        case SDL_EVENT_TEXT_INPUT:
            if (e.text.text && e.text.text[0]) {
                ev->kind = LX_EV_CHAR, ev->text = e.text.text;
                return 1;
            }
            break;
        case SDL_EVENT_MOUSE_MOTION:
            lx_mouse_note(LX_MN_RAW_MOTION);
            ev->kind = LX_EV_MOUSE_MOVE;
            if (s.relative) {
                int ww = 0, wh = 0;
                long cx, cy;
                float dx = e.motion.xrel, dy = e.motion.yrel;
                SDL_GetWindowSize(s.window, &ww, &wh);
                refresh_output();
                if (ww > 0 && s.out_w > 0) dx *= (float)s.out_w / (float)ww;
                if (wh > 0 && s.out_h > 0) dy *= (float)s.out_h / (float)wh;
                motion_counts(&s.counts, dx, dy, &cx, &cy);
                if (!cx && !cy) break;
                ev->relative = 1, ev->dx = (float)cx, ev->dy = (float)cy;
                return 1;
            }
            to_client(e.motion.x, e.motion.y, &ev->x, &ev->y);
            return 1;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
            if (e.button.button != SDL_BUTTON_LEFT && e.button.button != SDL_BUTTON_RIGHT && e.button.button != SDL_BUTTON_MIDDLE) break;
            ev->kind = LX_EV_MOUSE_BUTTON, ev->down = e.button.down;
            ev->vk = e.button.button == SDL_BUTTON_LEFT ? 1u : e.button.button == SDL_BUTTON_RIGHT ? 2u : 4u;
            to_client(e.button.x, e.button.y, &ev->x, &ev->y);
            return 1;
        case SDL_EVENT_MOUSE_WHEEL:
            ev->kind = LX_EV_MOUSE_WHEEL, ev->y = (int)(e.wheel.y * 120.0f);
            return 1;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
        case SDL_EVENT_WINDOW_FOCUS_LOST:
            ev->kind = LX_EV_FOCUS, ev->down = e.type == SDL_EVENT_WINDOW_FOCUS_GAINED;
            return 1;
        case SDL_EVENT_WINDOW_MINIMIZED:
        case SDL_EVENT_WINDOW_HIDDEN:
            if (s.using_gpu) lx_vk_on_resize(0, 0);
            break;
        case SDL_EVENT_WINDOW_RESTORED:
        case SDL_EVENT_WINDOW_SHOWN:
            refresh_output();
            if (s.using_gpu && s.out_w > 0 && s.out_h > 0) lx_vk_on_resize((uint32_t)s.out_w, (uint32_t)s.out_h);
            break;
        case SDL_EVENT_WINDOW_RESIZED:
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
            log_host_size("window system event (user or desktop)");
            refresh_output();
            ev->kind = LX_EV_RESIZE, ev->x = s.out_w > 0 ? s.out_w : e.window.data1, ev->y = s.out_h > 0 ? s.out_h : e.window.data2;
            if (s.using_gpu) lx_vk_on_resize((uint32_t)(s.out_w > 0 ? s.out_w : 0), (uint32_t)(s.out_h > 0 ? s.out_h : 0));
            return 1;
        default: break;
        }
    }
    return 0;
}

static int ensure_texture(const lx_frame_t* f) {
    if (s.texture && s.tex_w == f->width && s.tex_h == f->height && s.tex_format == f->format) return 1;
    if (s.texture) SDL_DestroyTexture(s.texture);
    s.texture = SDL_CreateTexture(s.renderer, f->format == LX_PF_RGB565 ? SDL_PIXELFORMAT_RGB565 : SDL_PIXELFORMAT_XRGB8888,
                                  SDL_TEXTUREACCESS_STREAMING, f->width, f->height);
    s.tex_w = f->width, s.tex_h = f->height, s.tex_format = f->format;
    if (!s.texture) {
        lx_log("Linux presentation", "SDL3 texture: %s", SDL_GetError());
        return 0;
    }
    return 1;
}

/* The host's overlays, premultiplied, over the picture's view. */
static void render_overlay(const lx_frame_t* f, const SDL_FRect* dst) {
    if (!f->overlay || f->overlay_w <= 0 || f->overlay_h <= 0) return;
    if (!s.overlay || s.overlay_w != f->overlay_w || s.overlay_h != f->overlay_h) {
        if (s.overlay) SDL_DestroyTexture(s.overlay);
        s.overlay = SDL_CreateTexture(s.renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING, f->overlay_w, f->overlay_h);
        s.overlay_w = s.overlay ? f->overlay_w : 0, s.overlay_h = s.overlay ? f->overlay_h : 0;
        if (!s.overlay) {
            lx_log("Linux presentation", "SDL3 overlay texture: %s", SDL_GetError());
            return;
        }
        SDL_SetTextureBlendMode(s.overlay, SDL_BLENDMODE_BLEND_PREMULTIPLIED);
    }
    SDL_UpdateTexture(s.overlay, NULL, f->overlay, f->overlay_w * 4);
    SDL_SetTextureScaleMode(s.overlay, (int)dst->w == f->overlay_w && (int)dst->h == f->overlay_h ? SDL_SCALEMODE_NEAREST : SDL_SCALEMODE_LINEAR);
    SDL_RenderTexture(s.renderer, s.overlay, NULL, dst);
}

static lx_view_t sdl_view(lx_window_backend_t* b, int w, int h, int scene) {
    (void)b;
    if (s.using_gpu) return lx_vk_view(w, h, scene);
    refresh_output();
    return lx_present_view(s.out_w, s.out_h, w, h, 0);
}

static float sdl_display_scale(lx_window_backend_t* b) {
    const float scale = s.window ? SDL_GetWindowDisplayScale(s.window) : 0.0f;
    (void)b;
    return scale >= 1.0f ? scale : 1.0f;
}

static void sdl_present(lx_window_backend_t* b, const lx_frame_t* f) {
    lx_view_t v;
    SDL_FRect dst;
    (void)b;
    if (s.using_gpu) {
        lx_crash_present_stage(LX_PRESENT_RENDER_PRESENT);
        lx_vk_present_frame(f);
        return;
    }
    if (!s.renderer) return;
    lx_crash_present_stage(LX_PRESENT_TEXTURE_LOCK);
    if (!ensure_texture(f)) return;
    lx_crash_present_stage(LX_PRESENT_TEXTURE_UPLOAD);
    SDL_UpdateTexture(s.texture, NULL, f->pixels, f->pitch);
    refresh_output();
    v = lx_present_view(s.out_w, s.out_h, f->width, f->height, 0);
    SDL_SetTextureScaleMode(s.texture, v.w == f->width && v.h == f->height ? SDL_SCALEMODE_NEAREST : SDL_SCALEMODE_LINEAR);
    SDL_SetRenderDrawColor(s.renderer, 0, 0, 0, 255);
    lx_crash_present_stage(LX_PRESENT_RENDER_CLEAR);
    SDL_RenderClear(s.renderer);
    dst.x = (float)v.x, dst.y = (float)v.y, dst.w = (float)v.w, dst.h = (float)v.h;
    lx_crash_present_stage(LX_PRESENT_RENDER_TEXTURE);
    SDL_RenderTexture(s.renderer, s.texture, NULL, &dst);
    render_overlay(f, &dst);
    lx_crash_present_stage(LX_PRESENT_RENDER_PRESENT);
    SDL_RenderPresent(s.renderer);
}

static void sdl_present_scene(lx_window_backend_t* b, const lx_scene_frame_t* f) {
    (void)b;
    if (!s.using_gpu) return;
    lx_crash_present_stage(LX_PRESENT_RENDER_PRESENT);
    lx_vk_present_scene(f);
}

static void sdl_set_cursor_visible(lx_window_backend_t* b, int visible) {
    (void)b;
    if (visible) SDL_ShowCursor();
    else SDL_HideCursor();
}

static void sdl_set_mouse_grab(lx_window_backend_t* b, int grab) {
    (void)b;
    s.mouse_grab = grab;
    if (s.window) SDL_SetWindowMouseGrab(s.window, grab != 0);
}

static void sdl_set_relative_mouse(lx_window_backend_t* b, int on) {
    int want = on != 0, effective;
    bool ok;
    (void)b;
    if (!s.window) return;
    effective = SDL_GetWindowRelativeMouseMode(s.window) ? 1 : 0;
    if (s.relative == want && effective == want) return;
    ok = SDL_SetWindowRelativeMouseMode(s.window, want != 0);
    effective = SDL_GetWindowRelativeMouseMode(s.window) ? 1 : 0;
    if (!ok || effective != want) {
        const char* err = SDL_GetError();
        lx_log("Linux presentation", "SDL3 relative mouse mode: requested=%d effective=%d error=%s", want, effective,
               err && err[0] ? err : "none");
    }
    s.relative = effective;
    if (effective) {
        /* Flush pre-capture motion instead of comparing timestamps: X11 XInput2 sends ms server time, not SDL_GetTicksNS(). */
        SDL_PumpEvents();
        SDL_FlushEvent(SDL_EVENT_MOUSE_MOTION);
        s.relative_since_ns = SDL_GetTicksNS();
    }
    memset(&s.counts, 0, sizeof s.counts);
}

static int sdl_relative_mouse(lx_window_backend_t* b) {
    (void)b;
    if (!s.window) return 0;
    s.relative = SDL_GetWindowRelativeMouseMode(s.window) ? 1 : 0;
    return s.relative;
}

static int sdl_pointer_position(lx_window_backend_t* b, int* x, int* y) {
    float wx = 0.0f, wy = 0.0f;
    (void)b;
    if (!s.window || SDL_GetMouseFocus() != s.window) return 0;
    SDL_GetMouseState(&wx, &wy);
    to_client(wx, wy, x, y);
    return 1;
}

static void sdl_destroy(lx_window_backend_t* b) {
    sdl_close(b);
    if (s.video_up) SDL_QuitSubSystem(SDL_INIT_VIDEO);
    s.video_up = 0;
}

static lx_window_backend_t s_backend = { "SDL3", sdl_open, sdl_close, sdl_set_title, sdl_client_size, sdl_set_visible,
                                         sdl_next_event, sdl_present, sdl_set_cursor_visible, sdl_set_mouse_grab, sdl_set_relative_mouse, sdl_destroy, sdl_toggle_fullscreen, sdl_present_scene,
                                         sdl_pointer_position, sdl_relative_mouse, sdl_monitor_size, sdl_view, sdl_display_scale };

lx_window_backend_t* lx_sdl_backend(void) { return &s_backend; }
