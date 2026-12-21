#include "guest_va.h"
#include "host_policy.h"

#include <math.h>
#include <string.h>


static const char* base_name(const char* path) {
    const char* slash = strrchr(path, '\\');
    return slash ? slash + 1 : path;
}

int host_expected_miss(const char* api, const char* path, uint32_t error) {
    enum { FILE_NOT_FOUND = 2 };
    return api && path && !strcmp(api, "FindFirstFileA") && error == FILE_NOT_FOUND &&
           !_stricmp(base_name(path), "*.swp");
}

int host_unavailable_library(const char* name) {
    return name && !_stricmp(base_name(name), "A3d.dll");
}

int host_original_library(const char* name) {
    static const char* const k_names[] = { "SMACKW32.DLL", "MSVCIRT.DLL", "Processor.dll" };
    if (!name || strchr(name, '\\') || strchr(name, '/') || strchr(name, ':')) return 0;
    for (size_t i = 0; i < sizeof k_names / sizeof k_names[0]; i++)
        if (!_stricmp(name, k_names[i])) return 1;
    return 0;
}

#define FPS_STALL_WINDOWS 2

enum { MSG_KEYDOWN = 0x100, MSG_KEYUP = 0x101, MSG_SYSKEYDOWN = 0x104, MSG_SYSKEYUP = 0x105 };
enum { VK_ESC = 0x1B, VK_F1_ = 0x70, VK_F2_ = 0x71, VK_F3_ = 0x72, VK_F4_ = 0x73, VK_F5_ = 0x74, VK_F6_ = 0x75, VK_F9_ = 0x78, VK_F10_ = 0x79,
       VK_F11_ = 0x7A, VK_F12_ = 0x7B };

void fps_counter_init(fps_counter_t* c, int64_t frequency, int64_t now) {
    memset(c, 0, sizeof *c);
    c->frequency = frequency > 0 ? frequency : 1;
    c->window_start = now;
    c->last_present = now;
}

int fps_counter_present(fps_counter_t* c, int64_t now) {
    int64_t elapsed = now - c->window_start;
    c->frames++;
    c->total_frames++;
    c->last_present = now;
    if (elapsed < c->frequency) return 0;
    c->fps = (double)c->frames * (double)c->frequency / (double)elapsed;
    c->frames = 0;
    c->window_start = now;
    return 1;
}

int fps_counter_idle(fps_counter_t* c, int64_t now) {
    if (now - c->last_present < FPS_STALL_WINDOWS * c->frequency) return 0;
    c->frames = 0;
    c->window_start = now;
    if (c->fps == 0.0) return 0;
    c->fps = 0.0;
    return 1;
}

input_state_t input_state_from(const input_signals_t* s) {
    if (s->shutdown) return INPUT_SHUTDOWN;
    if (s->transition) return INPUT_FULLSCREEN_TRANSITION;
    if (s->size_move) return INPUT_MOVING_WINDOW;
    if (s->ui == GUEST_UI_DIALOG) return INPUT_DIALOG;
    if (s->ui == GUEST_UI_GAMEPLAY) return s->focused && !s->minimized ? INPUT_GAMEPLAY_CAPTURED : INPUT_GAMEPLAY_RELEASED;
    return INPUT_MENU;
}

const char* input_state_name(input_state_t state) {
    static const char* const names[INPUT_STATE_COUNT] = {
        "INPUT_MENU", "INPUT_GAMEPLAY_CAPTURED", "INPUT_GAMEPLAY_RELEASED", "INPUT_DIALOG",
        "INPUT_MOVING_WINDOW", "INPUT_FULLSCREEN_TRANSITION", "INPUT_SHUTDOWN",
    };
    return state >= 0 && state < INPUT_STATE_COUNT ? names[state] : "?";
}

int input_captured(input_state_t state) { return state == INPUT_GAMEPLAY_CAPTURED; }

int input_cursor_virtual(input_state_t state) {
    return state == INPUT_GAMEPLAY_CAPTURED || state == INPUT_GAMEPLAY_RELEASED || state == INPUT_MOVING_WINDOW ||
           state == INPUT_FULLSCREEN_TRANSITION || state == INPUT_SHUTDOWN;
}

int input_hide_pointer(input_state_t state, int game_cursor_hidden) {
    switch (state) {
    case INPUT_GAMEPLAY_CAPTURED: return 1;
    case INPUT_MENU:
    case INPUT_DIALOG: return game_cursor_hidden;
    default: return 0;
    }
}

int raster_source_clip(int32_t rect[4], int32_t source_w, int32_t source_h) {
    if (rect[0] < 0) rect[0] = 0;
    if (rect[1] < 0) rect[1] = 0;
    if (rect[2] > source_w) rect[2] = source_w;
    if (rect[3] > source_h) rect[3] = source_h;
    return rect[2] > rect[0] && rect[3] > rect[1];
}

int button_picture_point(const int32_t rect[4], int32_t picture_w, int32_t picture_h, int32_t point[2]) {
    int32_t w = rect[2] - rect[0], h = rect[3] - rect[1], dx = point[0] - rect[0], dy = point[1] - rect[1];
    if (picture_w <= 0 || picture_h <= 0 || dx < 0 || dy < 0 || dx >= w || dy >= h) return 0;
    if (w <= picture_w && h <= picture_h) return 0;
    if (w > picture_w) point[0] = rect[0] + (int32_t)((int64_t)dx * picture_w / w);
    if (h > picture_h) point[1] = rect[1] + (int32_t)((int64_t)dy * picture_h / h);
    return 1;
}

int input_pad_hides_pointer(input_state_t state, int pad_focus) {
    return pad_focus && (state == INPUT_MENU || state == INPUT_DIALOG);
}

int input_should_clip(input_state_t state, int pointer_in_view, int button_held) {
    return input_captured(state) && (pointer_in_view || !button_held);
}

static unsigned s_quick_save_vk = 0x76, s_quick_load_vk = 0x77;

void key_policy_set_quick_keys(unsigned save_vk, unsigned load_vk) {
    s_quick_save_vk = save_vk;
    s_quick_load_vk = load_vk != save_vk ? load_vk : 0;
}

key_action_t key_policy(unsigned msg, unsigned vk, int repeat, int ctrl, int alt) {
    int down = msg == MSG_KEYDOWN || msg == MSG_SYSKEYDOWN;
    if (msg != MSG_KEYDOWN && msg != MSG_KEYUP && msg != MSG_SYSKEYDOWN && msg != MSG_SYSKEYUP) return KEY_TO_GAME;
    if (vk == VK_F12_ && ctrl) return down && !alt && !repeat ? KEY_HOST_GEOMETRY : KEY_DROP;
    if (vk == VK_F11_ && ctrl) return alt || (down && repeat) ? KEY_DROP : KEY_TO_GAME;
    if (vk && vk == s_quick_save_vk)
        return !ctrl && !alt && msg == MSG_KEYDOWN && !repeat ? KEY_HOST_QUICK_SAVE : KEY_DROP;
    if (vk && vk == s_quick_load_vk)
        return !ctrl && !alt && msg == MSG_KEYDOWN && !repeat ? KEY_HOST_QUICK_LOAD : KEY_DROP;
    switch (vk) {
    case VK_F11_:
        if (ctrl) return KEY_DROP;
        return down && !repeat ? KEY_HOST_FULLSCREEN : KEY_DROP;
    case VK_F5_: return down && !repeat ? KEY_HOST_MINIMAP : KEY_DROP;
    case VK_F6_: return down && !repeat ? KEY_HOST_FRAME_COUNTER : KEY_DROP;
    /* F10 alone is Windows' menu-bar key: its key-up must never reach DefWindowProc either. */
    case VK_F10_: return down && !repeat ? KEY_HOST_CHEATS : KEY_DROP;
    case VK_F4_:
        if (alt) return down && !repeat ? KEY_HOST_CLOSE : KEY_DROP;
        return msg == MSG_KEYDOWN && !repeat ? KEY_HOST_SHOW_OBJECTIVE : KEY_DROP;
    case VK_F2_: return down && !repeat ? KEY_HOST_CONTROLS : KEY_DROP;
    case VK_F3_: return down && !repeat ? KEY_HOST_OBJECTIVES : KEY_DROP;
    case VK_F9_: return down && !repeat ? KEY_HOST_SNAPSHOT : KEY_DROP; /* physics snapshot */
    case VK_F12_: return KEY_DROP;
    case VK_ESC:
    case VK_F1_:
        /* Each opens a modal window of the game on key-down; auto-repeat would open it again. */
        return down && repeat ? KEY_DROP : KEY_TO_GAME;
    default: return KEY_TO_GAME;
    }
}

