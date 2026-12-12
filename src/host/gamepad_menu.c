/*
 * Gamepad focus in the game's menus. The game's UI has no keyboard focus: its controls answer the pointer it reads
 * each frame and the clicks its window gets. So focus is the game's own pointer placed on a control (the control
 * shows its own hover picture) and A is a click there; sliders are dragged and lists scrolled with their own arrows.
 */
#include "guest_abi.h"
#include "host_input.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "frontend_layout.h"
#include "gamepad.h"

#define WND_CONTROLS_BEGIN 0x20u
#define WND_CONTROLS_END 0x24u
#define CTRL_FLAGS 0x08u
#define CTRL_ID 0x0Cu
#define CTRL_RECT 0x10u
#define CTRL_ENABLED 2u
#define CTRL_VISIBLE 4u
#define MAX_CONTROLS 160u

#define VT_BUTTON GVA(0x0064554C)
#define VT_LISTBOX GVA(0x00645650)
#define VT_CHECKBOX GVA(0x00645758)
#define VT_SLIDER GVA(0x00645864)
#define VT_EDITBOX GVA(0x006458DC)
#define VT_HOTSPOT GVA(0x006459CC)
#define VT_CONTROLS_WND GVA(0x00645F38)
#define VT_SAVE_WND GVA(0x006462A8)

#define SLIDER_UNITS 0x2Cu
#define SLIDER_VALUE 0x30u
#define SLIDER_THUMB 0x40u
#define RASTER_W 0x08u
#define EDIT_TEXT 0x24u
#define LIST_ITEMS_BEGIN 0x24u
#define LIST_ITEMS_END 0x28u
#define LIST_UP 0x30u
#define LIST_DOWN 0x34u
#define LIST_SELECTED 0x3Cu
#define LIST_TOP 0x40u
#define LIST_ROWS 0x44u
#define LIST_BUTTON_W 0x48u
#define LIST_LINE_H 0x4Cu
#define LIST_ITEM_SIZE 12u

/* CControlsWnd's key remapping hotspots: a click there makes the next key or button the binding. */
#define REMAP_FIRST_ID 1010
#define REMAP_LAST_ID 1024
#define SAVE_NAME_ID 1004
#define SAVE_NAME_MAX 21

/* CControlsWnd holds the field being rebound in +0x34 while its next key is awaited. */
#define CONTROL_WAIT 0x34u
#define KEYMAP_VA GVA(0x0066AE78)

#define VK_TAB_ 0x09u
#define VK_RETURN_ 0x0Du
#define VK_SPACE_ 0x20u
#define VK_LEFT_ 0x25u
#define VK_UP_ 0x26u
#define VK_RIGHT_ 0x27u
#define VK_DOWN_ 0x28u

#define MAX_TARGETS 96
#define MAX_LISTS 4
#define MAX_STEPS 6
#define POINTER_SPEED 420.0f
#define SLIDER_STEPS 10

typedef enum { T_BUTTON, T_CHECK, T_SLIDER, T_ROW, T_EDIT, T_HOTSPOT } target_kind_t;

typedef struct {
    pad_rect_t rect;
    uint8_t kind;
    uint32_t control;
    int row;
} target_t;

typedef struct {
    uint32_t control, up, down;
    pad_rect_t rows; /* the row area, the scroll column left out */
    int top, shown, count, row_h, selected;
} list_t;

typedef struct {
    target_t targets[MAX_TARGETS];
    int count;
    list_t lists[MAX_LISTS];
    int list_count;
    uint32_t window, window_vt;
} scan_t;

enum { MOUSE_NONE = -1 };

typedef struct {
    int x, y, set_pointer, mouse, then_up;
} step_t;

static struct {
    uint32_t window;
    uint32_t focus_control;
    int focus_row, has_focus, auto_focus, fresh;
    pad_nav_dir_t stick_dir;
    pad_repeat_t repeat;
    pad_repeat_t key_repeat;
    uint8_t key_down[256];
    uint8_t key_used[256];
    uint32_t key_vk;
    pad_nav_dir_t key_dir;
    step_t steps[MAX_STEPS];
    int step_count, step_at;
    int a_down;
    uint32_t named_window;
    float px, py;
    int pointer_free;
} M;

