/*
 * Keyboard navigation in the game's menus over the production gamepad_menu.c: focus movement, repeat, Tab, activation,
 * sliders, lists, text editing and rebinding contexts, modal changes and the gamepad beside it. No window or device.
 * Build: CMake target menu_nav_tests.
 */
#include <stdio.h>
#include <string.h>

#include "active_profile.h"
#include "gamepad.h"
#include "guest_ui_model.h"
#include "guest_va.h"
#include "host_input.h"
#include "jpt_gamepad.h"
#include "test_profile.h"

#define MEM_BASE 0x00600000u
#define MEM_SIZE 0x00100000u
#define ARENA_BASE 0x00680000u

#define CTRL_FLAGS 0x08u
#define CTRL_ID 0x0Cu
#define CTRL_RECT 0x10u
#define CTRL_ENABLED 2u
#define CTRL_VISIBLE 4u
#define SAVE_NAME_ID 1004

#define VT_BUTTON GVA(0x0064554C)
#define VT_LISTBOX GVA(0x00645650)
#define VT_CHECKBOX GVA(0x00645758)
#define VT_SLIDER GVA(0x00645864)
#define VT_EDITBOX GVA(0x006458DC)
#define VT_HOTSPOT GVA(0x006459CC)
#define VT_CONTROLS_WND GVA(0x00645F38)
#define VT_SAVE_WND GVA(0x006462A8)
#define VT_MAIN_WND GVA(0x006466B8)
#define VT_OPTIONS_WND GVA(0x00646A58)
#define KEYMAP_VA GVA(0x0066AE78)

#define VK_TAB_ 0x09u
#define VK_RETURN_ 0x0Du
#define VK_SPACE_ 0x20u
#define VK_LEFT_ 0x25u
#define VK_UP_ 0x26u
#define VK_RIGHT_ 0x27u
#define VK_DOWN_ 0x28u
#define VK_SHIFT_ 0x10u

static int s_failures, s_checks;

#define CHECK(cond, ...)                                                                                                \
    do {                                                                                                               \
        s_checks++;                                                                                                    \
        if (!(cond)) {                                                                                                 \
            s_failures++;                                                                                              \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                                \
            printf(__VA_ARGS__);                                                                                       \
            printf("\n");                                                                                              \
        }                                                                                                              \
    } while (0)

static uint8_t s_mem[MEM_SIZE];
static uint32_t s_arena;
static guest_ui_view_t s_view;
static int s_cursor_x, s_cursor_y, s_cursor_valid = 1;
static int s_pad_x, s_pad_y;
static int s_mouse[128], s_mouse_count;
static char s_chars[128];
static int s_char_count;
static uint32_t s_now;
static int s_overlay;

static uint8_t* at(uint32_t va, uint32_t bytes) {
    if (va < MEM_BASE || bytes > MEM_SIZE || va - MEM_BASE > MEM_SIZE - bytes) return NULL;
    return s_mem + (va - MEM_BASE);
}

static void put32(uint32_t va, uint32_t value) {
    uint8_t* p = at(va, 4);
    if (p) memcpy(p, &value, 4);
}

static uint32_t get32(uint32_t va) {
    uint32_t value = 0;
    uint8_t* p = at(va, 4);
    if (p) memcpy(&value, p, 4);
    return value;
}

static void put_string(uint32_t va, const char* text) {
    uint8_t* p = at(va, (uint32_t)strlen(text) + 1);
    if (p) memcpy(p, text, strlen(text) + 1);
}

static uint32_t alloc(uint32_t bytes) {
    uint32_t at_va = (s_arena + 15u) & ~15u;
    s_arena = at_va + bytes;
    return at_va;
}

int guest_read32(uint32_t va, uint32_t* out) {
    uint8_t* p = at(va, 4);
    if (!p) return 0;
    memcpy(out, p, 4);
    return 1;
}

int guest_readable(uint32_t va, uint32_t bytes) { return at(va, bytes) != NULL; }

int guest_read_string(uint32_t va, char* out, int cap) {
    const uint8_t* p;
    int n = 0;
    if (!out || cap <= 0) return 0;
    out[0] = 0;
    p = at(va, 1);
    while (p && n < cap - 1) {
        uint8_t c;
        if (!at(va + (uint32_t)n, 1)) return 0;
        c = s_mem[(va - MEM_BASE) + (uint32_t)n];
        out[n++] = (char)c;
        if (!c) return 1;
    }
    out[n] = 0;
    return 1;
}