int key_opens_game_window(unsigned msg, unsigned vk, int repeat) {
    return msg == MSG_KEYDOWN && !repeat && (vk == VK_ESC || vk == VK_F1_);
}

int pointer_add_relative(input_state_t state, long* x, long* y, long dx, long dy) {
    if (!input_captured(state) || (!dx && !dy)) return 0;
    *x += dx;
    *y += dy;
    return 1;
}

int pointer_recapture(input_state_t before, input_state_t after, long* x, long* y, long width, long height) {
    if (!input_captured(after) || input_cursor_virtual(before) || width <= 0 || height <= 0) return 0;
    *x = width / 2;
    *y = height / 2;
    return 1;
}

void mouse_scale_counts(mouse_scale_t* m, float sensitivity, long dx, long dy, long* out_x, long* out_y) {
    double x, y;
    if (sensitivity == 1.0f || !(sensitivity > 0.0f)) {
        m->rest_x = m->rest_y = 0.0;
        *out_x = dx;
        *out_y = dy;
        return;
    }
    x = m->rest_x + (double)dx * sensitivity;
    y = m->rest_y + (double)dy * sensitivity;
    *out_x = (long)x;
    *out_y = (long)y;
    m->rest_x = x - (double)*out_x;
    m->rest_y = y - (double)*out_y;
}

int relative_motion_accepted(int relative_on, uint64_t event_ns, uint64_t relative_since_ns) {
    return relative_on && event_ns >= relative_since_ns;
}

void motion_counts(motion_counts_t* m, float dx, float dy, long* out_x, long* out_y) {
    double x = m->rest_x + dx, y = m->rest_y + dy;
    *out_x = (long)x;
    *out_y = (long)y;
    m->rest_x = x - (double)*out_x;
    m->rest_y = y - (double)*out_y;
}

int window_message_skips_sdl(unsigned msg) {
    enum {
        PAINT = 0x000F, ERASEBKGND = 0x0014, MOUSEACTIVATE = 0x0021, WINDOWPOSCHANGING = 0x0046,
        WINDOWPOSCHANGED = 0x0047, NCCALCSIZE = 0x0083, NCHITTEST = 0x0084, MOUSEFIRST = 0x0200, MOUSELAST = 0x020E,
        SYSCOMMAND = 0x0112, DROPFILES = 0x0233, TOUCH = 0x0240, TABLET_GESTURE_STATUS = 0x02CC, DPICHANGED = 0x02E0,
        GETDPISCALEDSIZE = 0x02E4
    };
    if (msg >= MOUSEFIRST && msg <= MOUSELAST) return 1;
    switch (msg) {
    case PAINT:
    case ERASEBKGND:
    case MOUSEACTIVATE:
    case WINDOWPOSCHANGING:
    case WINDOWPOSCHANGED:
    case NCCALCSIZE:
    case NCHITTEST:
    case SYSCOMMAND:
    case DROPFILES:
    case TOUCH:
    case TABLET_GESTURE_STATUS:
    case DPICHANGED:
    case GETDPISCALEDSIZE: return 1;
    default: return 0;
    }
}

int sdl_life_may_start(const sdl_life_t* l) { return !l->started && !l->stopped; }

void sdl_life_started(sdl_life_t* l, unsigned long thread) {
    l->started = 1;
    l->thread = thread;
}

int sdl_life_may_stop(const sdl_life_t* l, unsigned long thread) { return l->started && !l->stopped && thread == l->thread; }

void sdl_life_stopped(sdl_life_t* l) { l->stopped = 1; }

void open_press_reset(open_press_t* p) { memset(p, 0, sizeof *p); }

void activation_defer_init(activation_defer_t* a) {
    a->game_active = a->wanted = 1;
    a->deferred = a->queued = 0;
}

int activation_message(activation_defer_t* a, int loading, int active) {
    a->wanted = active != 0;
    if (loading) {
        a->deferred = 1;
        return 0;
    }
    a->deferred = 0;
    a->game_active = a->wanted;
    return 1;
}

int activation_after_load(activation_defer_t* a) {
    if (!a->deferred) return 0;
    a->deferred = 0;
    if (a->wanted == a->game_active || a->queued) return 0;
    a->queued = 1;
    return 1;
}

int activation_delivery(activation_defer_t* a, int loading, int* active) {
    if (!a->queued) return 0;
    a->queued = 0;
    if (loading) {
        a->deferred = 1;
        return 0;
    }
    if (a->wanted == a->game_active) return 0;
    a->game_active = a->wanted;
    *active = a->wanted;
    return 1;
}

void activation_delivered(activation_defer_t* a, int active) { a->game_active = active != 0; }

int activation_load_begin(activation_defer_t* a, int guest_active) {
    a->game_active = 1;
    if (!a->wanted) a->deferred = 1;
    return !guest_active;
}

int display_keep_wanted(uint32_t msg, uint32_t wparam, uint32_t display, uint32_t released, uint32_t refs) {
    return msg == 0x1Cu && !wparam && display && display != released && refs && refs < 0x3FFFFFFFu;
}

void open_press_keydown(open_press_t* p, unsigned vk, int repeat, int gameplay, unsigned depth) {
    if (repeat || (vk != VK_ESC && vk != VK_F1_)) return;
    p->armed = gameplay != 0;
    p->vk = vk;
    p->depth = depth;
}

int open_press_keyup(open_press_t* p, unsigned vk, unsigned depth_now) {
    if (!p->armed || p->vk != vk) return 0;
    p->armed = 0;
    return depth_now > p->depth;
}

void shutdown_init(shutdown_state_t* s) { memset(s, 0, sizeof *s); }

int shutdown_request(shutdown_state_t* s, const char* source) {
    if (s->phase != SHUTDOWN_NONE) return 0;
    s->phase = SHUTDOWN_CLOSE_REQUESTED;
    s->source = source;
    s->host_requested = 1;
    return 1;
}

void shutdown_quit_requested(shutdown_state_t* s) { shutdown_advance(s, SHUTDOWN_GUEST_QUIT_REQUESTED, NULL); }

int shutdown_advance(shutdown_state_t* s, shutdown_phase_t phase, const char* source) {
    if (phase <= s->phase) return 0;
    if (s->phase == SHUTDOWN_NONE) s->source = source ? source : "the game's own menu";
    s->phase = phase;
    s->progress++;
    return 1;
}

void shutdown_note_progress(shutdown_state_t* s) { s->progress++; }

void shutdown_exited(shutdown_state_t* s) { shutdown_advance(s, SHUTDOWN_EXITED, NULL); }

int shutdown_active(const shutdown_state_t* s) { return s->phase != SHUTDOWN_NONE; }

int shutdown_host_driving(const shutdown_state_t* s) {
    return s->host_requested && s->phase >= SHUTDOWN_CLOSE_REQUESTED && s->phase < SHUTDOWN_CRT_EXITING;
}

int shutdown_guest_may_run(const shutdown_state_t* s) { return s->phase < SHUTDOWN_GUEST_STOPPED; }

int shutdown_renderer_allowed(const shutdown_state_t* s) { return s->phase < SHUTDOWN_HOST_CLEANUP; }

const char* shutdown_phase_name(shutdown_phase_t phase) {
    switch (phase) {
    case SHUTDOWN_NONE: return "Running";
    case SHUTDOWN_CLOSE_REQUESTED: return "CloseRequested";
    case SHUTDOWN_GUEST_QUIT_REQUESTED: return "GuestQuitRequested";
    case SHUTDOWN_MODAL_CLOSING: return "ModalClosing";
    case SHUTDOWN_GAMEWND_CLOSING: return "GameWndClosing";
    case SHUTDOWN_MAINSCREEN_CLOSING: return "MainScreenClosing";
    case SHUTDOWN_WINMAIN_RETURNING: return "WinMainReturning";
    case SHUTDOWN_CRT_EXITING: return "CRTExiting";
    case SHUTDOWN_GUEST_STOPPED: return "GuestStopped";
    case SHUTDOWN_HOST_CLEANUP: return "HostCleanup";
    case SHUTDOWN_EXITED: return "Exited";
    }
    return "?";
}