static uint32_t peek32(uint32_t va) {
    uint32_t v = 0;
    return guest_read32(va, &v) ? v : 0;
}

static int read_rect(uint32_t va, pad_rect_t* r) {
    uint32_t v[4];
    for (int i = 0; i < 4; i++)
        if (!guest_read32(va + 4u * (uint32_t)i, &v[i])) return 0;
    r->left = (int32_t)v[0];
    r->top = (int32_t)v[1];
    r->right = (int32_t)v[2];
    r->bottom = (int32_t)v[3];
    return r->right > r->left && r->bottom > r->top;
}

static int centre_x(pad_rect_t r) { return (r.left + r.right) / 2; }
static int centre_y(pad_rect_t r) { return (r.top + r.bottom) / 2; }
static int inside(pad_rect_t r, int x, int y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }

static void add_target(scan_t* s, int kind, uint32_t control, pad_rect_t rect, int row) {
    target_t* t;
    if (s->count >= MAX_TARGETS) return;
    t = &s->targets[s->count++];
    t->kind = (uint8_t)kind;
    t->control = control;
    t->rect = rect;
    t->row = row;
}

static int read_list(uint32_t c, pad_rect_t rect, list_t* l) {
    uint32_t begin = peek32(c + LIST_ITEMS_BEGIN), end = peek32(c + LIST_ITEMS_END);
    int32_t line_h = (int32_t)peek32(c + LIST_LINE_H), side = (int32_t)peek32(c + LIST_BUTTON_W);
    int rows = (int32_t)peek32(c + LIST_ROWS);
    if (end < begin || (end - begin) % LIST_ITEM_SIZE || line_h <= 0 || line_h > 200 || rows <= 0 || rows > 64) return 0;
    memset(l, 0, sizeof *l);
    l->control = c;
    l->up = peek32(c + LIST_UP);
    l->down = peek32(c + LIST_DOWN);
    l->count = (int)((end - begin) / LIST_ITEM_SIZE);
    l->top = (int32_t)peek32(c + LIST_TOP);
    if (l->top < 0) l->top = 0;
    l->selected = (int32_t)peek32(c + LIST_SELECTED);
    l->row_h = line_h;
    l->shown = l->count - l->top < rows ? l->count - l->top : rows;
    if (l->shown < 0) l->shown = 0;
    if (side <= 0 || side > 64) side = 16;
    l->rows = rect;
    l->rows.right -= side;
    return 1;
}

static pad_rect_t row_rect(const list_t* l, int item) {
    pad_rect_t r = l->rows;
    r.top = l->rows.top + (item - l->top) * l->row_h;
    r.bottom = r.top + l->row_h;
    return r;
}

static const list_t* list_of(const scan_t* s, uint32_t control) {
    for (int i = 0; i < s->list_count; i++)
        if (s->lists[i].control == control) return &s->lists[i];
    return NULL;
}

static int is_arrow(const scan_t* s, uint32_t control) {
    for (int i = 0; i < s->list_count; i++)
        if (control && (s->lists[i].up == control || s->lists[i].down == control)) return 1;
    return 0;
}

static int read_controls(uint32_t window, uint32_t* out, unsigned* count) {
    uint32_t begin = peek32(window + WND_CONTROLS_BEGIN), end = peek32(window + WND_CONTROLS_END);
    if (!begin || end < begin || (end - begin) % 4 || (end - begin) / 4 > MAX_CONTROLS || !guest_readable(begin, end - begin))
        return 0;
    *count = (end - begin) / 4;
    for (unsigned i = 0; i < *count; i++)
        if (!guest_read32(begin + 4u * i, &out[i])) return 0;
    return 1;
}

static int covers_checkbox(const uint32_t* controls, unsigned count, pad_rect_t hotspot) {
    for (unsigned i = 0; i < count; i++) {
        pad_rect_t r;
        uint32_t flags = peek32(controls[i] + CTRL_FLAGS);
        if (peek32(controls[i]) != VT_CHECKBOX || (flags & (CTRL_VISIBLE | CTRL_ENABLED)) != (CTRL_VISIBLE | CTRL_ENABLED) ||
            !read_rect(controls[i] + CTRL_RECT, &r))
            continue;
        if (inside(hotspot, centre_x(r), centre_y(r))) return 1;
    }
    return 0;
}