int guest_ui_probe(guest_ui_view_t* out) {
    if (!s_view.top) return 0;
    *out = s_view;
    return 1;
}

int host_game_cursor(int* x, int* y) {
    if (!s_cursor_valid) return 0;
    *x = s_cursor_x;
    *y = s_cursor_y;
    return 1;
}

void host_pad_cursor_set(int x, int y) {
    s_pad_x = x;
    s_pad_y = y;
}

void host_post_mouse(int kind) {
    if (s_mouse_count < (int)(sizeof s_mouse / sizeof s_mouse[0])) s_mouse[s_mouse_count++] = kind;
}

void host_post_char(char c) {
    if (s_char_count < (int)sizeof s_chars - 1) s_chars[s_char_count++] = c;
    s_chars[s_char_count] = 0;
}

void host_post_key(unsigned vk) { (void)vk; }

int host_panel_visible(void) { return s_overlay; }

int overlay_blocks_gameplay(void) { return s_overlay; }

static uint32_t new_control(uint32_t vtable, int flags, int id, int left, int top, int right, int bottom) {
    uint32_t c = alloc(0x100);
    put32(c, vtable);
    put32(c + CTRL_FLAGS, (uint32_t)flags);
    put32(c + CTRL_ID, (uint32_t)id);
    put32(c + CTRL_RECT, (uint32_t)left);
    put32(c + CTRL_RECT + 4, (uint32_t)top);
    put32(c + CTRL_RECT + 8, (uint32_t)right);
    put32(c + CTRL_RECT + 12, (uint32_t)bottom);
    return c;
}

static uint32_t new_button(int id, int left, int top, int right, int bottom) {
    return new_control(VT_BUTTON, CTRL_ENABLED | CTRL_VISIBLE, id, left, top, right, bottom);
}

static uint32_t new_window(uint32_t vtable, const uint32_t* controls, int count) {
    uint32_t w = alloc(0x100), array = alloc((uint32_t)count * 4u);
    for (int i = 0; i < count; i++) put32(array + 4u * (uint32_t)i, controls[i]);
    put32(w, vtable);
    put32(w + 0x20u, array);
    put32(w + 0x24u, array + (uint32_t)count * 4u);
    s_view.ui = GUEST_UI_MENU;
    s_view.kind = GUEST_WND_OTHER;
    s_view.top = w;
    s_view.top_vtable = vtable;
    return w;
}

static void set_key(uint32_t command, uint32_t vk) {
    for (int i = 0; i < JPT_KEYMAP_COUNT; i++) {
        uint32_t entry = KEYMAP_VA + 8u * (uint32_t)i;
        if (get32(entry + 4) == command) {
            put32(entry, vk);
            return;
        }
    }
}

static void begin_test(void) {
    jpt_key_binding_t map[JPT_KEYMAP_COUNT];
    memset(s_mem, 0, sizeof s_mem);
    memset(&s_view, 0, sizeof s_view);
    s_arena = ARENA_BASE;
    s_cursor_x = 1;
    s_cursor_y = 1;
    s_cursor_valid = 1;
    s_pad_x = s_pad_y = -1;
    s_mouse_count = 0;
    s_char_count = 0;
    s_chars[0] = 0;
    s_now = 1000;
    s_overlay = 0;
    jpt_keymap_default(map);
    for (int i = 0; i < JPT_KEYMAP_COUNT; i++) {
        put32(KEYMAP_VA + 8u * (uint32_t)i, map[i].vk);
        put32(KEYMAP_VA + 8u * (uint32_t)i + 4, map[i].command);
    }
    gamepad_menu_reset();
    gamepad_menu_forget_focus();
}

static int key_down_with(uint32_t vk, int repeat, int shift, int ctrl) {
    s_now += 100;
    return gamepad_menu_key_event(vk, 1, repeat, shift, ctrl, s_now);
}

static int key_down(uint32_t vk, int repeat, int shift) { return key_down_with(vk, repeat, shift, 0); }

static int key_up(uint32_t vk) {
    s_now += 100;
    return gamepad_menu_key_event(vk, 0, 0, 0, 0, s_now);
}

static int key_press(uint32_t vk) {
    int handled = key_down(vk, 0, 0);
    key_up(vk);
    return handled;
}