uint32_t shutdown_stall_threshold(unsigned reports) {
    if (!reports) return 250;
    return reports > 8 ? 1000u << 7 : 1000u << (reports - 1);
}

int ui_present_held(int in_ui_frame, int menu_on_canvas, guest_wnd_t top) {
    return !in_ui_frame && menu_on_canvas && top != GUEST_WND_VIDEO && top != GUEST_WND_LOADER && top != GUEST_WND_NONE;
}

void load_hold_arm(load_hold_t* h, uint32_t now_ms) {
    h->armed = 1;
    h->held = 0;
    h->since = now_ms;
}

void load_hold_release(load_hold_t* h) {
    h->armed = 0;
    h->held = 0;
}

int load_hold_present(load_hold_t* h, int loading_screen_present, uint32_t now_ms) {
    if (!h->armed || loading_screen_present) return 0;
    if (h->held >= LOAD_HOLD_MAX_PRESENTS || now_ms - h->since > LOAD_HOLD_MAX_MS) {
        load_hold_release(h);
        return 0;
    }
    h->held++;
    return 1;
}

quit_action_t quit_action_for(guest_wnd_t top, int at_video_pump) {
    quit_action_t a = { QUIT_WAIT, 0, 0, SHUTDOWN_NONE };
    if (at_video_pump) {
        if (top == GUEST_WND_VIDEO) {
            a.step = QUIT_SKIP_VIDEO;
            a.phase = SHUTDOWN_MODAL_CLOSING;
        }
        return a;
    }
    switch (top) {
    case GUEST_WND_GAME:
        a.step = QUIT_END_WINDOW;
        a.code = -1;
        a.quit_to_windows = 1;
        a.phase = SHUTDOWN_GAMEWND_CLOSING;
        break;
    case GUEST_WND_MAIN_MENU:
        a.step = QUIT_END_WINDOW;
        a.code = -1;
        a.phase = SHUTDOWN_MAINSCREEN_CLOSING;
        break;
    case GUEST_WND_INGAME_OPTIONS:
        a.step = QUIT_END_WINDOW;
        a.code = -1;
        a.phase = SHUTDOWN_MODAL_CLOSING;
        break;
    case GUEST_WND_QUIT:
        a.step = QUIT_END_WINDOW;
        a.code = 1;
        a.phase = SHUTDOWN_MODAL_CLOSING;
        break;
    case GUEST_WND_OTHER:
        a.step = QUIT_END_WINDOW;
        a.code = 0;
        a.phase = SHUTDOWN_MODAL_CLOSING;
        break;
    default: break;
    }
    return a;
}

int is_pixel_calibration_caller(uint32_t caller) {
    return caller == GVA(0x00513660) || caller == GVA(0x00514150) || caller == GVA(0x00514070);
}

readback_reason_t readback_classify(cpu_access_t access, int read_only, uint32_t caller) {
    if (is_pixel_calibration_caller(caller)) return READBACK_PIXEL_CALIBRATION;
    switch (access) {
    case CPU_ACCESS_LOCK: return read_only ? READBACK_LOCK_READ : READBACK_LOCK_WRITE;
    case CPU_ACCESS_GETDC: return READBACK_GETDC;
    case CPU_ACCESS_BLT_SOURCE: return READBACK_BLT_SOURCE;
    case CPU_ACCESS_FRONT: return READBACK_FRONT_BUFFER;
    default: return READBACK_OTHER;
    }
}

const char* readback_reason_name(readback_reason_t reason) {
    static const char* const names[READBACK_REASON_COUNT] = {
        "READBACK_LOCK_READ", "READBACK_LOCK_WRITE", "READBACK_GETDC", "READBACK_PIXEL_CALIBRATION",
        "READBACK_BLT_SOURCE", "READBACK_FRONT_BUFFER", "READBACK_OTHER",
    };
    return reason >= 0 && reason < READBACK_REASON_COUNT ? names[reason] : "?";
}

#define LOCK_FLAG_WRITEONLY 0x20u
#define LOCK_FLAG_DISCARDCONTENTS 0x2000u

int lock_touches_no_pixel(uint32_t caller) {
    return caller && (caller == LOCK_CALLER_BEGIN_FRAME || caller == LOCK_CALLER_FLUSH_BATCH);
}

int target_access_reads(cpu_access_t access, uint32_t lock_flags, uint32_t caller, int screen_blt_write_only) {
    switch (access) {
    case CPU_ACCESS_BLT_DEST: return 0;
    case CPU_ACCESS_GETDC: return caller != GETDC_CALLER_TEXT_OVERLAY;
    case CPU_ACCESS_LOCK:
        if (lock_flags & (LOCK_FLAG_WRITEONLY | LOCK_FLAG_DISCARDCONTENTS)) return 0;
        if (caller == LOCK_CALLER_RASTER_BLT) return !screen_blt_write_only;
        return caller != LOCK_CALLER_BEGIN_FRAME && caller != LOCK_CALLER_FLUSH_BATCH && caller != LOCK_CALLER_FILL_RECT &&
               caller != LOCK_CALLER_CLEAR;
    default: return 1;
    }
}

int safemode_value_virtual(int legacy) { return !legacy; }

int cpu_polygon_store_only_caller(uint32_t caller) {
    static const uint32_t callers[CPU_POLYGON_STORE_ONLY_CALLERS] = {
        0x0057C980u, 0x005D4150u, 0x005D5060u, 0x0057E680u, 0x005D6D40u, 0x005D75C0u,
        0x0056F400u, 0x005BF090u, 0x005BFFD0u, 0x00571A30u, 0x005C2F10u, 0x005C37B0u,
        0x00567A90u, 0x005B5010u, 0x005B3E10u, 0x005C1FE0u,
        0x00569A20u, 0x005B6E30u, 0x005B7960u,
        0x005705D0u, 0x005C0DE0u, 0x00572560u, 0x005C3E00u, 0x005C4930u,
    };
    for (int i = 0; i < CPU_POLYGON_STORE_ONLY_CALLERS; i++)
        if (caller == callers[i]) return i;
    return -1;
}

uint32_t cpu_polygon_span(uint32_t caller) {
    switch (caller) {
    case 0x0057DB50u: case 0x005D5E70u: case 0x005D66F0u: return 0x006402F0u;
    case 0x0057B7B0u: case 0x005D3340u: return 0x00640FE0u;
    case 0x0057C980u: case 0x005D4150u: case 0x005D5060u: return 0x00640D60u;
    case 0x0057E680u: case 0x005D6D40u: case 0x005D75C0u: return 0x0063F850u;
    case 0x0056F400u: case 0x005BF090u: case 0x005BFFD0u: return 0x0063DA50u;
    case 0x00571A30u: case 0x005C2F10u: case 0x005C37B0u: return 0x0063C5F0u;
    case 0x00567A90u: case 0x005B5010u: case 0x005B3E10u: return 0x0063F5E0u;
    case 0x005705D0u: case 0x005C0DE0u: case 0x005C1FE0u: return 0x0063F360u;
    case 0x00572560u: case 0x005C3E00u: case 0x005C4930u: return 0x0063DE90u;
    case 0x00569A20u: case 0x005B6E30u: case 0x005B7960u: return 0x0063E900u;
    default: return 0;
    }
}

texture_anomaly_t texture_anomaly(int has_resource, unsigned resource_generation, unsigned device_generation,
                                  unsigned width, unsigned height, int dirty_left) {
    if (!width || !height || width > 8192u || height > 8192u) return TEXTURE_BAD_DIMENSIONS;
    if (!has_resource) return TEXTURE_NULL_RESOURCE;
    if (resource_generation != device_generation) return TEXTURE_STALE_GENERATION;
    return dirty_left ? TEXTURE_DIRTY_NOT_UPLOADED : TEXTURE_OK;
}

