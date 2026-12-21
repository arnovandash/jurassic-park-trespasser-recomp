/* Issue #11: SDL's mouse buttons reach the hand. SDL events go through the SDL backend, user32 and its GetAsyncKeyState into
 * the game's own CInput read (0x005F80B0) and its input flush (0x004131D0), one game frame at a time, with the gamepad layer
 * around the read as in the game. Headless: SDL's dummy video driver and the virtual window backend. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "jpt_sync.h"
#include "linux_gamepad.h"
#include "linux_guest_ui.h"
#include "linux_mouse.h"
#include "linux_screen.h"
#include "linux_user32.h"
#include "linux_win32_harness.h"

void lifted_sub_004131D0(void);
void lifted_sub_005F80B0(void);

#define INPUT_FLUSH 0x004131D0u
#define CINPUT_READ 0x005F80B0u
#define IMAGE_DATA 0x00640000u
#define IMAGE_DATA_SIZE 0x00040000u
#define KEY_MAP 0x0066AE78u
#define GAME_WINDOW 0x0066E060u
#define THROW_KEY (KEY_MAP + 8u * 8u)
#define RADIANS_PER_COUNT 0x0064E82Cu
#define INVERT_FACTOR 0x00647608u
#define CI_ROTATE_X 0x0Cu
#define CI_ROTATE_Y 0x10u
#define CI_STATE 0x1Cu
#define CI_HIT 0x20u
#define WM_PAINT_ 0x000Fu
#define WM_LBUTTONDOWN_ 0x0201u
#define WM_LBUTTONUP_ 0x0202u
#define VK_F_ 0x46u
#define CENTRE_X 320
#define CENTRE_Y 240

typedef struct {
    uint32_t state, hit;
    float rotate_x, rotate_y;
    int downs, ups;
} frame_t;

static uint32_t s_cinput, s_msg;
static guest_ui_view_t s_view;
static lx_window_backend_t* s_sdl;
static pad_state_t s_pad;
static int s_pad_attached;

static int probe(guest_ui_view_t* out) {
    *out = s_view;
    return 1;
}

static void show(guest_ui_t ui, guest_wnd_t kind, unsigned depth) {
    memset(&s_view, 0, sizeof s_view);
    s_view.ui = ui, s_view.kind = kind, s_view.depth = depth, s_view.top_vtable = 0x00645C3Cu;
}

static void show_level(void) { show(GUEST_UI_GAMEPLAY, GUEST_WND_GAME, 1); }
static void show_pause(void) { show(GUEST_UI_DIALOG, GUEST_WND_INGAME_OPTIONS, 2); }

static int fake_init(void) { return 1; }
static void fake_quit(void) {}
static void fake_update(void) {}
static int fake_list(uint32_t* ids, int capacity) {
    if (!s_pad_attached || capacity < 1) return 0;
    ids[0] = 1;
    return 1;
}
static void* fake_open(uint32_t id) { return id == 1 ? &s_pad : NULL; }
static void fake_close(void* h) { (void)h; }
static void fake_read(void* h, pad_state_t* out) { *out = *(pad_state_t*)h; }
static void fake_info(void* h, lx_pad_info_t* out) {
    (void)h;
    memset(out, 0, sizeof *out);
    snprintf(out->name, sizeof out->name, "Fake pad");
    out->type = JPT_PAD_TYPE_XBOXONE;
}
static int fake_rumble(void* h, uint16_t low, uint16_t high, unsigned ms) {
    (void)h, (void)low, (void)high, (void)ms;
    return 0;
}
static const lx_pad_backend_t k_pad = { fake_init, fake_quit, fake_update, fake_list, fake_open, fake_close, fake_read, fake_info, fake_rumble };

static float rdf(uint32_t va) {
    const uint32_t bits = rd(va);
    float v;
    memcpy(&v, &bits, sizeof v);
    return v;
}

static void wrf(uint32_t va, float v) {
    uint32_t bits;
    memcpy(&bits, &v, sizeof bits);
    gp_write_u32(va, bits);
}

static int start_game(void) {
    static const lx_entry_t lifted[] = { { INPUT_FLUSH, lifted_sub_004131D0 }, { CINPUT_READ, lifted_sub_005F80B0 } };
    static const struct { uint32_t slot; const char* name; } imports[] = {
        { 0x00645360u, "GetCursorPos" },  { 0x00645384u, "PeekMessageA" },   { 0x006453D4u, "GetAsyncKeyState" },
        { 0x006453D8u, "GetClientRect" }, { 0x006453DCu, "ClientToScreen" }, { 0x006453E0u, "SetCursorPos" },
    };
    /* The key map as shipped: virtual key, command. */
    static const uint32_t key_map[30] = { 0x01, 0x40, 0x02, 0x80, 0x10, 0x10, 0x11, 0x08, 0x20, 0x20, 0x51, 0x01,
                                          0x5A, 0x02, 0x45, 0x100, 0x46, 0x400, 0x52, 0x200, 0x57, 0x01000000,
                                          0x53, 0x02000000, 0x58, 0x04000000, 0x41, 0x08000000, 0x44, 0x10000000 };
    static uint16_t pixels[640 * 480];
    uint32_t wc[10] = { 8, FAKE_WNDPROC, 0, 0, 0x00400000u, 0, 0, 0, 0, 0 }, name;
    lx_frame_t f;
    lx_spine_add_table((lx_table_t){ lifted, 2 });
    if (gm_alloc_pages(IMAGE_DATA, IMAGE_DATA_SIZE, "game data") != IMAGE_DATA) return 0;
    for (unsigned i = 0; i < sizeof imports / sizeof imports[0]; i++) {
        const uint32_t thunk = hle_resolve("user32.dll", imports[i].name, 0, NULL);
        if (!thunk) return 0;
        gp_write_u32(imports[i].slot, thunk);
    }
    gp_copy_out(KEY_MAP, key_map, sizeof key_map);
    wrf(RADIANS_PER_COUNT, 0.005f);
    wrf(INVERT_FACTOR, -1.0f);

    name = put_string(g_scratch, "DWI - Trespasser");
    wc[9] = name;
    gp_copy_out(g_scratch + 0x100, wc, sizeof wc);
    U32(RegisterClassA, 1, g_scratch + 0x100);
    U32(CreateWindowExA, 12, 0u, name, put_string(g_scratch + 0x200, "Trespasser"), 0x90080000u, 0u, 0u, 640u, 480u, 0u, 0u, 0x00400000u, 0u);
    s_msg = g_scratch + 0x800;
    s_cinput = g_scratch + 0x1000;
    gp_write_u32(s_cinput, lx_user32_main_window());
    gp_write_u32(GAME_WINDOW, lx_user32_main_window());

    lx_screen_set_mode(640, 480, 16);
    memset(&f, 0, sizeof f);
    f.pixels = pixels, f.width = 640, f.height = 480, f.pitch = 1280, f.format = LX_PF_RGB565;
    lx_screen_present(&f);
    lx_virtual_resize(640, 480);
    return lx_user32_main_window() != 0 && lx_screen_window_is_open();
}