static void frame_at(uint32_t now) {
    pad_state_t pad;
    memset(&pad, 0, sizeof pad);
    gamepad_menu_frame(&pad, 0, 0, 0, 0, now, 0.016f, 0.15f);
}

static void frame(void) {
    s_now += 10;
    frame_at(s_now);
}

static void run_frames(int count) {
    for (int i = 0; i < count; i++) frame();
}

static void clear_mouse(void) { s_mouse_count = 0; }

static void test_repeated_and_changed_direction(void) {
    uint32_t b[4], w;
    begin_test();
    b[0] = new_button(1, 10, 10, 90, 40);
    b[1] = new_button(2, 110, 10, 190, 40);
    b[2] = new_button(3, 10, 60, 90, 90);
    b[3] = new_button(4, 110, 60, 190, 90);
    w = new_window(VT_MAIN_WND, b, 4);
    (void)w;
    CHECK(key_down(VK_DOWN_, 0, 0) == 1 && s_pad_x == 50 && s_pad_y == 25, "the first press focuses the first button");
    CHECK(key_up(VK_DOWN_) == 1, "its key-up belongs to the menu");
    CHECK(key_press(VK_DOWN_) == 1 && s_pad_x == 50 && s_pad_y == 75, "a second down moves to the row below");
    CHECK(key_press(VK_RIGHT_) == 1 && s_pad_x == 150 && s_pad_y == 75, "a changed direction moves at once");
    CHECK(key_press(VK_UP_) == 1 && s_pad_x == 150 && s_pad_y == 25, "and again");
    CHECK(key_press(VK_LEFT_) == 1 && s_pad_x == 50 && s_pad_y == 25, "left returns");
    CHECK(key_press(VK_DOWN_) == 1 && key_press(VK_DOWN_) == 1 && s_pad_x == 50 && s_pad_y == 75,
          "released and pressed again it works every time");
}

static void test_hold_repeat(void) {
    uint32_t b[4], w;
    uint32_t start;
    begin_test();
    b[0] = new_button(1, 20, 10, 100, 40);
    b[1] = new_button(2, 20, 50, 100, 80);
    b[2] = new_button(3, 20, 90, 100, 120);
    b[3] = new_button(4, 20, 130, 100, 160);
    w = new_window(VT_MAIN_WND, b, 4);
    (void)w;
    CHECK(key_press(VK_DOWN_) == 1 && s_pad_y == 25, "focus starts on the first button");
    CHECK(key_down(VK_DOWN_, 0, 0) == 1 && s_pad_y == 65, "the press itself moves");
    start = s_now;
    frame_at(start + PAD_REPEAT_DELAY_MS - 1);
    CHECK(s_pad_y == 65, "the held direction waits out the repeat delay");
    frame_at(start + PAD_REPEAT_DELAY_MS);
    CHECK(s_pad_y == 105, "then repeats");
    frame_at(start + PAD_REPEAT_DELAY_MS + PAD_REPEAT_MS - 1);
    CHECK(s_pad_y == 105, "and waits again");
    frame_at(start + PAD_REPEAT_DELAY_MS + PAD_REPEAT_MS);
    CHECK(s_pad_y == 145, "repeating each interval");
    CHECK(key_up(VK_DOWN_) == 1, "release ends it");
    frame_at(s_now + PAD_REPEAT_MS);
    CHECK(s_pad_y == 145, "nothing moves after the release");
}

static void test_movement_bindings(void) {
    uint32_t b[4], w;
    begin_test();
    b[0] = new_button(1, 10, 10, 90, 40);
    b[1] = new_button(2, 110, 10, 190, 40);
    b[2] = new_button(3, 10, 60, 90, 90);
    b[3] = new_button(4, 110, 60, 190, 90);
    w = new_window(VT_MAIN_WND, b, 4);
    (void)w;
    set_key(JPT_CMD_RUN, 'J');
    set_key(JPT_CMD_BACKUP, 'K');
    set_key(JPT_CMD_LEFT, 'L');
    set_key(JPT_CMD_RIGHT, 'M');
    CHECK(key_press('K') == 1 && s_pad_x == 50 && s_pad_y == 25, "the bound walk-backwards key focuses");
    CHECK(key_press('M') == 1 && s_pad_x == 150 && s_pad_y == 25, "the bound sidestep-right key moves right");
    CHECK(key_press('K') == 1 && s_pad_x == 150 && s_pad_y == 75, "the bound walk-backwards key moves down");
    CHECK(key_press('L') == 1 && s_pad_x == 50 && s_pad_y == 75, "the bound sidestep-left key moves left");
    CHECK(key_press('J') == 1 && s_pad_x == 50 && s_pad_y == 25, "the bound run key moves up");
}