const char* texture_anomaly_name(texture_anomaly_t kind) {
    static const char* const names[] = { "ok", "null resource", "stale generation", "invalid dimensions",
                                         "dirty without upload" };
    return (unsigned)kind < sizeof names / sizeof names[0] ? names[kind] : "?";
}

int cpu_polygon_box(const float* x, const float* y, unsigned count, long width, long height, long margin, long box[4]) {
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
    if (!count) return 0;
    for (unsigned i = 0; i < count; i++) {
        if (!(x[i] > -1e6f && x[i] < 1e6f && y[i] > -1e6f && y[i] < 1e6f)) return 0;
        if (!i || x[i] < x0) x0 = x[i];
        if (!i || x[i] > x1) x1 = x[i];
        if (!i || y[i] < y0) y0 = y[i];
        if (!i || y[i] > y1) y1 = y[i];
    }
    box[0] = (long)floorf(x0) - margin;
    box[1] = (long)floorf(y0) - margin;
    box[2] = (long)ceilf(x1) + margin;
    box[3] = (long)ceilf(y1) + margin;
    if (box[0] < 0) box[0] = 0;
    if (box[1] < 0) box[1] = 0;
    if (box[2] > width) box[2] = width;
    if (box[3] > height) box[3] = height;
    return box[0] < box[2] && box[1] < box[3];
}

void cpu_polygon_to_surface(long box[4], uint32_t origin_bytes, long pitch) {
    long x, y;
    if (pitch <= 0) return;
    y = (long)(origin_bytes / (uint32_t)pitch);
    x = (long)(origin_bytes % (uint32_t)pitch) / 2;
    box[0] += x;
    box[2] += x;
    box[1] += y;
    box[3] += y;
}

float planar_gradient_limit(long raster_lines) {
    double scale = (double)raster_lines / (double)PLANAR_GRADIENT_LINES_1998;
    if (!(scale > 1.0)) return PLANAR_GRADIENT_LIMIT_1998;
    return (float)(PLANAR_GRADIENT_LIMIT_1998 * scale * scale);
}

/* Standard keeps the values the earlier releases used where the processor draws the game's meshes; High and Maximum were
 * chosen from the engine's own measures at 1440 lines (about 1251 px per metre): High keeps a 4 m tree 3D to about 78 m (Standard 39 m), Maximum to about
 * 208 m, where the 256 px impostor would be drawn under a fifth of its size. Both keep every mesh at its most detailed
 * model: a lower level of detail is a different model (IJ vegetation cards are 2-4x darker than their full mesh), so
 * the swap is seen wherever it happens. */
static const world_detail_t k_world_detail[] = {
    { ENGINE_OBJECT_DISTANCE_SCALE, ENGINE_IMPOSTOR_SWITCH_PX, ENGINE_IMPOSTOR_RETURN_PX, ENGINE_FULL_3D_MIN,
      ENGINE_FULL_3D_MAX, 0, 1.0f, 0, TERRAIN_PIXEL_TOL_480, TERRAIN_PIXEL_TOL_FAR_480, ENGINE_FAR_CLIP_MAX, 1.0f,
      ENGINE_PIPELINE_HEAP_SCALE, TERRAIN_HEAP_SCALE },
    { 2.0f, 128.0f, 144.0f, 50.0f, 300.0f, 1, 4.0f, 1, 3.0f, 9.0f, 1000.0f, 1.1f, 6u, 6u },
    { 3.0f, 48.0f, 54.0f, 25.0f * 256.0f / 48.0f, 800.0f, 1, 4.0f, 1, 2.0f, 6.0f, 1000.0f, 1.1f, 8u, 8u },
};
#define WORLD_DETAIL_LEVELS (int)(sizeof k_world_detail / sizeof k_world_detail[0])
/* Standard where the graphics card draws the game's meshes: keeping one 3D costs less there than building its impostor. */
static const world_detail_t k_standard_gpu_meshes = {
    1.5f, 128.0f, 144.0f, 50.0f, 300.0f, 1, 4.0f, 1, TERRAIN_PIXEL_TOL_480, TERRAIN_PIXEL_TOL_FAR_480, ENGINE_FAR_CLIP_MAX,
    1.1f, ENGINE_PIPELINE_HEAP_SCALE, TERRAIN_HEAP_SCALE
};
static int s_world_configured, s_world_effective, s_world_gpu_meshes;

static int world_detail_level(int level) {
    return level < 0 ? 0 : level >= WORLD_DETAIL_LEVELS ? WORLD_DETAIL_LEVELS - 1 : level;
}

const world_detail_t* world_detail_params(int level) {
    level = world_detail_level(level);
    return level == 0 && s_world_gpu_meshes ? &k_standard_gpu_meshes : &k_world_detail[level];
}

void engine_world_detail_set_gpu_meshes(int on) { s_world_gpu_meshes = on != 0; }

void engine_world_detail_set(int level) { s_world_configured = s_world_effective = world_detail_level(level); }

void engine_world_detail_lower(int level) {
    int to = world_detail_level(level);
    if (to < s_world_effective) s_world_effective = to;
}

int engine_world_detail_configured(void) { return s_world_configured; }

int engine_world_detail_effective(void) { return s_world_effective; }

const world_detail_t* engine_world_detail(void) { return world_detail_params(s_world_effective); }

int world_detail_capacity_exceeded(unsigned polygons, unsigned capacity) {
    return capacity && (float)polygons >= WORLD_DETAIL_CAPACITY_SHARE * (float)capacity;
}

engine_heap_t engine_heap_for(uint32_t bytes) {
    const unsigned terrain = k_world_detail[s_world_configured].terrain_heap_scale,
                   scene = k_world_detail[s_world_configured].scene_heap_scale;
    const engine_heap_t k[] = {
        { 1758600u, 0, 0, terrain },           /* CQuadRootTIN::AllocMemory(15000) */
        { 543400u, 0, 0, terrain },            /* NMultiResolution's scaling arrays (22000 nodes) */
        { 160000u, 0, 0, terrain },            /* CPolyIterator's 40000 triangles */
        { 0x30D400u, GVA(0x00732EFC), 80000u, scene }, /* darvVertices: 80000 x 0x28 */
        { 0x0004E200u, GVA(0x00732F4C), 80000u, scene }, /* daprvVertices: 80000 x 4 */
        { 0x0025D780u, GVA(0x00732F34), 20000u, scene }, /* darpolyPolygons: 20000 x 0x7C */
        { 0x00013880u, GVA(0x00732F1C), 20000u, scene }, /* darppolyPolygons: 20000 x 4 */
    };
    engine_heap_t none = { bytes, 0, 0, 1 };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (k[i].bytes == bytes) return k[i];
    return none;
}

const char* engine_heap_name(uint32_t bytes) {
    static const struct {
        uint32_t bytes;
        const char* name;
    } k[] = { { 0x2000000u, "the heap of loaded meshes" }, { 2048u * 40u, "the mesh builder's polygons" }, { 32768u * 4u, "the mesh builder's vertex pointers" }, { 8192u * 32u, "the mesh builder's vertices" },
              { 8192u * 12u, "the mesh builder's points" }, { 2048u * 4u, "the mesh builder's surfaces" }, { 1758600u, "the terrain's nodes" }, { 996520u, "the nodes of the terrain's queries" },
              { 543400u, "the terrain's scaling arrays" }, { 160000u, "the terrain's triangles" }, { 4000u, "the terrain's query rectangles" }, { 0x30D400u, "the scene's vertices" },
              { 0x4E200u, "the scene's vertex pointers" }, { 0x25D780u, "the scene's polygons" }, { 0x13880u, "the scene's polygon pointers" }, { 0x1000000u, "a 16 MB heap of objects" }, { 0x800000u, "the picture loader's heap" },
              { 0x100000u, "the occlusion's heap" } };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++)
        if (k[i].bytes == bytes) return k[i].name;
    return "a heap of the engine";
}

uint32_t engine_heap_overflow(uint32_t pv, uint32_t bytes, uint32_t end) {
    const uint32_t room = pv < end ? end - pv : 0;
    return bytes > room ? bytes - room : 0;
}