static int scan_window(uint32_t window, scan_t* s) {
    uint32_t controls[MAX_CONTROLS];
    unsigned count;
    memset(s, 0, sizeof *s);
    s->window = window;
    s->window_vt = peek32(window);
    if (!window || !read_controls(window, controls, &count)) return 0;
    for (unsigned i = 0; i < count && s->list_count < MAX_LISTS; i++) {
        pad_rect_t r;
        if (peek32(controls[i]) == VT_LISTBOX && (peek32(controls[i] + CTRL_FLAGS) & CTRL_VISIBLE) &&
            read_rect(controls[i] + CTRL_RECT, &r) && read_list(controls[i], r, &s->lists[s->list_count]))
            s->list_count++;
    }
    for (unsigned i = 0; i < count; i++) {
        uint32_t c = controls[i], vt = peek32(c), flags = peek32(c + CTRL_FLAGS);
        int32_t id = (int32_t)peek32(c + CTRL_ID);
        pad_rect_t r;
        if (!(flags & CTRL_VISIBLE) || !read_rect(c + CTRL_RECT, &r)) continue;
        if (vt == VT_BUTTON) {
            if ((flags & CTRL_ENABLED) && !is_arrow(s, c)) add_target(s, T_BUTTON, c, r, 0);
        } else if (vt == VT_CHECKBOX) {
            if (flags & CTRL_ENABLED) add_target(s, T_CHECK, c, r, 0);
        } else if (vt == VT_SLIDER) {
            if (flags & CTRL_ENABLED) add_target(s, T_SLIDER, c, r, 0);
        } else if (vt == VT_EDITBOX) {
            add_target(s, T_EDIT, c, r, 0);
        } else if (vt == VT_HOTSPOT) {
            if (!(flags & CTRL_ENABLED) || covers_checkbox(controls, count, r)) continue;
            if (s->window_vt == VT_CONTROLS_WND && id >= REMAP_FIRST_ID && id <= REMAP_LAST_ID) continue;
            add_target(s, T_HOTSPOT, c, r, 0);
        } else if (vt == VT_LISTBOX) {
            const list_t* l = list_of(s, c);
            for (int k = 0; l && k < l->shown; k++) add_target(s, T_ROW, c, row_rect(l, l->top + k), l->top + k);
        }
    }
    return 1;
}

static int find_focus(const scan_t* s) {
    if (!M.has_focus) return -1;
    for (int i = 0; i < s->count; i++)
        if (s->targets[i].control == M.focus_control && (s->targets[i].kind != T_ROW || s->targets[i].row == M.focus_row))
            return i;
    return -1;
}

static void set_focus(const target_t* t) {
    M.has_focus = 1;
    M.focus_control = t->control;
    M.focus_row = t->row;
    M.pointer_free = 0;
}

static void point_at(int x, int y) {
    M.px = (float)x;
    M.py = (float)y;
    host_pad_cursor_set(x, y);
}

static void queue(int x, int y, int set_pointer, int mouse, int then_up) {
    step_t* st;
    if (M.step_count >= MAX_STEPS) return;
    st = &M.steps[M.step_count++];
    st->x = x;
    st->y = y;
    st->set_pointer = set_pointer;
    st->mouse = mouse;
    st->then_up = then_up;
}

static void run_step(void) {
    const step_t* st = &M.steps[M.step_at++];
    if (st->set_pointer) point_at(st->x, st->y);
    if (st->mouse != MOUSE_NONE) host_post_mouse(st->mouse);
    if (st->then_up) host_post_mouse(HOST_MOUSE_UP);
    if (M.step_at >= M.step_count) M.step_count = M.step_at = 0;
}

static void click_at(pad_rect_t r) { queue(centre_x(r), centre_y(r), 1, HOST_MOUSE_DOWN, 1); }