static void test_original_level_select_chord(void) {
    uint32_t b[4], w;
    begin_test();
    b[0] = new_button(1, 10, 10, 90, 40);
    b[1] = new_button(2, 110, 10, 190, 40);
    b[2] = new_button(3, 10, 60, 90, 90);
    b[3] = new_button(4, 110, 60, 190, 90);
    w = new_window(VT_MAIN_WND, b, 4);
    (void)w;
    CHECK(key_press('W') == 1 && s_pad_x == 50 && s_pad_y == 25, "W alone is the menu's Up (focus)");
    s_pad_x = s_pad_y = -1;
    CHECK(key_down_with('Q', 0, 1, 1) == 0 && key_up('Q') == 0, "Ctrl+Shift+Q is the game's: Q reaches it");
    CHECK(key_down_with('W', 0, 1, 1) == 0 && s_pad_x == -1 && s_pad_y == -1, "Ctrl+Shift+W is not menu navigation");
    CHECK(key_up('W') == 0, "its key-up, which the main menu acts on, reaches the game");
    CHECK(key_down_with('W', 0, 1, 0) == 1 && key_up('W') == 1, "Shift+W alone is still the menu's");
    s_pad_x = s_pad_y = -1;
    CHECK(key_down_with('W', 0, 0, 1) == 0 && key_down_with('W', 1, 0, 1) == 0 && key_up('W') == 0 && s_pad_x == -1 && s_pad_y == -1,
          "Ctrl+W reaches the game without moving menu focus, including repeats and key-up");
    CHECK(key_down_with(VK_DOWN_, 0, 1, 1) == 1 && key_up(VK_DOWN_) == 1, "Ctrl+Shift+Down is still navigation");
    set_key(JPT_CMD_JUMP, 'W');
    set_key(JPT_CMD_RUN, 'Q');
    CHECK(key_press('Q') == 1, "a Q bound to a movement key is the menu's Up without the chord");
    s_pad_x = s_pad_y = -1;
    CHECK(key_down_with('Q', 0, 1, 1) == 0 && key_up('Q') == 0 && s_pad_x == -1, "but the chord's Q is the game's");
}

static void test_enter_once(void) {
    uint32_t b[1], w;
    begin_test();
    b[0] = new_button(1, 40, 40, 160, 80);
    w = new_window(VT_MAIN_WND, b, 1);
    (void)w;
    CHECK(key_press(VK_TAB_) == 1 && s_pad_x == 100 && s_pad_y == 60, "Tab focuses the only button");
    clear_mouse();
    CHECK(key_down(VK_RETURN_, 0, 0) == 1 && s_mouse_count == 2 && s_mouse[0] == HOST_MOUSE_DOWN &&
              s_mouse[1] == HOST_MOUSE_UP,
          "Enter clicks once");
    CHECK(key_down(VK_RETURN_, 1, 0) == 1 && s_mouse_count == 2, "its repeat does not click again");
    CHECK(key_up(VK_RETURN_) == 1, "the key-up is the menu's");
    CHECK(key_down(VK_RETURN_, 0, 0) == 1 && s_mouse_count == 4, "a new press after the release clicks again");
    key_up(VK_RETURN_);
}

static void test_tab_and_skips(void) {
    uint32_t b[5], w;
    begin_test();
    b[0] = new_button(1, 10, 10, 90, 40);
    b[1] = new_control(VT_BUTTON, CTRL_VISIBLE, 2, 10, 50, 90, 80);
    b[2] = new_control(VT_BUTTON, CTRL_ENABLED, 3, 10, 90, 90, 120);
    b[3] = new_button(4, 10, 130, 90, 160);
    b[4] = new_button(5, 10, 170, 90, 200);
    w = new_window(VT_MAIN_WND, b, 5);
    (void)w;
    CHECK(key_press(VK_TAB_) == 1 && s_pad_y == 25, "Tab focuses the first eligible button");
    CHECK(key_press(VK_TAB_) == 1 && s_pad_y == 145, "a disabled button is skipped");
    CHECK(key_press(VK_TAB_) == 1 && s_pad_y == 185, "and a hidden one");
    CHECK(key_press(VK_TAB_) == 1 && s_pad_y == 25, "Tab wraps");
    CHECK(key_down(VK_TAB_, 0, 1) == 1 && s_pad_y == 185, "Shift+Tab goes back and wraps");
    key_up(VK_TAB_);
}