/* The bytes to reserve, the engine's `bytes` times `scale` being what any session gets. */
uint32_t engine_session_heap_bytes(engine_session_t* session, uint32_t bytes, unsigned scale) {
    static const uint32_t k_mesh[] = { 2048u * 40u, 32768u * 4u, 8192u * 32u, 8192u * 12u, 8192u * 12u, 2048u * 4u };
    /* Trespasser CE's ExtraTerrainNodes: to the tree, the query's tree, the scaling arrays and the iterator. */
    static const struct {
        uint32_t bytes, nodes, for_each_thousand;
    } k_terrain[] = { { 1758600u, 15000u, 1000u }, { 996520u, 7000u, 500u }, { 543400u, 22000u, 1500u }, { 160000u, 22000u, 1000u } };
    const unsigned steps = sizeof k_mesh / sizeof k_mesh[0];
    if (!session->custom_level) return bytes * scale;
    if (session->mesh_step >= steps || bytes != k_mesh[session->mesh_step]) session->mesh_step = 0;
    if (bytes == k_mesh[session->mesh_step]) {
        session->mesh_step++;
        return bytes * (session->mesh_faces > ENGINE_MESH_FACES ? (session->mesh_faces + ENGINE_MESH_FACES - 1u) / ENGINE_MESH_FACES : 1u);
    }
    if (bytes == ENGINE_MESH_HEAP_BYTES && session->mesh_heap_mb > (bytes >> 20)) return session->mesh_heap_mb << 20;
    for (size_t i = 0; i < sizeof k_terrain / sizeof k_terrain[0]; i++) {
        const unsigned nodes = k_terrain[i].nodes + session->extra_terrain_nodes * k_terrain[i].for_each_thousand;
        const unsigned wanted = (nodes + k_terrain[i].nodes - 1u) / k_terrain[i].nodes;
        if (bytes == k_terrain[i].bytes) return bytes * (wanted > scale ? wanted : scale);
    }
    return bytes * scale;
}

uint32_t engine_heap_commit_bytes(uint32_t pv, uint32_t bytes, uint32_t reservation_end, uint32_t page) {
    uint32_t want = (bytes + page - 1u) & ~(page - 1u);
    if (pv >= reservation_end) return 0;
    if (want <= reservation_end - pv) return bytes;
    return (reservation_end - pv) & ~(page - 1u);
}

float engine_cull_distance(float radius, float max_at, float scale, float cap) {
    float r = radius < ENGINE_CULL_MAX_RADIUS ? radius : ENGINE_CULL_MAX_RADIUS;
    float d = r * max_at * scale / ENGINE_CULL_MAX_RADIUS;
    if (d < ENGINE_CULL_MIN) d = ENGINE_CULL_MIN;
    if (d > cap) d = cap;
    return d + radius;
}

float engine_object_cull_combined(int modern) {
    const float scale = engine_world_detail()->object_distance_scale;
    return modern ? scale * scale : 1.0f;
}

float engine_far_clip_limit(float level_far_clip) {
    const float reach = engine_world_detail()->far_reach;
    return level_far_clip > 0.0f && level_far_clip < reach ? level_far_clip : reach;
}

float engine_view_pixels_per_metre(float view_height, float tan_half_height) {
    if (!(view_height > 0.0f) || !(tan_half_height > 0.0f)) return ENGINE_PIXELS_PER_METRE_DEFAULT;
    return view_height * 0.5f / tan_half_height;
}

static float positive_or_one(float v) { return v > 0.0f && v < 1e6f ? v : 1.0f; }

static float distance_at_pixels(float radius, float pixels_per_metre, float cache_mul, float pixels) {
    const world_detail_t* w = engine_world_detail();
    float mul = positive_or_one(cache_mul), ppm = pixels_per_metre > 0.0f ? pixels_per_metre
                                                                          : ENGINE_PIXELS_PER_METRE_DEFAULT;
    float scale = w->impostor_switch_px / pixels;
    float d = (radius > 0.0f ? 2.0f * radius * ppm / pixels : 0.0f) * mul;
    if (d < w->full_3d_min * scale) d = w->full_3d_min * scale;
    if (d > w->full_3d_max * scale) d = w->full_3d_max * scale;
    if (d < ENGINE_CACHE_DISTANCE_ORIGINAL * mul) d = ENGINE_CACHE_DISTANCE_ORIGINAL * mul;
    return d;
}

float engine_full_3d_distance(float radius, float pixels_per_metre, float cache_mul) {
    return distance_at_pixels(radius, pixels_per_metre, cache_mul, engine_world_detail()->impostor_switch_px);
}

float engine_return_3d_distance(float radius, float pixels_per_metre, float cache_mul) {
    return distance_at_pixels(radius, pixels_per_metre, cache_mul, engine_world_detail()->impostor_return_px);
}

engine_part_kind_t engine_partition_kind(uint32_t vtable) {
    if (vtable == VTABLE_PARTITION || vtable == VTABLE_PARTITION_SPACE || vtable == VTABLE_PARTITION_SPACE_QUERY)
        return ENGINE_PART_SPATIAL;
    if (vtable == VTABLE_INSTANCE || vtable == VTABLE_TERRAIN_OBJECT) return ENGINE_PART_STATIC;
    return ENGINE_PART_ENTITY;
}

float engine_cache_min_distance_held(int modern, engine_part_kind_t kind, float radius, float pixels_per_metre,
                                     float cache_mul, int impostor_now) {
    if (!modern || (kind == ENGINE_PART_ENTITY && !engine_world_detail()->entities_modern))
        return ENGINE_CACHE_DISTANCE_ORIGINAL;
    return (impostor_now ? engine_return_3d_distance(radius, pixels_per_metre, cache_mul)
                         : engine_full_3d_distance(radius, pixels_per_metre, cache_mul)) /
           positive_or_one(cache_mul);
}

float engine_cache_min_distance(int modern, engine_part_kind_t kind, float radius, float pixels_per_metre, float cache_mul) {
    return engine_cache_min_distance_held(modern, kind, radius, pixels_per_metre, cache_mul, 0);
}

float engine_projected_pixels(float radius, float distance_sqr, float pixels_per_metre) {
    float ppm = pixels_per_metre > 0.0f ? pixels_per_metre : ENGINE_PIXELS_PER_METRE_DEFAULT;
    if (!(distance_sqr > 0.0f)) return 1e30f;
    return 2.0f * radius * ppm / sqrtf(distance_sqr);
}

int engine_projected_cull(engine_part_kind_t kind, int uses_mesh, float radius, float distance_sqr,
                          float pixels_per_metre) {
    if (kind != ENGINE_PART_STATIC || !uses_mesh || !(radius > 0.0f)) return 0;
    return engine_projected_pixels(radius, distance_sqr, pixels_per_metre) < ENGINE_CULL_PIXELS;
}

static unsigned frame_slot(uint32_t key, unsigned size) { return (key * 2654435761u) & (size - 1u); }

#define IMPOSTOR_PROBES 32u

static int impostor_recent(const engine_impostor_state_t* e, uint32_t frame) {
    return e->key && frame - e->seen <= ENGINE_IMPOSTOR_STATE_FRAMES;
}

static engine_impostor_state_t* impostor_slot(engine_impostor_state_t* t, unsigned size, uint32_t key, uint32_t frame,
                                              int insert) {
    engine_impostor_state_t* free_slot = NULL;
    unsigned i = frame_slot(key, size);
    for (unsigned n = 0; n < IMPOSTOR_PROBES && n < size; n++, i = (i + 1u) & (size - 1u)) {
        if (t[i].key == key) return &t[i];
        if (!free_slot && (!t[i].key || !impostor_recent(&t[i], frame))) free_slot = &t[i];
        if (!t[i].key) break;
    }
    if (!insert || !free_slot) return NULL;
    memset(free_slot, 0, sizeof *free_slot);
    free_slot->key = key;
    free_slot->seen = frame - ENGINE_IMPOSTOR_STATE_FRAMES - 1u;
    return free_slot;
}