static int start_sdl(void) {
    lx_window_desc_t d;
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    memset(&d, 0, sizeof d);
    d.title = "hand", d.client_w = 640, d.client_h = 480, d.resizable = 1;
    s_sdl = lx_sdl_backend();
    if (!s_sdl->open(s_sdl, &d)) return 0;
    SDL_PumpEvents();
    SDL_FlushEvents(SDL_EVENT_FIRST, SDL_EVENT_LAST);
    return 1;
}

/* An SDL button event as the SDL backend translates it, waiting in the window's queue for the game's pump. */
static void sdl_button(uint8_t button, int down, float x, float y) {
    SDL_Event e;
    lx_event_t ev;
    memset(&e, 0, sizeof e);
    e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.button = button, e.button.down = down != 0, e.button.x = x, e.button.y = y;
    SDL_PushEvent(&e);
    memset(&ev, 0, sizeof ev);
    for (int i = 0; i < 16 && ev.kind != LX_EV_MOUSE_BUTTON; i++) s_sdl->next_event(s_sdl, 0, &ev);
    CHECK(ev.kind == LX_EV_MOUSE_BUTTON, "SDL button %d, down %d, reaches the window layer", button, down);
    if (ev.kind == LX_EV_MOUSE_BUTTON) lx_virtual_queue_event(&ev);
}