static void test_slider(void) {
    uint32_t thumb, s, w, controls[1];
    int before;
    begin_test();
    thumb = alloc(0x40);
    put32(thumb + 0x08u, 20);
    s = new_control(VT_SLIDER, CTRL_ENABLED | CTRL_VISIBLE, 10, 20, 10, 220, 40);
    put32(s + 0x2C, 10);
    put32(s + 0x30, 5);
    put32(s + 0x40, thumb);
    controls[0] = s;
    w = new_window(VT_MAIN_WND, controls, 1);
    (void)w;
    CHECK(key_press(VK_TAB_) == 1, "Tab focuses the slider");
    before = s_pad_x;
    clear_mouse();
    CHECK(key_down(VK_LEFT_, 0, 0) == 1, "left adjusts the slider");
    key_up(VK_LEFT_);
    frame();
    frame();
    frame();
    CHECK(s_mouse_count == 3 && s_mouse[0] == HOST_MOUSE_DOWN && s_mouse[1] == HOST_MOUSE_MOVE &&
              s_mouse[2] == HOST_MOUSE_UP,
          "the thumb is dragged left");
    CHECK(s_pad_x < before, "and the pointer follows the thumb");
}

static void test_list_scroll(void) {
    uint32_t up, down, items, list, controls[3], w;
    int before;
    begin_test();
    items = alloc(12u * 5u);
    up = new_button(20, 200, 10, 216, 40);
    down = new_button(21, 200, 50, 216, 80);
    list = new_control(VT_LISTBOX, CTRL_ENABLED | CTRL_VISIBLE, 30, 10, 10, 216, 80);
    put32(list + 0x24u, items);
    put32(list + 0x28u, items + 12u * 5u);
    put32(list + 0x30u, up);
    put32(list + 0x34u, down);
    put32(list + 0x3Cu, 0);
    put32(list + 0x40u, 0);
    put32(list + 0x44u, 3);
    put32(list + 0x48u, 16);
    put32(list + 0x4Cu, 20);
    controls[0] = up;
    controls[1] = down;
    controls[2] = list;
    w = new_window(VT_MAIN_WND, controls, 3);
    (void)w;
    CHECK(key_press(VK_DOWN_) == 1 && s_pad_y == 20, "focus starts on the selected row");
    CHECK(key_press(VK_DOWN_) == 1, "down selects the next row");
    run_frames(2);
    CHECK(s_pad_y == 40, "the pointer follows it");
    CHECK(key_press(VK_DOWN_) == 1, "and the next");
    run_frames(2);
    CHECK(s_pad_y == 60, "at the last visible row");
    before = s_mouse_count;
    CHECK(key_press(VK_DOWN_) == 1, "past it the list scrolls");
    run_frames(3);
    CHECK(s_mouse_count == before + 4, "the arrow and then the row are clicked");
}

static void test_save_name_editing(void) {
    uint32_t text, edit, b[2], w;
    begin_test();
    text = alloc(64);
    put_string(text, "");
    edit = new_control(VT_EDITBOX, CTRL_ENABLED | CTRL_VISIBLE, SAVE_NAME_ID, 10, 10, 200, 40);
    put32(edit + 0x24u, text);
    b[0] = edit;
    b[1] = new_button(40, 10, 60, 100, 90);
    w = new_window(VT_SAVE_WND, b, 2);
    (void)w;
    s_cursor_x = 50;
    s_cursor_y = 25;
    CHECK(key_down(VK_RIGHT_, 0, 0) == 0, "an arrow in the name box goes to the game");
    CHECK(key_up(VK_RIGHT_) == 0, "and so does its key-up");
    CHECK(key_down(VK_SPACE_, 0, 0) == 0, "a space is typed, not an activation");
    key_up(VK_SPACE_);
    CHECK(key_press(VK_TAB_) == 1 && gamepad_menu_has_focus(), "Tab takes focus");
    CHECK(key_down(VK_LEFT_, 0, 0) == 0, "the focused name box still keeps its arrows");
    key_up(VK_LEFT_);
    CHECK(key_press(VK_TAB_) == 1 && s_pad_y == 75, "the next Tab leaves the box");
    clear_mouse();
    s_char_count = 0;
    s_chars[0] = 0;
    frame();
    CHECK(s_char_count == 0, "keyboard navigation never types a save name");
}