int engine_impostor_held(const engine_impostor_state_t* t, unsigned size, uint32_t key, uint32_t frame) {
    const engine_impostor_state_t* e = key ? impostor_slot((engine_impostor_state_t*)t, size, key, frame, 0) : NULL;
    return e && impostor_recent(e, frame) && e->impostor;
}

int engine_impostor_known(const engine_impostor_state_t* t, unsigned size, uint32_t key, uint32_t frame) {
    const engine_impostor_state_t* e = key ? impostor_slot((engine_impostor_state_t*)t, size, key, frame, 0) : NULL;
    return e && impostor_recent(e, frame);
}

engine_impostor_change_t engine_impostor_note(engine_impostor_state_t* t, unsigned size, uint32_t key, uint32_t frame,
                                              int impostor, uint32_t* since) {
    engine_impostor_state_t* e = key ? impostor_slot(t, size, key, frame, 1) : NULL;
    engine_impostor_change_t change;
    *since = 0;
    if (!e) return ENGINE_IMPOSTOR_SAME;
    impostor = impostor != 0;
    if (!impostor_recent(e, frame))
        change = impostor ? ENGINE_IMPOSTOR_BECAME : ENGINE_IMPOSTOR_SAME;
    else
        change = e->impostor == impostor ? ENGINE_IMPOSTOR_SAME
                 : impostor               ? ENGINE_IMPOSTOR_BECAME
                                          : ENGINE_IMPOSTOR_DROPPED;
    if (change != ENGINE_IMPOSTOR_SAME) {
        if (e->changed) *since = frame - e->changed;
        e->changed = frame;
    }
    e->impostor = impostor;
    e->seen = frame;
    return change;
}

void engine_frame_set_add(engine_frame_slot_t* slots, unsigned size, uint32_t key, uint32_t frame) {
    unsigned i = frame_slot(key, size);
    for (unsigned n = 0; n < size; n++, i = (i + 1u) & (size - 1u))
        if (slots[i].frame != frame || slots[i].key == key) {
            slots[i].key = key;
            slots[i].frame = frame;
            return;
        }
}

int engine_frame_set_has(const engine_frame_slot_t* slots, unsigned size, uint32_t key, uint32_t frame) {
    unsigned i = frame_slot(key, size);
    for (unsigned n = 0; n < size; n++, i = (i + 1u) & (size - 1u)) {
        if (slots[i].frame != frame) return 0;
        if (slots[i].key == key) return 1;
    }
    return 0;
}

engine_size_t engine_size_class(float radius) {
    if (radius < 1.0f) return ENGINE_SIZE_SMALL;
    if (radius < 4.0f) return ENGINE_SIZE_MEDIUM;
    if (radius < 10.0f) return ENGINE_SIZE_LARGE;
    return ENGINE_SIZE_LANDMARK;
}

cache_refusal_t engine_cache_refusal(const engine_partition_t* p, const engine_cache_settings_t* c, float distance_sqr) {
    float mul = p->cache_mul;
    if (!(p->flags & PARTITION_CACHEABLE))
        return (p->flags & PARTITION_CACHE_NEVER) ? CACHE_REFUSED_CACHE_NEVER : CACHE_REFUSED_NOT_CACHEABLE;
    if (p->flags & PARTITION_SIMPLE_OBJECT) return CACHE_REFUSED_SIMPLE_OBJECT;
    if (p->flags & PARTITION_ALWAYS_FACE) return CACHE_REFUSED_FACES_CAMERA;
    if (p->no_cache_until >= p->frame) return CACHE_REFUSED_MOVING;
    if (!(p->flags & PARTITION_CACHEABLE_VOLUME)) return CACHE_REFUSED_VOLUME;
    if ((c->hardware ? 4.0f : 2.5f) * p->sphere_sqr > distance_sqr) return CACHE_REFUSED_TOO_CLOSE;
    if (p->cylinder_sqr * c->max_accept_cylinder * mul > distance_sqr) return CACHE_REFUSED_TOO_BIG;
    if (!(p->flags & PARTITION_USES_MESH) &&
        (distance_sqr < 625.0f || !(p->area_efficiency_sqr < c->area_threshold_sqr * distance_sqr)))
        return CACHE_REFUSED_GROUP;
    if (sqrtf(distance_sqr) + sqrtf(p->cylinder_sqr) < c->min_distance * mul) return CACHE_REFUSED_3D_DISTANCE;
    return CACHE_REFUSED_PARALLAX;
}

int engine_refusal_holds_parts(cache_refusal_t reason) {
    return reason == CACHE_REFUSED_TOO_CLOSE || reason == CACHE_REFUSED_TOO_BIG || reason == CACHE_REFUSED_3D_DISTANCE ||
           reason == CACHE_REFUSED_PARALLAX;
}

const char* engine_cache_refusal_name(cache_refusal_t reason) {
    static const char* const names[CACHE_REFUSED_COUNT] = {
        "not cacheable (animated, alpha colour, backdrop, water or such a part)", "CacheNever (level)",
        "simple object", "faces the camera", "volume not cacheable", "moving",
        "too close (sphere)", "too big on screen (cylinder)", "group not worth one impostor", "within the 3D distance",
        "parallax (shear)",
    };
    return reason >= 0 && reason < CACHE_REFUSED_COUNT ? names[reason] : "?";
}

int engine_cache_never_lifted(int modern, uint32_t vtable, uint32_t flags) {
    return modern && vtable == VTABLE_INSTANCE && (flags & PARTITION_CACHE_NEVER) != 0;
}

int engine_cache_group_objects(int modern, int game_value) {
    return modern && game_value < ENGINE_CACHE_GROUP_OBJECTS_MODERN ? ENGINE_CACHE_GROUP_OBJECTS_MODERN : game_value;
}

unsigned engine_texture_budget_mb(unsigned game_mb, int modern, int fixed_split) {
    if (!modern || game_mb != ENGINE_TEXTURE_MB_ORIGINAL) return game_mb;
    return fixed_split ? ENGINE_TEXTURE_MB_MODERN : ENGINE_TEXTURE_MB_SAFE;
}

unsigned engine_texture_budget_request(const char* value) {
    static const unsigned allowed[] = { 96u, 128u, 192u, 256u, 384u, 512u };
    unsigned mb = 0;
    if (!value || !*value) return 0;
    for (; *value; value++) {
        if (*value < '0' || *value > '9' || mb > 1000u) return 0;
        mb = mb * 10u + (unsigned)(*value - '0');
    }
    for (size_t i = 0; i < sizeof allowed / sizeof allowed[0]; i++)
        if (mb == allowed[i]) return mb;
    return 0;
}

static int32_t wrap32(int64_t v) { return (int32_t)(uint32_t)(uint64_t)v; }

static int32_t engine_pool(int32_t free_bytes) {
    if (free_bytes < 0x600000) return 0x80000;
    return free_bytes >= 0x1200000 ? 0x1C0000 : 0x120000;
}

static int32_t clamp32(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }

int32_t engine_image_cache_bytes(int32_t total, int fixed_split) {
    int64_t share = (int64_t)total * 40 / 100, cap = (int64_t)ENGINE_IMAGE_CACHE_KB_MAX * 1024;
    if (!fixed_split) return wrap32((int64_t)total * 40) / 100;
    return (int32_t)(share > cap ? cap : share);
}

void engine_agp_marks(int32_t bytes, int32_t* allocated, int32_t* low_water_85, int32_t* high_water_95) {
    *allocated = bytes;
    *low_water_85 = (int32_t)((int64_t)bytes * 85 / 100);
    *high_water_95 = (int32_t)((int64_t)bytes * 95 / 100);
    if (*low_water_85 < 0x40000) *allocated = *low_water_85 = *high_water_95 = 0;
}