static int initial_target(const scan_t* s) {
    int x, y, best = -1;
    if (host_game_cursor(&x, &y))
        for (int i = 0; i < s->count; i++)
            if (inside(s->targets[i].rect, x, y)) return i;
    for (int l = 0; l < s->list_count; l++)
        for (int i = 0; i < s->count; i++)
            if (s->targets[i].kind == T_ROW && s->targets[i].control == s->lists[l].control &&
                (s->targets[i].row == s->lists[l].selected || best < 0))
                best = i;
    if (best >= 0) return best;
    for (int i = 0; i < s->count; i++) {
        const pad_rect_t a = s->targets[i].rect;
        if (best < 0 || a.top < s->targets[best].rect.top ||
            (a.top == s->targets[best].rect.top && a.left < s->targets[best].rect.left))
            best = i;
    }
    return best;
}

static void focus_initial(const scan_t* s) {
    int i = initial_target(s);
    if (i < 0) return;
    set_focus(&s->targets[i]);
    point_at(centre_x(s->targets[i].rect), centre_y(s->targets[i].rect));
}

/* Into a list from outside, focus lands on its selected row (or the nearest one): the selection does not change. */
static int entry_row(const scan_t* s, int picked) {
    const list_t* l = list_of(s, s->targets[picked].control);
    if (!l || l->selected < l->top || l->selected >= l->top + l->shown) return picked;
    for (int i = 0; i < s->count; i++)
        if (s->targets[i].kind == T_ROW && s->targets[i].control == l->control && s->targets[i].row == l->selected) return i;
    return picked;
}

static int list_step(const scan_t* s, const target_t* t, pad_nav_dir_t dir) {
    const list_t* l = list_of(s, t->control);
    int next = t->row + (dir == PAD_NAV_DOWN ? 1 : -1);
    uint32_t arrow;
    pad_rect_t ar;
    if (!l || next < 0 || next >= l->count) return 0;
    M.focus_row = next;
    if (next >= l->top && next < l->top + l->shown) {
        click_at(row_rect(l, next));
        return 1;
    }
    arrow = dir == PAD_NAV_DOWN ? l->down : l->up;
    if (!arrow || !read_rect(arrow + CTRL_RECT, &ar)) {
        M.focus_row = t->row;
        return 0;
    }
    queue(centre_x(ar), centre_y(ar), 1, HOST_MOUSE_DOWN, 1);
    click_at(t->rect);
    return 1;
}

static void slider_step(const target_t* t, pad_nav_dir_t dir) {
    uint32_t thumb = peek32(t->control + SLIDER_THUMB);
    int thumb_w = thumb ? (int)peek32(thumb + RASTER_W) : 10, y = centre_y(t->rect), from, to, step;
    fe_rect_t track = fe_rect(t->rect.left, t->rect.top, t->rect.right, t->rect.bottom);
    if (thumb_w <= 0 || thumb_w > 64) thumb_w = 10;
    from = fe_slider_thumb_x(track, thumb_w, (int32_t)peek32(t->control + SLIDER_VALUE), (int)peek32(t->control + SLIDER_UNITS));
    step = (t->rect.right - t->rect.left - thumb_w) / SLIDER_STEPS;
    if (step < 2) step = 2;
    to = from + (dir == PAD_NAV_RIGHT ? step : -step);
    if (to < t->rect.left + thumb_w / 2) to = t->rect.left + thumb_w / 2;
    if (to > t->rect.right - (thumb_w + 1) / 2) to = t->rect.right - (thumb_w + 1) / 2;
    queue(from, y, 1, HOST_MOUSE_DOWN, 0);
    queue(to, y, 1, HOST_MOUSE_MOVE, 0);
    queue(to, y, 1, HOST_MOUSE_UP, 0);
}