static void test_controls_rebinding(void) {
    uint32_t b[2], w;
    begin_test();
    b[0] = new_button(50, 10, 10, 100, 40);
    b[1] = new_button(51, 10, 50, 100, 80);
    w = new_window(VT_CONTROLS_WND, b, 2);
    put32(w + 0x34u, 1);
    CHECK(key_down(VK_DOWN_, 0, 0) == 0, "a direction waits for the binding");
    key_up(VK_DOWN_);
    CHECK(key_down(VK_RETURN_, 0, 0) == 0, "Enter waits for the binding");
    key_up(VK_RETURN_);
    CHECK(key_down(VK_TAB_, 0, 0) == 0, "Tab waits for the binding");
    key_up(VK_TAB_);
    CHECK(s_pad_x < 0, "nothing navigated while it waited");
    put32(w + 0x34u, 0);
    CHECK(key_down(VK_DOWN_, 0, 0) == 1 && s_pad_y == 25, "after the binding keys navigate again");
    key_up(VK_DOWN_);
}

static void test_modal_transition(void) {
    uint32_t a[1], b[1], wa, wb;
    begin_test();
    a[0] = new_button(60, 10, 10, 100, 40);
    b[0] = new_button(61, 20, 20, 120, 60);
    wa = new_window(VT_MAIN_WND, a, 1);
    (void)wa;
    CHECK(key_press(VK_TAB_) == 1 && s_pad_y == 25, "the first window has focus");
    clear_mouse();
    CHECK(key_down(VK_RETURN_, 0, 0) == 1 && s_mouse_count == 2, "Enter activates it");
    wb = new_window(VT_MAIN_WND, b, 1);
    (void)wb;
    CHECK(key_down(VK_RETURN_, 1, 0) == 1 && s_mouse_count == 2, "the held Enter does not activate the new window");
    CHECK(key_up(VK_RETURN_) == 1, "its key-up is consumed");
    CHECK(key_down(VK_RETURN_, 0, 0) == 1 && s_mouse_count == 2 && s_pad_y == 40,
          "a new press only focuses the new window");
    key_up(VK_RETURN_);
}

static void test_focus_loss_and_gameplay(void) {
    uint32_t b[2], w;
    begin_test();
    b[0] = new_button(70, 10, 10, 100, 40);
    b[1] = new_button(71, 10, 50, 100, 80);
    w = new_window(VT_MAIN_WND, b, 2);
    (void)w;
    CHECK(key_press(VK_TAB_) == 1 && gamepad_menu_has_focus(), "keyboard focus is on");
    for (int i = 0; i < 5; i++) {
        frame();
        CHECK(s_pad_y == 25 && gamepad_menu_has_focus(), "a menu frame without mouse motion keeps the focus");
    }
    gamepad_menu_forget_focus();
    CHECK(!gamepad_menu_has_focus(), "real mouse use drops it");
    CHECK(key_down(VK_DOWN_, 0, 0) == 1 && s_pad_y == 25, "the next key starts from the control under the pointer");
    key_up(VK_DOWN_);
    clear_mouse();
    CHECK(key_down(VK_RETURN_, 0, 0) == 1 && s_mouse_count == 2, "a click is pending");
    s_view.ui = GUEST_UI_GAMEPLAY;
    CHECK(key_up(VK_RETURN_) == 1, "the key-up still belongs to the menu");
    CHECK(key_down(VK_DOWN_, 0, 0) == 0 && key_up(VK_DOWN_) == 0, "gameplay gets its own keys back");
    CHECK(s_mouse_count == 2, "no menu click reaches gameplay");
}