engine_texture_layout_t engine_texture_layout(unsigned budget_mb, uint32_t free_video_memory, int fixed_split) {
    engine_texture_layout_t l;
    uint32_t wanted = budget_mb << 20;
    int32_t free_bytes = (int32_t)(wanted <= free_video_memory ? wanted : free_video_memory);
    int64_t cache_product, cache_limit, regular_85, regular_95;
    memset(&l, 0, sizeof l);
    l.total = free_bytes - engine_pool(free_bytes);
    cache_product = (int64_t)l.total * 40;
    l.image_cache = engine_image_cache_bytes(l.total, fixed_split);
    l.water = (clamp32(l.total / 40, 0x60000, 0x100000) >> 10) << 10;
    l.terrain = (clamp32(l.total / 9, 0x140000, 0x1E0000) >> 10 << 10) / 0x8000 * 0x8000;
    l.regular = l.total - 0x20000 - engine_pool(l.total) - l.image_cache - l.water - l.terrain;
    if (l.regular <= 0x280000) l.regular = 0x280000;
    regular_85 = (int64_t)l.regular * 85;
    regular_95 = (int64_t)l.regular * 95;
    cache_limit = (int64_t)(l.image_cache >> 10) * 95 * 1024; /* CRenderCache::SetTextureMemSize 0x00547790 */
    if (fixed_split) {
        int32_t allocated;
        engine_agp_marks(l.regular, &allocated, &l.low_water_85, &l.high_water_95);
        l.overflow = cache_limit != wrap32(cache_limit);
    } else {
        l.low_water_85 = wrap32(regular_85) / 100;
        l.high_water_95 = wrap32(regular_95) / 100;
        l.overflow = cache_product != wrap32(cache_product) || regular_85 != wrap32(regular_85) ||
                     regular_95 != wrap32(regular_95) || cache_limit != wrap32(cache_limit);
    }
    l.accepted = l.low_water_85 >= 0x40000;
    return l;
}

int32_t engine_regular_texture_bytes(const engine_texture_layout_t* layout, int modern_terrain) {
    int32_t terrain = (int32_t)(ENGINE_TERRAIN_TEXTURE_KB_MODERN * 1024u);
    if (!modern_terrain || terrain <= layout->terrain) return layout->regular;
    return layout->regular - (terrain - layout->terrain) > 0x280000 ? layout->regular - (terrain - layout->terrain)
                                                                      : 0x280000;
}

unsigned engine_impostor_pages(unsigned cache_kb, unsigned dim) {
    unsigned page_kb = dim * dim * 2u / 1024u;
    return page_kb ? cache_kb / page_kb : 0u;
}

uint32_t engine_texture_dim_policy(int modern) { return modern ? ENGINE_TEX_DIM_MODERN : 0u; }

int scene_fog_clear(int32_t* bands, float* values, unsigned count, float* terrain_start) {
    if (!count || (!bands[count - 1] && values[count - 1] == 0.0f && *terrain_start == SCENE_FOG_NEVER)) return 0;
    memset(bands, 0, count * sizeof *bands);
    memset(values, 0, count * sizeof *values);
    *terrain_start = SCENE_FOG_NEVER;
    return 1;
}

uint32_t engine_terrain_shadow_kb(uint32_t page_px) {
    uint32_t kb = page_px <= 1024u ? ENGINE_TERRAIN_SHADOW_PAGES * page_px * page_px * 2u / 1024u : 0u;
    return kb > ENGINE_TERRAIN_SHADOW_KB_ORIGINAL ? kb : ENGINE_TERRAIN_SHADOW_KB_ORIGINAL;
}

int terrain_shadow_pool_call(const uint8_t* code, uint32_t code_va, uint32_t size, uint32_t* pool_va,
                             uint32_t* alloc_va) {
    static const uint8_t k_args[] = { 0x6A, 0x00, 0x52, 0x68, 0x00, 0x00, 0x80, 0x3F,
                                      0x6A, 0x00, 0x68, 0x00, 0x00, 0x08, 0x00, 0xE8 };
    const uint32_t mov = 6, args = sizeof k_args, call = mov + args + 4;
    for (uint32_t at = 0; at + call <= size; at++) {
        int32_t rel;
        if (code[at] != 0x8B || code[at + 1] != 0x0D || memcmp(code + at + mov, k_args, args)) continue;
        memcpy(pool_va, code + at + 2, 4);
        memcpy(&rel, code + at + mov + args, 4);
        *alloc_va = code_va + at + call + (uint32_t)rel;
        return 1;
    }
    return 0;
}

int registry_subtitles_migration(int marker_present, int value_present, uint32_t value, uint32_t* replacement) {
    if (marker_present || !value_present || value) return 0;
    *replacement = REGISTRY_SUBTITLES_ON;
    return 1;
}

int screen_size_key_dropped(unsigned vk, int gameplay) { return gameplay && (vk == 0xBBu || vk == 0xBDu); }

int registry_view_margin_name(const char* name) {
    return name && (!_stricmp(name, "XView") || !_stricmp(name, "YView"));
}

uint32_t engine_render_quality_policy(int hardware, int value_stored) {
    return hardware && !value_stored ? ENGINE_RENDER_QUALITY_TOP : 0u;
}

uint32_t engine_gamma_level(uint32_t stored) { return stored > ENGINE_GAMMA_TOP ? ENGINE_GAMMA_TOP : stored; }

int engine_ramp_reserved(float scale, float offset, float start) { return scale * start + offset >= 0.999f; }

int engine_ramp_reserve(float* scale, float* offset, float start, uint32_t rows) {
    const float n = (float)rows, first = *scale * start + *offset, last = *scale + *offset;
    if (rows < 2u || !(start > 0.0f && start < 1.0f)) return 0;
    if (!(first > -0.5f && first < 0.5f) || !(last > n - 1.0f && last < n + 0.5f)) return 0;
    *scale *= (n - 1.0f) / n;
    *offset = *offset * (n - 1.0f) / n + 1.0f;
    return 1;
}

float engine_ramp_brightness(uint32_t level, uint32_t rows, float start) {
    float light;
    if (rows < 2u) return 1.0f;
    light = level > 1u ? (float)(level - 1u) / (float)(rows - 1u) : 0.0f;
    return start + (light > 1.0f ? 1.0f : light) * (1.0f - start);
}

uint16_t engine_scale_pixel(uint16_t pixel, const uint8_t channels[6], float scale) {
    uint32_t out = pixel;
    for (int i = 0; i < 6; i += 2) {
        uint32_t mask, value;
        if (channels[i] > 15u || channels[i + 1] > 7u) return pixel;
        mask = 0xFFu >> channels[i + 1];
        value = (uint32_t)((float)((pixel >> channels[i]) & mask) * scale + 0.5f);
        out = (out & ~(mask << channels[i])) | (value > mask ? mask : value) << channels[i];
    }
    return (uint16_t)out;
}

uint32_t engine_upload_clock(uint32_t start_tick, double elapsed_ms, double budget_ms) {
    return elapsed_ms <= budget_ms ? start_tick : start_tick + ENGINE_UPLOAD_MS_ORIGINAL + 1u;
}

double engine_upload_budget_ms(int previous_ran_out) {
    return previous_ran_out ? ENGINE_UPLOAD_BACKLOG_MS : ENGINE_UPLOAD_BUDGET_MS;
}

terrain_settings_t terrain_modern_settings(terrain_settings_t level, float far_clip, float lines_scale) {
    terrain_settings_t used = level;
    float reach = engine_far_clip_limit(far_clip);
    if (level.distance_scale > 0.0f && reach / level.distance_scale > level.dynamic_texture_distance)
        used.dynamic_texture_distance = reach / level.distance_scale;
    if (lines_scale > 0.0f) {
        const world_detail_t* w = engine_world_detail();
        if (used.pixel_tolerance > w->terrain_tol_480 * lines_scale) used.pixel_tolerance = w->terrain_tol_480 * lines_scale;
        if (used.pixel_tolerance_far > w->terrain_tol_far_480 * lines_scale)
            used.pixel_tolerance_far = w->terrain_tol_far_480 * lines_scale;
    }
    if (used.pixel_tolerance_far < used.pixel_tolerance) used.pixel_tolerance_far = used.pixel_tolerance;
    return used;
}

int hardware_water_policy(int hardware_renderer, int value_stored, int software_water_requested) {
    if (!hardware_renderer || value_stored || software_water_requested) return -1;
    return 1;
}

static int base_name_is(const char* path, const char* name) {
    const char *base = path, *p;
    size_t n = strlen(name);
    for (p = path; *p; p++)
        if (*p == '\\' || *p == '/') base = p + 1;
    if (_strnicmp(base, name, n)) return 0;
    return !base[n] || !_stricmp(base + n, ".smk");
}