static void button(uint8_t which, int down) { sdl_button(which, down, CENTRE_X, CENTRE_Y); }

static void motion(float dx, float dy) {
    const lx_event_t ev = { .kind = LX_EV_MOUSE_MOVE, .relative = 1, .dx = dx, .dy = dy };
    lx_virtual_queue_event(&ev);
}

static void key(uint32_t vk, int down) {
    const lx_event_t ev = { .kind = LX_EV_KEY, .vk = vk, .down = down };
    lx_virtual_queue_event(&ev);
}

static void focus(int gained) {
    const lx_event_t ev = { .kind = LX_EV_FOCUS, .down = gained };
    lx_virtual_queue_event(&ev);
}

static void pump(frame_t* f) {
    for (int i = 0; i < 64 && U32(PeekMessageA, 5, s_msg, 0u, 0u, 0u, 1u) == 1; i++) {
        const uint32_t message = rd(s_msg + 4);
        if (message == WM_PAINT_) U32(ValidateRect, 2, rd(s_msg), 0u);
        f->downs += message == WM_LBUTTONDOWN_ || message == WM_LBUTTONDOWN_ + 2u;
        f->ups += message == WM_LBUTTONUP_;
    }
}

static void menu_frame(void) {
    frame_t f;
    memset(&f, 0, sizeof f);
    pump(&f);
}

static void original_read(void) { lx_call_guest(CINPUT_READ, LX_THISCALL, 0, NULL, s_cinput, NULL); }

static void flush_input(void) {
    const uint32_t recentre = 1;
    lx_call_guest(INPUT_FLUSH, LX_CDECL, 1, &recentre, 0, NULL);
}

static frame_t game_frame(void) {
    frame_t f;
    memset(&f, 0, sizeof f);
    pump(&f);
    lx_gamepad_read_around(s_cinput, original_read);
    f.state = rd(s_cinput + CI_STATE), f.hit = rd(s_cinput + CI_HIT);
    f.rotate_x = rdf(s_cinput + CI_ROTATE_X), f.rotate_y = rdf(s_cinput + CI_ROTATE_Y);
    return f;
}

static int near_to(float a, float b) { return fabsf(a - b) < 0.0001f; }

static int idle(const frame_t* f) { return !f->state && !f->hit && near_to(f->rotate_x, 0.0f) && near_to(f->rotate_y, 0.0f); }

/* 0 nothing logged, 1 the press, 3 the press and the game's read of it. */
static int click_log(void) {
    lx_mouse_snapshot_t m;
    lx_mouse_snapshot(&m);
    return m.left_press_logged | m.left_read_logged << 1;
}

static void enter_level(void) {
    frame_t f;
    show_level();
    game_frame();
    f = game_frame();
    CHECK(idle(&f), "the level starts with no command and no motion (state 0x%X, hit 0x%X)", f.state, f.hit);
}

static void test_hold_and_move(void) {
    frame_t f;
    CHECK(click_log() == 0, "no click is logged before the first (%d)", click_log());
    button(SDL_BUTTON_LEFT, 1);
    menu_frame();
    CHECK(click_log() == 1, "the press is logged when it arrives (%d)", click_log());
    button(SDL_BUTTON_LEFT, 0);
    game_frame();
    CHECK(click_log() == 3, "and the game's read of it (%d)", click_log());
    game_frame();
    button(SDL_BUTTON_LEFT, 1);
    f = game_frame();
    CHECK(f.state == JPT_CMD_HAND && f.hit == JPT_CMD_HAND, "the left button is Move Hand, newly pressed (state 0x%X, hit 0x%X)", f.state, f.hit);
    CHECK(f.downs == 1 && !f.ups, "with one WM_LBUTTONDOWN (%d)", f.downs);
    for (int i = 0; i < 5; i++) {
        motion(8.0f, -3.0f);
        f = game_frame();
        CHECK(f.state == JPT_CMD_HAND && !f.hit && !f.downs, "frame %d: held, not pressed again (state 0x%X, hit 0x%X)", i, f.state, f.hit);
        CHECK(near_to(f.rotate_x, 0.04f) && near_to(f.rotate_y, 0.015f), "frame %d: the motion comes with Move Hand (%f, %f)", i, f.rotate_x, f.rotate_y);
    }
    button(SDL_BUTTON_LEFT, 0);
    f = game_frame();
    CHECK(idle(&f) && f.ups == 1, "the release ends Move Hand with one WM_LBUTTONUP (state 0x%X, %d)", f.state, f.ups);
}