static void test_focus_cleanup(void) {
    uint32_t b[1], w;
    begin_test();
    b[0] = new_button(75, 10, 10, 100, 40);
    w = new_window(VT_MAIN_WND, b, 1);
    (void)w;
    CHECK(key_press(VK_TAB_) == 1, "the button has focus");
    clear_mouse();
    CHECK(key_down(VK_RETURN_, 0, 0) == 1 && s_mouse_count == 2, "Enter clicks");
    gamepad_menu_focus_lost();
    CHECK(key_up(VK_RETURN_) == 0, "a lost key release is not held against the menu");
    CHECK(!gamepad_menu_has_focus(), "the focus is gone");
    CHECK(key_press(VK_TAB_) == 1, "the menu focuses again");
    CHECK(key_down(VK_RETURN_, 0, 0) == 1 && s_mouse_count == 4, "and Enter works at once");
    key_up(VK_RETURN_);
    s_overlay = 1;
    CHECK(key_down(VK_DOWN_, 0, 0) == 0 && s_pad_y == 25, "a host overlay keeps the menu's keys");
    key_up(VK_DOWN_);
    s_overlay = 0;
    CHECK(key_down(VK_DOWN_, 0, 0) == 1, "and gives them back when it closes");
    key_up(VK_DOWN_);
}

static void test_gamepad_beside_keyboard(void) {
    uint32_t b[4], w;
    pad_state_t pad;
    const uint32_t down = JPT_PAD_BIT(JPT_PAD_DPAD_DOWN), up = JPT_PAD_BIT(JPT_PAD_DPAD_UP);
    begin_test();
    b[0] = new_button(80, 10, 10, 90, 40);
    b[1] = new_button(81, 110, 10, 190, 40);
    b[2] = new_button(82, 10, 60, 90, 90);
    b[3] = new_button(83, 110, 60, 190, 90);
    w = new_window(VT_MAIN_WND, b, 4);
    (void)w;
    memset(&pad, 0, sizeof pad);
    gamepad_menu_frame(&pad, down, down, 0, 1, 1000, 0.016f, 0.15f);
    CHECK(s_pad_x == 50 && s_pad_y == 25, "the first D-pad press focuses");
    gamepad_menu_frame(&pad, down, 0, 0, 1, 1000 + PAD_REPEAT_DELAY_MS, 0.016f, 0.15f);
    CHECK(s_pad_x == 50 && s_pad_y == 75, "the gamepad still navigates");
    gamepad_menu_frame(&pad, 0, 0, down, 1, 2000, 0.016f, 0.15f);
    CHECK(key_press(VK_RIGHT_) == 1 && s_pad_x == 150 && s_pad_y == 75, "the keyboard follows it");
    gamepad_menu_frame(&pad, up, up, 0, 1, 3000, 0.016f, 0.15f);
    CHECK(s_pad_x == 150 && s_pad_y == 25, "and the gamepad follows the keyboard");
}

static void test_authored_dialog_navigation(void) {
    pad_state_t pad = {0};
    const uint32_t move = JPT_PAD_BIT(JPT_PAD_DPAD_DOWN);
    begin_test();
    const uint32_t buttons[] = {new_button(6042, 175, 190, 299, 222), new_button(6043, 175, 239, 299, 271)};
    new_window(VT_OPTIONS_WND, buttons, 2);
    CHECK(key_press(VK_TAB_) == 1 && s_pad_x == 237 && s_pad_y == 206, "keyboard focus uses the dialog's authored rectangle");
    gamepad_menu_frame(&pad, 0, 0, 0, 1, 1000, 0.016f, 0.15f);
    gamepad_menu_frame(&pad, move, move, 0, 1, 1016, 0.016f, 0.15f);
    CHECK(s_pad_x == 237 && s_pad_y == 255, "gamepad focus follows the next authored control even with a different ID");
    clear_mouse();
    CHECK(key_press(VK_RETURN_) == 1 && s_mouse_count == 2 && s_mouse[0] == HOST_MOUSE_DOWN && s_mouse[1] == HOST_MOUSE_UP,
          "activation clicks the focused control through the guest pointer");
}

int main(void) {
    test_profile_activate();
    test_repeated_and_changed_direction();
    test_hold_repeat();
    test_movement_bindings();
    test_original_level_select_chord();
    test_enter_once();
    test_tab_and_skips();
    test_slider();
    test_list_scroll();
    test_save_name_editing();
    test_controls_rebinding();
    test_modal_transition();
    test_focus_loss_and_gameplay();
    test_focus_cleanup();
    test_gamepad_beside_keyboard();
    test_authored_dialog_navigation();
    printf("menu_nav_tests: %d checks, %d failures\n", s_checks, s_failures);
    return s_failures ? 1 : 0;
}