intro_video_t intro_video_of(const char* guest_name) {
    if (!guest_name) return INTRO_NONE;
    if (base_name_is(guest_name, "tpassintro")) return INTRO_STARTUP;
    if (base_name_is(guest_name, "newgame")) return INTRO_NEW_GAME;
    return INTRO_NONE;
}

const char* intro_video_name(intro_video_t video) {
    return video == INTRO_STARTUP ? "tpassintro.smk" : video == INTRO_NEW_GAME ? "newgame.smk" : "";
}

int is_ending_video(const char* guest_name) { return guest_name && base_name_is(guest_name, "win"); }

int skip_intro_applies(int enabled, intro_video_t video, int video_test_request) {
    return enabled && video != INTRO_NONE && !video_test_request;
}

static double single(double v) { return (double)(float)v; }

pelvis_mouth_t pelvis_mouth_clamps(float pos, float vel, float height, float bio_body_z, double knee, double low,
                                   double high) {
    double knees = single((double)height - knee), lowest = single(knees * low), highest = single(knees * high);
    pelvis_mouth_t m;
    m.pos = pos;
    m.vel = vel;
    if (!((double)m.pos >= lowest)) {
        m.pos = (float)lowest;
        m.vel = 0.0f;
    }
    if ((double)m.pos > highest) {
        m.pos = (float)highest;
        m.vel = 0.0f;
    }
    if (!(bio_body_z >= 0.0f) && m.vel > 0.0f) m.vel = 0.0f;
    return m;
}

float hand_frame_share(float multiplier) { return multiplier > 1.0f ? 1.0f - 1.0f / multiplier : 0.0f; }

static int finite3(const float v[3]) { return isfinite(v[0]) && isfinite(v[1]) && isfinite(v[2]); }

void hand_carrier_step(hand_carrier_t* c, float k, float dt, const float body_pos[3], const float body_vel[3],
                       float hand_pos[3], float hand_vel[3]) {
    float unexplained[3], miss = 0.0f;
    if (!(k > 0.0f && k < 1.0f) || !(dt > 0.0f) || !finite3(body_pos) || !finite3(body_vel) || !finite3(hand_pos) ||
        !finite3(hand_vel)) {
        c->valid = 0;
        return;
    }
    if (c->valid) {
        for (int i = 0; i < 3; i++) {
            unexplained[i] = body_pos[i] - c->body_pos[i] - c->body_vel[i] * c->dt;
            miss += unexplained[i] * unexplained[i];
        }
        if (miss <= HAND_CARRIER_JUMP_M * HAND_CARRIER_JUMP_M)
            for (int i = 0; i < 3; i++) {
                hand_pos[i] += k * unexplained[i];
                hand_vel[i] += k * (body_vel[i] - c->body_vel[i]);
            }
    }
    memcpy(c->body_pos, body_pos, sizeof c->body_pos);
    memcpy(c->body_vel, body_vel, sizeof c->body_vel);
    c->dt = dt;
    c->valid = 1;
}

void hand_damping_shift(float k, float sign, const float body_vel[3], float hand_vel[3]) {
    if (!(k > 0.0f)) return;
    for (int i = 0; i < 3; i++) hand_vel[i] += sign * 0.25f * k * body_vel[i];
}

int hand_passive(int hand_phase, int holding, float arm_urgency) {
    return hand_phase == 0 && holding == 0 && !(arm_urgency > 0.0f);
}

#define HAND_SEEN_DAMPING 1.25f

void hand_follow_enter(hand_follow_t* f, int passive, const float body_pos[3], const float body_vel[3],
                       float hand_pos[3], float hand_vel[3]) {
    float d[3], moved = 0.0f;
    int finite = finite3(body_pos) && finite3(body_vel) && finite3(hand_pos) && finite3(hand_vel);
    if (finite && f->valid) {
        for (int i = 0; i < 3; i++) {
            d[i] = body_pos[i] - f->body_pos[i];
            moved += d[i] * d[i];
        }
        if (f->passive && moved <= HAND_FOLLOW_JUMP_M * HAND_FOLLOW_JUMP_M)
            for (int i = 0; i < 3; i++) hand_pos[i] += d[i];
    }
    if (!finite || !passive) {
        if (f->passive && finite3(body_vel))
            for (int i = 0; i < 3; i++) hand_vel[i] += body_vel[i];
        f->valid = f->passive = 0;
        return;
    }
    if (!f->passive)
        for (int i = 0; i < 3; i++) hand_vel[i] -= body_vel[i];
    for (int i = 0; i < 3; i++) hand_vel[i] += HAND_SEEN_DAMPING * body_vel[i];
    memcpy(f->body_pos, body_pos, sizeof f->body_pos);
    memcpy(f->body_vel, body_vel, sizeof f->body_vel);
    f->valid = f->passive = 1;
}

void hand_follow_leave(const hand_follow_t* f, float hand_vel[3]) {
    if (!f->passive) return;
    for (int i = 0; i < 3; i++) hand_vel[i] -= HAND_SEEN_DAMPING * f->body_vel[i];
}

void hand_follow_world_velocity(const hand_follow_t* f, const float hand_vel[3], float out[3]) {
    for (int i = 0; i < 3; i++) out[i] = hand_vel[i] + (f->passive ? f->body_vel[i] : 0.0f);
}

void hand_follow_rebase(hand_follow_t* f, const float body_pos[3], const float body_vel[3], float hand_vel[3]) {
    for (int i = 0; i < 3; i++) hand_vel[i] = f->passive ? 0.0f : body_vel[i];
    if (!f->passive) return;
    memcpy(f->body_pos, body_pos, sizeof f->body_pos);
    memcpy(f->body_vel, body_vel, sizeof f->body_vel);
}

int hand_recovery_needed(float distance, float hand_limit) {
    float limit = isfinite(hand_limit) && hand_limit > 0.0f ? 2.0f * hand_limit : 0.0f;
    if (limit < HAND_RECOVERY_MIN_M) limit = HAND_RECOVERY_MIN_M;
    return !isfinite(distance) || distance > limit;
}

void hand_rest_position(const float body_pos[3], const float last_offset[3], int have_offset, float out[3]) {
    static const float hanging[3] = { 0.0f, 0.0f, -0.35f };
    const float* offset = have_offset && finite3(last_offset) ? last_offset : hanging;
    for (int i = 0; i < 3; i++) out[i] = body_pos[i] + offset[i];
}

int safemode_prompt_args(uint32_t func, uint32_t type, uint32_t title_id, uint32_t text_id) {
    return func == SAFEMODE_MSGBOX_HELPER && type == SAFEMODE_PROMPT_TYPE && title_id == SAFEMODE_PROMPT_TITLE &&
           text_id == SAFEMODE_PROMPT_TEXT;
}

static int is_wrapper(uint32_t va, const uint32_t* wrappers, unsigned wrapper_count) {
    for (unsigned w = 0; w < wrapper_count; w++)
        if (va == wrappers[w]) return 1;
    return 0;
}

uint32_t icall_ring_caller(const uint32_t* targets, const uint32_t* from, uint32_t next, unsigned size,
                           const uint32_t* wrappers, unsigned wrapper_count) {
    for (unsigned back = 1; back <= size && back <= next; back++) {
        unsigned k = (next - back) & (size - 1);
        if (is_wrapper(targets[k], wrappers, wrapper_count) && !is_wrapper(from[k], wrappers, wrapper_count))
            return from[k];
    }
    return 0;
}

const unsigned nc_part_dof[NC_PARTS] = { 0u, 7u, 14u, 25u, 46u, 53u };

float nc_next_velocity(float velocity, float acceleration, float dt) {
    return (float)((double)velocity + (double)acceleration * (double)dt);
}

void nc_vertical_response(float response[3]) { response[0] = response[1] = 0.0f; }

float nc_horizontal_velocity(float remembered, float now) {
    float change = now - remembered;
    return (change < 0.0f ? -change : change) > NC_VELOCITY_NOISE ? remembered : now;
}

void nc_vertical_kill(const float before[3], const float after[3], float out[3]) {
    out[0] = before[0];
    out[1] = before[1];
    out[2] = after[2];
}