static void navigate(const scan_t* s, pad_nav_dir_t dir) {
    pad_rect_t rects[MAX_TARGETS];
    int index[MAX_TARGETS], n = 0, cur = find_focus(s), next;
    const target_t* t;
    if (cur < 0) {
        focus_initial(s);
        return;
    }
    t = &s->targets[cur];
    if (t->kind == T_SLIDER && (dir == PAD_NAV_LEFT || dir == PAD_NAV_RIGHT)) {
        slider_step(t, dir);
        return;
    }
    if (t->kind == T_ROW && (dir == PAD_NAV_UP || dir == PAD_NAV_DOWN) && list_step(s, t, dir)) return;
    for (int i = 0; i < s->count; i++) {
        if (t->kind == T_ROW && s->targets[i].kind == T_ROW && s->targets[i].control == t->control) continue;
        rects[n] = s->targets[i].rect;
        index[n++] = i;
    }
    next = pad_nav_pick(rects, n, t->rect, dir);
    if (next < 0) return;
    next = index[next];
    if (s->targets[next].kind == T_ROW) next = entry_row(s, next);
    set_focus(&s->targets[next]);
    point_at(centre_x(s->targets[next].rect), centre_y(s->targets[next].rect));
}

static const char* edit_text(uint32_t edit, char* buf, int cap) {
    if (!guest_read_string(peek32(edit + EDIT_TEXT), buf, cap)) buf[0] = 0;
    return buf;
}

/* CSaveGameWnd saves only under a typed name: the gamepad types one, through the window's own WM_CHAR handling. */
static void type_save_name(void) {
    char name[SAVE_NAME_MAX + 1];
    const time_t now = time(NULL);
    struct tm local;
    memset(&local, 0, sizeof local);
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    strftime(name, sizeof name, "%Y-%m-%d %H:%M", &local);
    for (const char* p = name; *p; p++) host_post_char(*p);
}

static uint32_t save_name_box(const scan_t* s) {
    for (int i = 0; i < s->count; i++)
        if (s->targets[i].kind == T_EDIT && (int32_t)peek32(s->targets[i].control + CTRL_ID) == SAVE_NAME_ID)
            return s->targets[i].control;
    return 0;
}

static void name_new_save(const scan_t* s, int device_gamepad) {
    char text[64];
    uint32_t box;
    if (!device_gamepad || s->window_vt != VT_SAVE_WND || M.named_window == s->window) return;
    box = save_name_box(s);
    if (!box || s->list_count < 1 || s->lists[0].selected != 0 || edit_text(box, text, sizeof text)[0]) return;
    M.named_window = s->window;
    type_save_name();
}

static void activate(const scan_t* s, int release_now, int type_name) {
    int cur = find_focus(s);
    const target_t* t;
    char text[64];
    if (cur < 0) {
        if (!M.pointer_free) return;
        host_post_mouse(HOST_MOUSE_DOWN);
        M.a_down = 1;
        return;
    }
    t = &s->targets[cur];
    point_at(centre_x(t->rect), centre_y(t->rect));
    if (t->kind == T_ROW) {
        const list_t* l = list_of(s, t->control);
        host_post_mouse(l && l->selected == t->row ? HOST_MOUSE_DOUBLE : HOST_MOUSE_DOWN);
        host_post_mouse(HOST_MOUSE_UP);
        return;
    }
    if (type_name && t->kind == T_EDIT && s->window_vt == VT_SAVE_WND && !edit_text(t->control, text, sizeof text)[0]) {
        type_save_name();
        return;
    }
    host_post_mouse(HOST_MOUSE_DOWN);
    if (release_now)
        host_post_mouse(HOST_MOUSE_UP);
    else
        M.a_down = 1;
}

static void tab_step(const scan_t* s, int back) {
    int cur = find_focus(s), next;
    if (s->count <= 0) return;
    if (cur < 0) {
        focus_initial(s);
        return;
    }
    next = (cur + (back ? s->count - 1 : 1)) % s->count;
    set_focus(&s->targets[next]);
    point_at(centre_x(s->targets[next].rect), centre_y(s->targets[next].rect));
    if (s->targets[next].kind == T_EDIT) activate(s, 1, 0);
}

static int edit_context(const scan_t* s) {
    int cur = find_focus(s), x, y;
    if (cur >= 0 && s->targets[cur].kind == T_EDIT) return 1;
    if (!host_game_cursor(&x, &y)) return 0;
    for (int i = 0; i < s->count; i++)
        if (s->targets[i].kind == T_EDIT && inside(s->targets[i].rect, x, y)) return 1;
    return 0;
}