static void test_click_between_reads(void) {
    frame_t f;
    button(SDL_BUTTON_LEFT, 1);
    button(SDL_BUTTON_LEFT, 0);
    f = game_frame();
    CHECK(f.state == JPT_CMD_HAND && f.hit == JPT_CMD_HAND, "a click shorter than a frame is one frame of Move Hand (state 0x%X, hit 0x%X)", f.state, f.hit);
    f = game_frame();
    CHECK(idle(&f), "and no more (state 0x%X)", f.state);
    key('E', 1);
    key('E', 0);
    f = game_frame();
    CHECK(f.hit == JPT_CMD_STOW, "a key tapped between two reads too (hit 0x%X)", f.hit);
    f = game_frame();
    CHECK(idle(&f), "once (state 0x%X)", f.state);
}

static void test_other_buttons(void) {
    frame_t f;
    button(SDL_BUTTON_LEFT, 1);
    button(SDL_BUTTON_RIGHT, 1);
    f = game_frame();
    CHECK(f.state == (JPT_CMD_HAND | JPT_CMD_GRAB), "the right button grabs while the left moves the hand (state 0x%X)", f.state);
    button(SDL_BUTTON_LEFT, 0);
    f = game_frame();
    CHECK(f.state == JPT_CMD_GRAB && !f.hit, "and stays held on its own (state 0x%X)", f.state);
    button(SDL_BUTTON_RIGHT, 0);
    gp_write_u32(THROW_KEY, 4);
    button(SDL_BUTTON_MIDDLE, 1);
    f = game_frame();
    CHECK(f.state == JPT_CMD_THROW && f.hit == JPT_CMD_THROW, "an action bound to the middle button (state 0x%X)", f.state);
    button(SDL_BUTTON_MIDDLE, 0);
    f = game_frame();
    CHECK(idle(&f), "ends with its release (state 0x%X)", f.state);
    gp_write_u32(THROW_KEY, VK_F_);
}

static void test_pause(void) {
    frame_t f;
    button(SDL_BUTTON_LEFT, 1);
    game_frame();
    show_pause();
    menu_frame();
    button(SDL_BUTTON_LEFT, 0);
    menu_frame();
    show_level();
    f = game_frame();
    CHECK(!(f.state & JPT_CMD_HAND) && !f.hit, "a button released in the pause menu is not held after Resume (state 0x%X)", f.state);

    show_pause();
    menu_frame();
    button(SDL_BUTTON_LEFT, 1);
    button(SDL_BUTTON_LEFT, 0);
    menu_frame();
    CHECK(click_log() == 0, "a click in the pause menu is not logged (%d)", click_log());
    flush_input();
    show_level();
    f = game_frame();
    CHECK(!f.state && !f.hit, "the click on Resume is dropped by the game's own flush (state 0x%X, hit 0x%X)", f.state, f.hit);
    button(SDL_BUTTON_LEFT, 1);
    f = game_frame();
    CHECK(f.hit == JPT_CMD_HAND, "and the next press moves the hand (hit 0x%X)", f.hit);
    CHECK(click_log() == 3, "and is logged as the first since the pause (%d)", click_log());
    button(SDL_BUTTON_LEFT, 0);
    game_frame();
}

static void test_focus(void) {
    frame_t f;
    button(SDL_BUTTON_LEFT, 1);
    game_frame();
    focus(0);
    f = game_frame();
    CHECK(!f.state && f.ups == 1, "Alt+Tab with the button held releases the hand, with one WM_LBUTTONUP (state 0x%X, %d)", f.state, f.ups);
    focus(1);
    button(SDL_BUTTON_LEFT, 0);
    f = game_frame();
    CHECK(!f.state && !f.hit && !f.ups, "the late release adds nothing (state 0x%X, %d)", f.state, f.ups);
    button(SDL_BUTTON_LEFT, 1);
    focus(0);
    focus(1);
    f = game_frame();
    CHECK(!f.state && !f.hit, "a press the game had not read is forgotten with the focus (state 0x%X, hit 0x%X)", f.state, f.hit);
    enter_level();
    button(SDL_BUTTON_LEFT, 1);
    motion(8.0f, 0.0f);
    f = game_frame();
    CHECK(f.hit == JPT_CMD_HAND && near_to(f.rotate_x, 0.04f), "after the return a press moves the hand again (hit 0x%X, %f)", f.hit, f.rotate_x);
    button(SDL_BUTTON_LEFT, 0);
    game_frame();
}