static int rebind_waiting(const scan_t* s) {
    return s->window_vt == VT_CONTROLS_WND && (peek32(s->window + CONTROL_WAIT) & 0xFFu) != 0;
}

static pad_nav_dir_t key_direction(uint32_t vk) {
    uint32_t command;
    if (vk == VK_UP_) return PAD_NAV_UP;
    if (vk == VK_DOWN_) return PAD_NAV_DOWN;
    if (vk == VK_LEFT_) return PAD_NAV_LEFT;
    if (vk == VK_RIGHT_) return PAD_NAV_RIGHT;
    for (int i = 0; i < JPT_KEYMAP_COUNT; i++) {
        if (peek32(KEYMAP_VA + 8u * (uint32_t)i) != vk) continue;
        command = peek32(KEYMAP_VA + 8u * (uint32_t)i + 4);
        switch (command) {
        case JPT_CMD_RUN:
        case JPT_CMD_WALK: return PAD_NAV_UP;
        case JPT_CMD_BACKUP: return PAD_NAV_DOWN;
        case JPT_CMD_LEFT: return PAD_NAV_LEFT;
        case JPT_CMD_RIGHT: return PAD_NAV_RIGHT;
        default: return PAD_NAV_NONE;
        }
    }
    return PAD_NAV_NONE;
}

static void keyboard_clear(void) {
    memset(M.key_down, 0, sizeof M.key_down);
    M.key_vk = 0;
    M.key_dir = PAD_NAV_NONE;
    pad_repeat_reset(&M.key_repeat);
}

static void menu_transition(void) {
    keyboard_clear();
    gamepad_menu_reset();
}

static int menu_prepare(guest_ui_view_t* v, scan_t* s) {
    if (!guest_ui_probe(v) || (v->ui != GUEST_UI_MENU && v->ui != GUEST_UI_DIALOG)) return 0;
    if (v->kind == GUEST_WND_LOADER || v->kind == GUEST_WND_VIDEO) return 0;
    if (!scan_window(v->top, s)) return 0;
    if (M.window != v->top) {
        M.window = v->top;
        menu_transition();
    }
    return 1;
}

int gamepad_menu_key_event(unsigned vk, int down, int repeat, int shift, int ctrl, uint32_t now_ms) {
    guest_ui_view_t v;
    scan_t s;
    pad_nav_dir_t dir;
    int cur;
    if (vk >= 256) return 0;
    if (!down) {
        M.key_down[vk] = 0;
        if (!M.key_used[vk]) return 0;
        M.key_used[vk] = 0;
        if (M.key_vk == vk) {
            M.key_vk = 0;
            M.key_dir = PAD_NAV_NONE;
            pad_repeat_reset(&M.key_repeat);
        }
        return 1;
    }
    if (repeat || M.key_used[vk]) return M.key_used[vk] ? 1 : 0;
    if ((ctrl && vk == 'W') || key_is_menu_chord(vk, ctrl, shift)) return 0;
    if (host_panel_visible() || overlay_blocks_gameplay()) return 0;
    if (!menu_prepare(&v, &s) || s.count <= 0) return 0;
    if (rebind_waiting(&s)) return 0;
    if (vk == VK_TAB_) {
        M.key_down[vk] = 1;
        M.key_used[vk] = 1;
        tab_step(&s, shift);
        return 1;
    }
    if (edit_context(&s)) return 0;
    dir = key_direction(vk);
    if (dir != PAD_NAV_NONE) {
        M.key_down[vk] = 1;
        M.key_used[vk] = 1;
        M.key_vk = vk;
        M.key_dir = dir;
        pad_repeat_reset(&M.key_repeat);
        pad_repeat_update(&M.key_repeat, dir, now_ms);
        if (find_focus(&s) < 0)
            focus_initial(&s);
        else
            navigate(&s, dir);
        return 1;
    }
    if (vk == VK_RETURN_) {
        M.key_down[vk] = 1;
        M.key_used[vk] = 1;
        if (find_focus(&s) < 0)
            focus_initial(&s);
        else if (!M.a_down)
            activate(&s, 1, 0);
        return 1;
    }
    if (vk == VK_SPACE_) {
        cur = find_focus(&s);
        if (cur < 0 || M.a_down) return 0;
        if (s.targets[cur].kind != T_BUTTON && s.targets[cur].kind != T_CHECK && s.targets[cur].kind != T_HOTSPOT)
            return 0;
        M.key_down[vk] = 1;
        M.key_used[vk] = 1;
        activate(&s, 1, 0);
        return 1;
    }
    return 0;
}

static void move_pointer(const pad_state_t* pad, float dt, float deadzone) {
    float x, y, m;
    pad_stick_shape(pad->rx, pad->ry, deadzone + 0.05f, &x, &y);
    m = sqrtf(x * x + y * y);
    if (m <= 0.0f || dt <= 0.0f) return;
    if (!M.pointer_free) {
        int gx, gy;
        if (host_game_cursor(&gx, &gy)) {
            M.px = (float)gx;
            M.py = (float)gy;
        }
    }
    M.has_focus = 0;
    M.pointer_free = 1;
    M.px += x / m * pad_look_curve(m) * POINTER_SPEED * dt;
    M.py += y / m * pad_look_curve(m) * POINTER_SPEED * dt;
    host_pad_cursor_set((int)floorf(M.px + 0.5f), (int)floorf(M.py + 0.5f));
}

void gamepad_menu_reset(void) {
    M.has_focus = 0;
    M.auto_focus = 1;
    M.fresh = 1;
    M.step_count = M.step_at = 0;
    M.pointer_free = 0;
    M.a_down = 0;
}

void gamepad_menu_forget_focus(void) {
    M.has_focus = 0;
    M.auto_focus = 0;
    M.pointer_free = 0;
    keyboard_clear();
}

void gamepad_menu_focus_lost(void) {
    memset(M.key_used, 0, sizeof M.key_used);
    gamepad_menu_forget_focus();
}

int gamepad_menu_pointer_free(void) { return M.pointer_free; }

int gamepad_menu_has_focus(void) { return M.has_focus != 0; }

void gamepad_menu_frame(const pad_state_t* pad, uint32_t held, uint32_t pressed, uint32_t released, int device_gamepad,
                        uint32_t now_ms, float dt, float stick_deadzone) {
    guest_ui_view_t v;
    scan_t s;
    pad_nav_dir_t dir, fire, key_dir, key_fire;
    int woke = 0;
    if (!menu_prepare(&v, &s)) return;
    if (M.step_count) {
        run_step();
        return;
    }
    if (M.a_down && (released & JPT_PAD_BIT(JPT_PAD_SOUTH))) {
        host_post_mouse(HOST_MOUSE_UP);
        M.a_down = 0;
    }
    if (pressed & (JPT_PAD_BIT(JPT_PAD_EAST) | JPT_PAD_BIT(JPT_PAD_START))) {
        host_post_key(HOST_VK_ESCAPE);
        return;
    }
    if (device_gamepad && M.auto_focus && s.count) {
        M.auto_focus = 0;
        focus_initial(&s);
        woke = 1;
    }
    name_new_save(&s, device_gamepad);
    dir = pad_nav_direction(held, pad->lx, pad->ly, M.stick_dir);
    M.stick_dir = dir;
    if (M.fresh) {
        M.fresh = 0;
        pad_repeat_reset(&M.repeat);
        M.repeat.dir = dir;
        M.repeat.next = now_ms + PAD_REPEAT_DELAY_MS;
    }
    fire = pad_repeat_update(&M.repeat, dir, now_ms);
    key_dir = M.key_vk && M.key_down[M.key_vk & 0xFFu] ? M.key_dir : PAD_NAV_NONE;
    key_fire = pad_repeat_update(&M.key_repeat, key_dir, now_ms);
    if (woke || M.a_down) return;
    move_pointer(pad, dt, stick_deadzone);
    if (fire != PAD_NAV_NONE) navigate(&s, fire);
    if (key_fire != PAD_NAV_NONE) navigate(&s, key_fire);
    if (pressed & JPT_PAD_BIT(JPT_PAD_SOUTH)) {
        if (find_focus(&s) < 0 && !M.pointer_free) focus_initial(&s);
        else activate(&s, 0, 1);
    }
}