static frame_t timed_frame(void) {
    jpt_sleep_ms(30);
    return game_frame();
}

static void test_gamepad(void) {
    frame_t f;
    s_pad_attached = 1;
    jpt_sleep_ms(260);
    game_frame();
    timed_frame();
    s_pad.lt = 1.0f;
    f = timed_frame();
    CHECK(f.state == JPT_CMD_HAND && lx_gamepad_device() == PAD_DEVICE_GAMEPAD, "the left trigger is Move Hand (state 0x%X)", f.state);
    s_pad.lt = 0.0f;
    f = timed_frame();
    CHECK(!f.state, "until it is let go (state 0x%X)", f.state);
    button(SDL_BUTTON_LEFT, 1);
    f = timed_frame();
    CHECK(f.state == JPT_CMD_HAND && f.hit == JPT_CMD_HAND && lx_gamepad_device() == PAD_DEVICE_KEYBOARD_MOUSE,
          "the mouse takes over from the pad (state 0x%X, hit 0x%X)", f.state, f.hit);
    s_pad.lt = 1.0f;
    timed_frame();
    s_pad.lt = 0.0f;
    f = timed_frame();
    CHECK(f.state == JPT_CMD_HAND, "the trigger's release leaves the button held (state 0x%X)", f.state);
    button(SDL_BUTTON_LEFT, 0);
    f = timed_frame();
    CHECK(!f.state, "nothing stays held after both (state 0x%X)", f.state);
    s_pad_attached = 0;
    jpt_sleep_ms(260);
    game_frame();
    button(SDL_BUTTON_LEFT, 1);
    f = game_frame();
    CHECK(f.state == JPT_CMD_HAND, "the mouse still works once the pad is gone (state 0x%X)", f.state);
    button(SDL_BUTTON_LEFT, 0);
    game_frame();
}

static void test_menu_click(void) {
    int downs = 0, ups = 0;
    show(GUEST_UI_MENU, GUEST_WND_MAIN_MENU, 1);
    menu_frame();
    sdl_button(SDL_BUTTON_LEFT, 1, 100.0f, 90.0f);
    sdl_button(SDL_BUTTON_LEFT, 0, 100.0f, 90.0f);
    for (int i = 0; i < 16 && U32(PeekMessageA, 5, s_msg, 0u, 0u, 0u, 1u) == 1; i++) {
        const uint32_t message = rd(s_msg + 4), at = rd(s_msg + 12);
        downs += message == WM_LBUTTONDOWN_ && at == ((90u << 16) | 100u);
        ups += message == WM_LBUTTONUP_ && at == ((90u << 16) | 100u);
    }
    CHECK(downs == 1 && ups == 1, "a menu click is one down and one up where the pointer is (%d, %d)", downs, ups);
    CHECK(!lx_user32_key_held(1), "and leaves the button up");
}

int main(void) {
    jpt_gamepad_settings_t cfg;
    if (!harness_start()) return 2;
    if (!start_game() || !start_sdl()) {
        printf("linux_hand_input_tests: the fixture did not start (%s)\n", SDL_GetError());
        return 2;
    }
    lx_gamepad_set_backend(&k_pad);
    jpt_gamepad_defaults(&cfg);
    CHECK(lx_gamepad_init(&cfg), "the gamepad layer starts");
    lx_guest_ui_set_probe(probe);
    enter_level();
    test_hold_and_move();
    test_click_between_reads();
    test_other_buttons();
    test_pause();
    test_focus();
    test_gamepad();
    test_menu_click();
    lx_guest_ui_set_probe(NULL);
    lx_gamepad_shutdown();
    lx_gamepad_set_backend(NULL);
    s_sdl->destroy(s_sdl);
    harness_stop();
    printf("linux_hand_input_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
